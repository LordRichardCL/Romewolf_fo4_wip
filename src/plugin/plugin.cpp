// Save Health: checks each save after the game has finished it, keeps copies of the good ones, and warns before mod data
// is lost.
//
// It never writes to the game's saves. F4SE says when the game saves and loads; a thread of low priority then reads the
// finished file. What it finds goes to SaveHealth.log and SaveHealth.json in Documents\My Games\Fallout4\F4SE, and to the
// screen only if the player should do something. The one change to the game's code is in hook.cpp: it lets this plugin
// hear the game's own warnings, and everything else works without it.
#include "../core/backup.h"
#include "../core/report.h"
#include "../core/warnings.h"
#include "f4se.h"
#include "game.h"
#include "hook.h"
#include "log.h"
#include "watch.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

using namespace savehealth;

namespace {

struct Settings {
    bool checkSaves = true, showMessages = true, keepBackups = true;
    uint32_t waitSeconds = 30, messageDelay = 5;
    BackupRules backups;
};

struct Job {
    bool saved = false;                     // otherwise it was loaded
    std::filesystem::path fos;
    std::string name;                       // as F4SE gave it
    uint64_t startedAt = 0;
    uint32_t turn = 0;                      // how many saves of this name had begun, this one included
    LoadOrder loadOrder;                    // only for a load
};

// Made once and never destroyed: the worker may still use it while the game closes.
struct State {
    Settings settings;
    std::mutex lock;
    std::condition_variable wake, closed;
    std::deque<Job> jobs;
    std::string loading;                    // the save named by the last "about to load"
    uint64_t savingSince = 0;
    std::map<std::string, uint32_t> begun;  // saves begun this session, by name
    std::string open;                       // the save whose .fos or .f4se the worker has open now
    WarningList warnings{ game::Base(), game::ImageSize(), &game::ReadBytes };     // has its own lock

