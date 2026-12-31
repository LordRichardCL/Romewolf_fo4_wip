// Save Health: checks each save after the game has finished it, and warns before mod data is lost.
//
// It changes no game code and never writes to a save. F4SE says when the game saves and loads; a thread of low
// priority then reads the finished file. What it finds goes to SaveHealth.log and SaveHealth.json in
// Documents\My Games\Fallout4\F4SE, and to the screen only if the player should do something.
#include "../core/report.h"
#include "f4se.h"
#include "game.h"
#include "log.h"
#include "watch.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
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
    bool checkSaves = true, showMessages = true;
    uint32_t waitSeconds = 30, messageDelay = 5;
};

struct Job {
    bool saved = false;                     // otherwise it was loaded
    std::filesystem::path fos;
    std::string name;                       // as F4SE gave it
    uint64_t startedAt = 0;
    uint32_t turn = 0;                      // how many saves of this name had begun, this one included
    std::vector<std::string> loadOrder;     // only for a load
};

// Made once and never destroyed: the worker may still use it while the game closes.
struct State {
    Settings settings;
    std::mutex lock;
    std::condition_variable wake;
    std::deque<Job> jobs;
    std::string loading;                    // the save named by the last "about to load"
    uint64_t savingSince = 0;
    std::map<std::string, uint32_t> begun;  // saves begun this session, by name

    // The worker's own.
    std::optional<SaveReport> last;
    std::deque<std::string> results;        // JSON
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

void Remember(const char* event, const std::string& json)
{
    g.results.push_back(std::string("{\"event\": \"") + event + "\", \"check\": " + json + "}");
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

bool ReadSave(const Job& job, SaveReport& report)
{
    const std::string name = game::PathText(job.fos.filename());
    std::vector<uint8_t> bytes;
    std::string error;
    for (int attempt = 0; attempt < 4; ++attempt) {     // a virus scanner may hold a new file for a moment
        if (attempt)
            Sleep(500);
        const uint64_t start = GetTickCount64();
        // Normal priority while the file is open: on a busy PC a slow thread would keep it open for longer.
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
        const bool read = ReadWholeFile(job.fos, bytes, error, [&] { return Replaced(job); });
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        if (!read && error.empty()) {
            Log(name + ": replaced by a newer save before it was checked.");
            return false;
        }
        if (read) {
            report = CheckSave(bytes);
            Log(name + ": " + OneLine(report) + " (" + std::to_string(GetTickCount64() - start) + " ms)");
            return true;
        }
    }
    Log(name + " can't be checked. " + error);
    return false;
}

void AfterSave(const Job& job)
{
    const std::string name = game::PathText(job.fos.filename());
    switch (WaitForSave(job.fos, job.startedAt, g.settings.waitSeconds, [&] { return Replaced(job); })) {
    case Finish::Replaced:
        Log(name + ": replaced by a newer save before it was checked.");
        return;
    case Finish::LeftBehind: {
        ULARGE_INTEGER left{};
        Log(name + ": the game never finished it; " + name + ".tmp is still there." +
            (GetDiskFreeSpaceExW(job.fos.parent_path().c_str(), &left, nullptr, nullptr) ? " Free disk space: " + Size(left.QuadPart) + "." : ""));
        Tell("The game could not finish this save. Check your free disk space.");
        return;
    }
    case Finish::Gone:
        Log(name + " isn't in " + HideUserName(game::PathText(job.fos.parent_path())) + ", so it can't be checked.");
        return;
    case Finish::Renamed:
        break;
    }

    SaveReport report;
    if (!ReadSave(job, report))
        return;
    if (report.verdict == Verdict::Damaged) {           // be sure before saying so
        Sleep(1000);
        if (!ReadSave(job, report))
            return;
    }
    if (report.verdict != Verdict::Good)
        Log(FullText(report, 10));
    if (report.verdict == Verdict::Damaged)
        Tell("This save looks incomplete. Don't rely on it. Details are in SaveHealth.log.");
    if (const Partner partner = CheckPartner(job.fos, job.startedAt); partner != Partner::Present)
        Log(partner == Partner::Missing ? "Its .f4se file is missing: data that F4SE plugins keep with the save isn't there."
                                        : "Its .f4se file is older than the save: it wasn't written this time.");
    if (g.last && g.last->character == report.character && report.verdict == Verdict::Good)
        if (const std::vector<Change> changes = CompareSaves(*g.last, report); !changes.empty())
            Log("Since the save before it:\n" + ChangesText(changes, 5));
    Remember("save", ToJson(name, report, nullptr));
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
    SaveReport report;
    if (!ReadSave(job, report))
        return;
    if (report.verdict != Verdict::Good)
        Log("The game loaded this save, but it didn't pass the check:\n" + FullText(report, 10));
    if (job.loadOrder.empty()) {
        Log("The load order couldn't be read, so missing plugins can't be listed.");
        Remember("load", ToJson(game::PathText(job.fos.filename()), report, nullptr));
    } else {
        const std::vector<MissingPlugin> missing = FindMissing(report, job.loadOrder);
        for (const MissingPlugin& m : missing)
            Log("  missing: " + ToUtf8(m.name) + ", " + Number(m.records) + (m.records == 1 ? " saved record" : " saved records"));
        if (!missing.empty() && missing[0].records)
            Tell(MissingText(missing));
        Remember("load", ToJson(game::PathText(job.fos.filename()), report, &missing));
    }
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

    HMODULE self = nullptr;
    wchar_t path[MAX_PATH * 2] = {};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<const wchar_t*>(&Start), &self);
    GetModuleFileNameW(self, path, MAX_PATH * 2 - 1);
    const std::filesystem::path ini = std::filesystem::path(path).replace_extension(L".ini");
    const auto number = [&](const wchar_t* name, uint32_t normal, uint32_t most) {
        return std::min<uint32_t>(GetPrivateProfileIntW(L"General", name, static_cast<int>(normal), ini.c_str()), most);
    };
    g.settings.checkSaves = number(L"bCheckSaves", 1, 1) != 0;
    g.settings.showMessages = number(L"bShowMessages", 1, 1) != 0;
    g.settings.waitSeconds = number(L"iWaitSeconds", 30, 600);
    g.settings.messageDelay = number(L"iMessageDelay", 5, 60);
    if (!g.settings.checkSaves) {
        Log("Switched off by bCheckSaves=0 in SaveHealth.ini.");
        return;
    }
    Log("Watching " + HideUserName(game::PathText(game::SaveFolder())));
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
    try {
        switch (message->type) {
        case kInputLoaded:
        case kGameLoaded:
            Start();
            break;
        case kPreSaveGame: {
            std::scoped_lock hold(g.lock);
            g.savingSince = FileTimeNow();
            ++g.begun[name()];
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
    return true;
}