    // The worker's own.
    std::optional<SaveReport> last;
    std::deque<std::string> results;        // JSON
    bool toldDiskFull = false;
    std::string warningsJson = "null";      // for the next result
};
State& g = *new State;
F4SETaskInterface* g_tasks;
std::atomic<bool> g_running;

// ---- Messages on the screen ----
// F4SE runs a task on the main thread and then deletes it with the "deleting destructor" of its own compiler. This
// object is laid out by hand to match that, whichever compiler builds this plugin: table of functions first, the
// destructor in slot 0 and Run in slot 1.
struct MessageTask {
    const void* const* table;
    std::string text;
};
void* DestroyTask(MessageTask* task, uint32_t) { delete task; return task; }
void RunTask(MessageTask* task) { game::ShowMessage(task->text); }
const void* const g_taskTable[] = { reinterpret_cast<const void*>(&DestroyTask), reinterpret_cast<const void*>(&RunTask) };

void Tell(const std::string& text)
{
    Log("On screen: " + text);
    if (g.settings.showMessages && g_tasks)
        g_tasks->AddTask(new MessageTask{ g_taskTable, text });
}

// ---- What the worker does ----
std::filesystem::path OutputFolder() { return game::UserFolder() / L"F4SE"; }

void Remember(const char* event, const std::string& json, const std::string& backup)
{
    g.results.push_back(std::string("{\"event\": \"") + event + "\", \"backup\": " + (backup.empty() ? "null" : Quote(backup)) + ", \"warnings\": " + g.warningsJson + ", \"check\": " + json + "}");
    g.warningsJson = "null";
    if (g.results.size() > 10)
        g.results.pop_front();
    std::string all;
    for (const std::string& r : g.results)
        all += (all.empty() ? "\n" : ",\n") + r;
    all = "{\"formatVersion\": 1, \"plugin\": \"" SAVEHEALTH_VERSION "\", \"checks\": [" + all + "\n]}\n";

    // Written next to it and then renamed, so another program never reads half a file.
    const std::filesystem::path file = OutputFolder() / L"SaveHealth.json", unfinished = OutputFolder() / L"SaveHealth.json.tmp";
    FILE* f = _wfopen(unfinished.c_str(), L"wb");
    const bool written = f && std::fwrite(all.data(), 1, all.size(), f) == all.size();
    if (!(f && std::fclose(f) == 0 && written && MoveFileExW(unfinished.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)))
        Log("SaveHealth.json couldn't be written.");
}

// A newer save of the same name has begun: leave the file alone, the game is about to replace it.
bool Replaced(const Job& job)
{
    std::scoped_lock hold(g.lock);
    return g.begun[job.name] != job.turn;
}

// Reads one of the game's files. False with an empty `error` means that a newer save has begun.
// F4SE deletes the .f4se and makes it again during a save. Some versions of Windows refuse the new file while anyone
// still has the old one open, and that would lose mod data. So OnMessage holds a new save back until this has closed
// its file, which it does within one step of 1 MB.
bool ReadGameFileOnce(const Job& job, const std::filesystem::path& file, std::vector<uint8_t>& bytes, std::string& error)
{
    error.clear();
    {
        std::scoped_lock hold(g.lock);
        if (g.begun[job.name] != job.turn)
            return false;
        g.open = job.name;
    }
    const struct Done {
        ~Done()
        {
            {
                std::scoped_lock hold(g.lock);
                g.open.clear();
            }
            g.closed.notify_all();
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        }
    } done;
    // Normal priority while the file is open: on a busy PC a slow thread would keep it open for longer.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    return ReadWholeFile(file, bytes, error, [&] { return Replaced(job); });
}

bool ReadGameFile(const Job& job, const std::filesystem::path& file, std::vector<uint8_t>& bytes, std::string& error)
{
    for (int attempt = 0; attempt < 4; ++attempt) {     // a virus scanner may hold a new file for a moment
        if (attempt)
            Sleep(500);
        if (ReadGameFileOnce(job, file, bytes, error))
            return true;
        if (error.empty())
            break;
    }
    return false;
}

bool ReadSave(const Job& job, SaveReport& report, std::vector<uint8_t>& bytes)
{
    const std::string name = game::PathText(job.fos.filename());
    std::string error;
    const uint64_t start = GetTickCount64();
    if (ReadGameFile(job, job.fos, bytes, error)) {
        report = CheckSave(bytes);
        Log(name + ": " + OneLine(report) + " (" + std::to_string(GetTickCount64() - start) + " ms)");
        return true;
    }
    if (error.empty()) {
        Log(name + ": replaced by a newer save before it was checked.");
        return false;
    }
    Log(name + " can't be checked. " + error);
    return false;
}

// Copies a good save, from the very bytes that passed the check. Returns where it is, or nothing.
std::string KeepBackup(const Job& job, const SaveReport& report, std::vector<uint8_t>& fos, bool hasF4se)
{
    if (!g.settings.keepBackups)
        return {};
    SavePair pair;
    pair.name = game::PathText(job.fos.stem());
    pair.character = report.character;
    pair.savedAt = report.savedAt;
    pair.fosTime = WrittenAt(job.fos);
    if (!job.saved) {
        // A save made while the game closed is only seen now. Anything older than the newest backup has had its turn.
        const std::vector<Backup> have = ListBackups(g.settings.backups, pair.name, pair.character);
        if (!have.empty() && have[0].time >= pair.savedAt)
            return {};
    }
    if (hasF4se) {
        const std::filesystem::path f4se = std::filesystem::path(job.fos).replace_extension(L".f4se");
        std::string error;
        pair.f4seTime = WrittenAt(f4se);
        if (!ReadGameFile(job, f4se, pair.f4se, error)) {
            Log("  not backed up: " + (error.empty() ? "a newer save has replaced it." : "its .f4se file can't be read. " + error));
            return {};
        }
        pair.hasF4se = true;
    }
    pair.fos.swap(fos);

    const uint64_t start = GetTickCount64();
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);    // the game's own reading goes first
    const BackupOutcome made = MakeBackup(g.settings.backups, pair);
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
    switch (made.result) {
    case BackupResult::Made:
        Log("  backed up to " + made.where + ", " + Size(pair.fos.size() + pair.f4se.size()) + (hasF4se ? "" : ", without a .f4se file") +
            " (" + std::to_string(GetTickCount64() - start) + " ms)");
        break;
    case BackupResult::AlreadyThere:
        break;
    case BackupResult::DiskFull:
        Log("  not backed up: " + made.problem);
        if (!g.toldDiskFull)
            Tell("The disk is almost full, so your saves are not being backed up.");
        g.toldDiskFull = true;
        return {};
    case BackupResult::Failed:
        Log("  not backed up: " + made.problem);
        return {};
    }
    for (const std::string& old : made.removed)
        Log("  removed the older backup " + old);
    if (!made.problem.empty())
        Log("  " + made.problem);
    return made.where;
}

// " Last good backup: 14:32." with the date if it isn't from today; nothing if there is none.
std::string LastBackup(const Job& job, const SaveReport& report)
{
    if (!g.settings.keepBackups)
        return {};
    // A badly damaged save doesn't say whose it is. Then it is most likely the character played just now.
    const std::string character = !report.character.empty() ? report.character : g.last ? g.last->character : "";
    const std::vector<Backup> have = ListBackups(g.settings.backups, game::PathText(job.fos.stem()), character);
    if (have.empty())
        return {};
    Log("  last good backup: " + game::PathText(have[0].folder.parent_path().filename()) + "/" + have[0].when);
    SYSTEMTIME now;
    GetLocalTime(&now);
    char today[16];
    std::snprintf(today, sizeof today, "%04u-%02u-%02u", now.wYear % 10000u, now.wMonth % 100u, now.wDay % 100u);
    std::string time = have[0].when.substr(11, 5);
    time[2] = ':';
    return " Last good backup: " + (have[0].when.starts_with(today) ? "" : have[0].when.substr(0, 10) + " ") + time + ".";
}

// Reports what the game itself complained about since the last time.
void ReportWarnings(const Job& job)
{
    const WarningList::Taken taken = g.warnings.Take();
    if (taken.warnings.empty())
        return;
    const LoadOrder order = game::LoadedPlugins();
    if (order.full.empty())
        Log("The load order couldn't be read, so the plugins of these warnings aren't known:");
    const std::vector<Warning> all = Summarize(taken.warnings, taken.formats, order);
    Log(game::PathText(job.fos.filename()) + ":\n" + WarningsText(all, taken.dropped));
    g.warningsJson = WarningsJson(all, taken.dropped);
    if (const std::string line = SkippedLine(all, taken.dropped); !line.empty() && !job.saved)
        Tell(line);
}

void AfterSave(const Job& job)
{
    ReportWarnings(job);
    const std::string name = game::PathText(job.fos.filename());
    switch (WaitForSave(job.fos, job.startedAt, g.settings.waitSeconds, [&] { return Replaced(job); })) {
    case Finish::Replaced:
        Log(name + ": replaced by a newer save before it was checked.");
        return;
    case Finish::LeftBehind: {
        ULARGE_INTEGER left{};
        Log(name + ": the game never finished it; " + name + ".tmp is still there." +
            (GetDiskFreeSpaceExW(job.fos.parent_path().c_str(), &left, nullptr, nullptr) ? " Free disk space: " + Size(left.QuadPart) + "." : ""));
        Tell("The game could not finish this save. Check your free disk space." + LastBackup(job, {}));
        return;
    }
    case Finish::Gone:
        Log(name + " isn't in " + HideUserName(game::PathText(job.fos.parent_path())) + ", so it can't be checked.");
        return;
    case Finish::Renamed:
        break;
    }

    SaveReport report;
    std::vector<uint8_t> bytes;
    if (!ReadSave(job, report, bytes))
        return;
    if (report.verdict == Verdict::Damaged) {           // be sure before saying so
        Sleep(1000);
        if (!ReadSave(job, report, bytes))
            return;
    }
    if (report.verdict != Verdict::Good)
        Log(FullText(report, 10));
    if (report.verdict == Verdict::Damaged) {
        const std::string backup = LastBackup(job, report);
        Tell("This save looks incomplete. Don't rely on it." + (backup.empty() ? " Details are in SaveHealth.log." : backup));
    }
    const Partner partner = CheckPartner(job.fos, job.startedAt);
    if (partner != Partner::Present)
        Log(partner == Partner::Missing ? "Its .f4se file is missing: data that F4SE plugins keep with the save isn't there."
                                        : "Its .f4se file is older than the save: it wasn't written this time.");
    if (g.last && g.last->character == report.character && report.verdict == Verdict::Good)
        if (const std::vector<Change> changes = CompareSaves(*g.last, report); !changes.empty())
            Log("Since the save before it:\n" + ChangesText(changes, 5));
    const std::string backup = report.verdict == Verdict::Good ? KeepBackup(job, report, bytes, partner == Partner::Present) : "";
    Remember("save", ToJson(name, report, nullptr), backup);
    if (report.verdict == Verdict::Good)
        g.last = std::move(report);
}

std::string MissingText(const std::vector<MissingPlugin>& missing)
{
    uint64_t records = 0;
    for (const MissingPlugin& m : missing)
        records += m.records;
    const std::string count = Number(records), first = ToUtf8(missing[0].name);
    const char* verb = records == 1 ? " saved record of " : " saved records of ";
    if (missing.size() == 1)
        return first + " is missing. " + count + verb + "it won't be in your next save.";
    return std::to_string(missing.size()) + " plugins are missing, such as " + first + ". " + count + verb + "theirs won't be in your next save.";
}

void AfterLoad(const Job& job)
{
    Sleep(g.settings.messageDelay * 1000);              // the HUD isn't there at once
    ReportWarnings(job);
    SaveReport report;
    std::vector<uint8_t> bytes;
    if (!ReadSave(job, report, bytes))
        return;
    if (report.verdict != Verdict::Good)
        Log("The game loaded this save, but it didn't pass the check:\n" + FullText(report, 10));
    std::vector<MissingPlugin> missing;
    if (job.loadOrder.full.empty()) {
        Log("The load order couldn't be read, so missing plugins can't be listed.");
    } else {
        std::vector<std::string> loaded = job.loadOrder.full;
        loaded.insert(loaded.end(), job.loadOrder.light.begin(), job.loadOrder.light.end());
        missing = FindMissing(report, loaded);
        for (const MissingPlugin& m : missing)
            Log("  missing: " + ToUtf8(m.name) + ", " + Number(m.records) + (m.records == 1 ? " saved record" : " saved records"));
        if (!missing.empty() && missing[0].records)
            Tell(MissingText(missing));
    }
    // The .f4se that is there now is the one the game has just loaded with this save.
    const bool hasF4se = CheckPartner(job.fos, 0) == Partner::Present;
    const std::string backup = report.verdict == Verdict::Good ? KeepBackup(job, report, bytes, hasF4se) : "";
    Remember("load", ToJson(game::PathText(job.fos.filename()), report, job.loadOrder.full.empty() ? nullptr : &missing), backup);
    if (report.verdict == Verdict::Good)
        g.last = std::move(report);
}

void Work()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);     // not "background" mode: that would slow down reading
    for (;;) {
        Job job;
        {
            std::unique_lock hold(g.lock);
            g.wake.wait(hold, [] { return !g.jobs.empty(); });
            job = std::move(g.jobs.front());
            g.jobs.pop_front();
        }
        try {
            job.saved ? AfterSave(job) : AfterLoad(job);
        } catch (const std::exception& e) {
            Log(std::string("The check stopped: ") + e.what());
        }
    }
}

// ---- What F4SE tells us ----
std::filesystem::path IniFile()
{
    HMODULE self = nullptr;
    wchar_t path[MAX_PATH * 2] = {};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<const wchar_t*>(&IniFile), &self);
    GetModuleFileNameW(self, path, MAX_PATH * 2 - 1);
    return std::filesystem::path(path).replace_extension(L".ini");
}

// Runs inside the game's SaveGameWarning.
void RecordWarning(uint64_t message, const uint64_t* values) noexcept
{
    const DWORD error = GetLastError();
    g.warnings.Add(message, values);
    SetLastError(error);
}

// As early as possible: the game has only one thread then.
void CollectWarnings(const F4SEInterface* f4se)
{
    const std::filesystem::path ini = IniFile();
    if (!GetPrivateProfileIntW(L"General", L"bCheckSaves", 1, ini.c_str()))
        return;
    if (!GetPrivateProfileIntW(L"General", L"bCollectWarnings", 1, ini.c_str())) {
        Log("The game's own warnings are not collected (bCollectWarnings=0). None of the game's code is changed.");
        return;
    }
    const std::string problem = hook::Install(f4se, &RecordWarning);
    Log(problem.empty() ? "Collecting the game's own warnings." : "The game's own warnings can't be collected: " + problem + " Everything else works.");
}

void Start()
{
    if (g_running)
        return;
    const std::filesystem::path user = game::UserFolder();
    if (user.empty() || game::SaveFolder().empty()) {
        Log("The game's folders can't be read yet, so nothing is checked.");
        return;
    }
    std::error_code ignored;
    std::filesystem::create_directories(OutputFolder(), ignored);
    OpenLog(OutputFolder() / L"SaveHealth.log");

    const std::filesystem::path ini = IniFile();
    const auto number = [&](const wchar_t* name, uint32_t normal, uint32_t most, const wchar_t* section = L"General") {
        return std::min<uint32_t>(GetPrivateProfileIntW(section, name, static_cast<int>(normal), ini.c_str()), most);
    };
    g.settings.checkSaves = number(L"bCheckSaves", 1, 1) != 0;
    g.settings.showMessages = number(L"bShowMessages", 1, 1) != 0;
    g.settings.waitSeconds = number(L"iWaitSeconds", 30, 600);
    g.settings.messageDelay = number(L"iMessageDelay", 5, 60);
    BackupRules& backups = g.settings.backups;
    backups.folder = user / L"Save Health Backups";
    g.settings.keepBackups = number(L"bKeepBackups", 1, 1, L"Backups") != 0;
    backups.pairs = std::max(number(L"iPairsPerCharacter", backups.pairs, 1000, L"Backups"), 1u);
    backups.minutesApart = number(L"iMinutesApart", backups.minutesApart, 100000, L"Backups");
    backups.maxBytes = static_cast<uint64_t>(number(L"iMaxSizeMB", 2048, 10000000, L"Backups")) << 20;
    backups.keepFree = static_cast<uint64_t>(number(L"iKeepFreeMB", 1024, 10000000, L"Backups")) << 20;
    if (!g.settings.checkSaves) {
        Log("Switched off by bCheckSaves=0 in SaveHealth.ini.");
        return;
    }
    Log("Watching " + HideUserName(game::PathText(game::SaveFolder())));
    Log(g.settings.keepBackups ? "Backups go to " + HideUserName(game::PathText(backups.folder)) : "Backups are switched off by bKeepBackups=0.");
    std::thread(Work).detach();
    g_running = true;
}

std::filesystem::path SaveFile(std::string name)
{
    if (name.size() > 4 && _stricmp(name.c_str() + name.size() - 4, ".fos") == 0)
        name.resize(name.size() - 4);
    return game::SaveFolder() / (game::FromGameText(name) + L".fos");
}

void Queue(Job job)
{
    {
        std::scoped_lock hold(g.lock);
        g.jobs.push_back(std::move(job));
    }
    g.wake.notify_one();
}

void OnMessage(F4SEMessage* message)
{
    if (!message)
        return;
    const auto name = [&] { return message->data ? std::string(static_cast<const char*>(message->data), strnlen(static_cast<const char*>(message->data), MAX_PATH)) : std::string(); };
    if (message->type >= kPreLoadGame && message->type <= kPostSaveGame)
        g.warnings.Now(message->type == kPreLoadGame ? Phase::Loading : message->type == kPreSaveGame ? Phase::Saving : Phase::Playing);
    try {
        switch (message->type) {
        case kInputLoaded:
        case kGameLoaded:
            Start();
            break;
        case kPreSaveGame: {
            const std::string save = name();
            std::unique_lock hold(g.lock);
            g.savingSince = FileTimeNow();
            ++g.begun[save];
            // Only if this very save is being read at this moment: a few ms. See ReadGameFile.
            g.closed.wait_for(hold, std::chrono::milliseconds(500), [&] { return g.open.empty() || g.open != save; });
            break;
        }
        case kPostSaveGame:
            if (const std::string save = name(); g_running && !save.empty()) {
                Job job{ true, SaveFile(save), save, 0, 0, {} };
                {
                    std::scoped_lock hold(g.lock);
                    job.startedAt = g.savingSince;
                    job.turn = g.begun[save];
                }
                Queue(std::move(job));
            }
            break;
        case kPreLoadGame: {
            std::scoped_lock hold(g.lock);
            g.loading = name();
            break;
        }
        case kPostLoadGame: {                           // `data` is the result itself: null if the load failed
            std::string save;
            {
                std::scoped_lock hold(g.lock);
                save.swap(g.loading);
            }
            if (g_running && message->data && !save.empty()) {
                Job job{ false, SaveFile(save), save, 0, 0, game::LoadedPlugins() };
                {
                    std::scoped_lock hold(g.lock);
                    job.turn = g.begun[save];
                }
                Queue(std::move(job));
            }
            break;
        }
        }
    } catch (const std::exception& e) {
        Log(std::string("A message from F4SE couldn't be handled: ") + e.what());
    }
}

}  // namespace

extern "C" __declspec(dllexport) bool F4SEPlugin_Query(const F4SEInterface* f4se, PluginInfo* info)
{
    info->infoVersion = 1;
    info->name = "SaveHealth";
    info->version = 1;
    return !f4se->isEditor && f4se->runtimeVersion == kRuntime_1_10_163;
}

extern "C" __declspec(dllexport) bool F4SEPlugin_Load(const F4SEInterface* f4se)
{
    const uint32_t handle = f4se->GetPluginHandle();
    auto* messaging = static_cast<F4SEMessagingInterface*>(f4se->QueryInterface(kF4SEMessaging));
    g_tasks = static_cast<F4SETaskInterface*>(f4se->QueryInterface(kF4SETask));
    if (!messaging || !messaging->RegisterListener(handle, "F4SE", &OnMessage))
        return false;
    Log("Save Health " SAVEHEALTH_VERSION ", F4SE 0." + std::to_string(f4se->f4seVersion >> 16 & 255) + "." + std::to_string(f4se->f4seVersion >> 4 & 4095));
    CollectWarnings(f4se);
    return true;
}
