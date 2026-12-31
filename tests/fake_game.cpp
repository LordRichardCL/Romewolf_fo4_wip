// A stand-in for Fallout4.exe 1.10.163 that runs the finished SaveHealth.dll from start to end, the way F4SE 0.6.23
// does. Its memory is as large as the game's, so the plugin finds everything at the offsets it expects.
// Usage: fake_game <SaveHealth.dll> <work folder> <saves|loads|warnings|busy|backups|nospace>    The parts can run at the same
// time, each in a folder of its own. There is one more, `full`, for a work folder on a disk of 30 to 200 MB: it fills it.
#include "../src/core/backup.h"
#include "../src/plugin/f4se.h"
#include "check.h"
#include "game_memory.h"
#include "save_builder.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace fs = std::filesystem;

// ---- The game's side ----
static std::vector<std::string> g_shown;
static DWORD g_mainThread;
static void ShowHUDMessage(const char* text, const char*, bool, bool)
{
    CHECK(GetCurrentThreadId() == g_mainThread);
    g_shown.push_back(text);
}

// The rest of the game's own SaveGameWarning: it keeps what it was given, to see that nothing went missing.
static std::atomic<int> g_warnings;
static std::atomic<uint64_t> g_warningSum;
static void GameWarning(const char* format, const uint64_t* values)
{
    ++g_warnings;
    g_warningSum += reinterpret_cast<uint64_t>(format) + values[0] + values[1] * 3 + values[4] * 5;
}

struct LoadOrder {                          // TESDataHandler with its two arrays of files
    std::vector<std::vector<uint8_t>> files;
    std::vector<uint64_t> full, light;
    std::vector<uint8_t> handler = std::vector<uint8_t>(0x1000);

    void Set(const std::vector<std::string>& fullNames, const std::vector<std::string>& lightNames)
    {
        files.clear();
        full.clear();
        light.clear();
        for (const auto* names : { &fullNames, &lightNames })
            for (const std::string& name : *names) {
                files.emplace_back(0x400);
                std::memcpy(files.back().data() + 0x70, name.c_str(), name.size() + 1);
            }
        for (size_t i = 0; i < files.size(); ++i)
            (i < fullNames.size() ? full : light).push_back(reinterpret_cast<uint64_t>(files[i].data()));
        for (const auto& [offset, list] : { std::pair{ 0xFC0, &full }, std::pair{ 0xFD8, &light } }) {
            Put(handler.data() + offset, reinterpret_cast<uint64_t>(list->data()));
            Put(handler.data() + offset + 8, static_cast<uint32_t>(list->capacity()));
            Put(handler.data() + offset + 16, static_cast<uint32_t>(list->size()));
        }
        Put(At(0x58CF080), reinterpret_cast<uint64_t>(handler.data()));
    }
};

// ---- F4SE's side ----
static void (*g_listener)(F4SEMessage*);
static std::mutex g_taskLock;
static std::deque<void*> g_tasks;

static bool Register(uint32_t, const char* sender, void (*handler)(F4SEMessage*))
{
    CHECK(std::string(sender) == "F4SE");
    g_listener = handler;
    return true;
}
static void AddTask(void* task)
{
    std::scoped_lock hold(g_taskLock);
    g_tasks.push_back(task);
}
static F4SEMessagingInterface g_messaging{ 1, &Register, nullptr, nullptr };
static F4SETaskInterface g_taskInterface{ 2, &AddTask, &AddTask };
static void* Allocate(uint32_t, size_t size)
{
    static uint8_t* const pool = NearMemory(0x10000);
    static size_t used = 0;
    return pool ? pool + std::exchange(used, used + size) : nullptr;
}
static F4SETrampolineInterface g_trampoline{ 1, &Allocate, nullptr };
static void* Query(uint32_t id) { return id == kF4SEMessaging ? static_cast<void*>(&g_messaging) : id == kF4SETask ? &g_taskInterface : id == kF4SETrampoline ? static_cast<void*>(&g_trampoline) : nullptr; }

static void Send(uint32_t type, const void* data = nullptr, uint32_t size = 0)
{
    F4SEMessage m{ "F4SE", type, size, const_cast<void*>(data) };
    g_listener(&m);
}

// One turn of the game's main loop. F4SE is built with Visual C++: Run is in slot 1 of the table, and `delete`
// calls slot 0 with 1, meaning "and free the memory".
static void Turn()
{
    for (;;) {
        void* task;
        {
            std::scoped_lock hold(g_taskLock);
            if (g_tasks.empty())
                break;
            task = g_tasks.front();
            g_tasks.pop_front();
        }
        void** table = *static_cast<void***>(task);
        reinterpret_cast<void (*)(void*)>(table[1])(task);
        reinterpret_cast<void* (*)(void*, uint32_t)>(table[0])(task, 1);
    }
    Sleep(20);
}

static bool Until(const std::function<bool()>& done, int seconds = 15)
{
    for (const uint64_t end = GetTickCount64() + seconds * 1000ull; GetTickCount64() < end; Turn())
        if (done())
            return true;
    return done();
}

static std::string ReadText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return { std::istreambuf_iterator<char>(in), {} };
}
static void WriteFile(const fs::path& p, const std::vector<uint8_t>& bytes, size_t length)
{
    std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(length));
}

static bool InUse(const fs::path& p)        // whether anyone has it open
{
    const HANDLE file = CreateFileW(p.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    const bool busy = file == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION;
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    return busy;
}

// F4SE's part of a save says which save it belongs to. F4SE deletes the old file and makes a new one (HandleSaveGlobalData).
static std::string PartnerText(uint32_t number, size_t size = 40) { std::string s = "F4SE's part of save " + std::to_string(number) + "."; s.resize(std::max(size, s.size()), '.'); return s; }
static void WritePartner(const fs::path& p, const std::string& text)
{
    if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES)
        CHECK(DeleteFileW(p.c_str()));
    const HANDLE file = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
    CHECK(file != INVALID_HANDLE_VALUE);
    DWORD wrote = 0;
    WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &wrote, nullptr);
    CloseHandle(file);
}

// The game's steps in its order: .tmp, F4SE's messages around the writing, F4SE's own file, the rename at the end.
struct SaveOptions { bool cut = false, stuck = false, partner = true; size_t partnerSize = 40; std::function<void()> during = [] {}; };
static void Save(const fs::path& folder, const std::string& name, FakeSave save, SaveOptions options = {})
{
    if (save.savedAt == FakeSave().savedAt)
        save.savedAt = std::time(nullptr);
    const std::vector<uint8_t> bytes = save.Build();
    const fs::path fos = folder / (name + ".fos"), unfinished = folder / (name + ".fos.tmp");
    fs::remove(unfinished);
    char saveName[260] = {};
    name.copy(saveName, 259);
    WriteFile(unfinished, bytes, 100);
    std::thread([&] { Send(kPreSaveGame, saveName, static_cast<uint32_t>(name.size())); }).join();     // not always the main thread
    options.during();
    WriteFile(unfinished, bytes, options.cut ? bytes.size() * 2 / 3 : bytes.size());
    if (options.partner)
        WritePartner(folder / (name + ".f4se"), PartnerText(save.number, options.partnerSize));
    Send(kPostSaveGame, saveName, static_cast<uint32_t>(name.size()));
    std::memset(saveName, '?', 259);        // the name isn't the plugin's to keep
    Sleep(400);
    if (!options.stuck)
        fs::rename(unfinished, fos);
}

static void Load(const std::string& name, bool worked = true, const std::function<void()>& during = [] {})
{
    Send(kPreLoadGame, name.c_str(), static_cast<uint32_t>(name.size()));
    during();
    Send(kPostLoadGame, reinterpret_cast<const void*>(static_cast<uintptr_t>(worked)), 1);
}

int main(int count, char** words)
{
    const std::string part = count == 4 ? words[3] : "";
    if (part != "saves" && part != "loads" && part != "warnings" && part != "busy" && part != "backups" && part != "nospace" && part != "full") {
        std::printf("fake_game <SaveHealth.dll> <work folder> <saves|loads|warnings|busy|backups|nospace|full>\n");
        return 3;
    }
    g_mainThread = GetCurrentThreadId();
    const fs::path work = fs::absolute(words[2]), user = work / "My Games" / "Fallout4", saves = user / "Saves", plugins = work / "Plugins";
    fs::remove_all(user);
    fs::remove_all(plugins);
    fs::create_directories(saves);
    fs::create_directories(plugins);
    fs::copy_file(words[1], plugins / "SaveHealth.dll", fs::copy_options::overwrite_existing);
    std::ofstream(plugins / "SaveHealth.ini") << "[General]\nbCheckSaves=1\nbShowMessages=1\niWaitSeconds=2\niMessageDelay=1\n" << (part == "loads" ? "bCollectWarnings=0\n" : "") << "[Backups]\n"
                                               << (part == "loads"     ? "bKeepBackups=0\n"
                                                   : part == "nospace" ? "iKeepFreeMB=9999999\n"
                                                   : part == "backups" ? "iKeepFreeMB=0\niPairsPerCharacter=3\niMinutesApart=0\n"
                                                                       : "iKeepFreeMB=0\n");

    // Only two parts have the game's function for warnings. In the others the plugin finds zeros there and has to do without.
    WarningFunction warn = nullptr;
    if (part == "warnings" || part == "loads")
        warn = PutSaveGameWarning(&GameWarning);
    uint8_t before[80];
    std::memcpy(before, At(kSaveGameWarning), sizeof before);

    const HMODULE dll = LoadLibraryW((plugins / "SaveHealth.dll").c_str());
    if (!dll) {
        std::printf("the plugin doesn't load, error %lu\n", GetLastError());
        return 1;
    }
    const auto query = reinterpret_cast<bool (*)(const F4SEInterface*, PluginInfo*)>(reinterpret_cast<void*>(GetProcAddress(dll, "F4SEPlugin_Query")));
    const auto load = reinterpret_cast<bool (*)(const F4SEInterface*)>(reinterpret_cast<void*>(GetProcAddress(dll, "F4SEPlugin_Load")));
    CHECK(query && load);
    F4SEInterface f4se{ 0x00060170, kRuntime_1_10_163, 0, 0, &Query, [] { return 9u; }, [] { return 1u; } };
    PluginInfo info{};
    F4SEInterface later = f4se;
    later.runtimeVersion = 0x010A3D80;      // 1.10.984
    CHECK(!query(&later, &info));
    CHECK(query(&f4se, &info) && std::string(info.name) == "SaveHealth");
    CHECK(load(&f4se));
    CHECK(g_listener != nullptr);
    CHECK((std::memcmp(before, At(kSaveGameWarning), sizeof before) != 0) == (part == "warnings"));

    // Before the game has set anything up, messages must do no harm.
    Send(kInputLoaded);
    Send(kPostSaveGame, "Early", 5);
    Load("Early");

    // The game's memory, at the offsets of 1.10.163.
    const std::string folder = user.string() + "\\";
    std::memcpy(At(0x5EDB640), folder.c_str(), folder.size() + 1);
    Put(At(0x36D5168), "Saves\\");
    uint8_t* show = At(0xAE1E90);           // mov rax, <function>; jmp rax
    Put(show, static_cast<uint16_t>(0xB848));
    Put(show + 2, &ShowHUDMessage);
    Put(show + 10, static_cast<uint16_t>(0xE0FF));
    DWORD old;
    CHECK(VirtualProtect(show, 16, PAGE_EXECUTE_READWRITE, &old));
    LoadOrder order;
    FakeSave usual;
    order.Set(usual.full, usual.light);
    std::thread([] { Send(kGameLoaded); }).join();

    const auto log = [&] { return ReadText(user / "F4SE" / "SaveHealth.log"); };
    const auto json = [&] { return ReadText(user / "F4SE" / "SaveHealth.json"); };
    const auto logged = [&](const std::string& text) { return Until([&] { return log().find(text) != std::string::npos; }); };
    CHECK(logged("Watching"));
    CHECK(log().find(part == "warnings" ? "Collecting the game's own warnings." : part == "loads" ? "None of the game's code is changed." : "can't be collected: the function doesn't begin as expected") != std::string::npos);

    // A healthy save says nothing on screen. The other parts need these two as well.
    Save(saves, "Save1", usual);
    CHECK(logged("Save1.fos: good"));
    CHECK(Until([&] { return json().find("\"file\": \"Save1.fos\", \"result\": \"good\"") != std::string::npos; }));
    CHECK(g_shown.empty() || part == "nospace");      // that part expects one

    // The next one shows what grew.
    FakeSave grown = usual;
    grown.records.push_back({ 0x02000900, std::string(5000, 'g') });
    Save(saves, "Save2", grown);
    CHECK(logged("MyMod.esp"));
    CHECK(log().find("+1 record ") != std::string::npos);
    CHECK(g_shown.empty() || part == "nospace");

    if (part == "saves") {
        // Cut short.
        Save(saves, "Save3", usual, { true });
        CHECK(Until([] { return !g_shown.empty(); }));
        CHECK(g_shown.size() == 1 && g_shown[0].find("This save looks incomplete") == 0);
        CHECK(logged("cut short"));
        g_shown.clear();

        // Never finished: the .tmp stays.
        Save(saves, "Save4", usual, { false, true });
        CHECK(Until([] { return !g_shown.empty(); }));
        CHECK(g_shown.size() == 1 && g_shown[0].find("could not finish this save") != std::string::npos);
        CHECK(logged("Free disk space"));
        g_shown.clear();

        // A quicksave replaces a file of the same name: the old one must not be taken for the new one.
        Save(saves, "Quicksave0", usual);
        CHECK(logged("Quicksave0.fos: good"));
        Sleep(2500);
        Save(saves, "Quicksave0", usual, { true, false, false });
        CHECK(logged("Quicksave0.fos: damaged"));
        CHECK(logged(".f4se file is older"));
        CHECK(Until([] { return !g_shown.empty(); }));
        g_shown.clear();

        Save(saves, "Save5", usual, { false, false, false });
        CHECK(logged(".f4se file is missing"));

    }
    if (part == "loads") {
        // Loading with everything there, then without two of the plugins.
        Load("Save1");
        CHECK(Until([&] { const std::string j = json(); return j.find("\"event\": \"load\"") != std::string::npos && j.find("\"missingPlugins\": []") != std::string::npos; }));
        CHECK(g_shown.empty());
        order.Set({ "Fallout4.esm", "DLCRobot.esm" }, { "ccTest.esl" });
        Load("Save1.fos");
        CHECK(Until([] { return !g_shown.empty(); }));
        CHECK(g_shown.size() == 1 && g_shown[0] == "2 plugins are missing, such as MyMod.esp. 3 saved records of theirs won't be in your next save.");
        CHECK(json().find("{\"name\": \"MyMod.esp\", \"records\": 2}") != std::string::npos);
        g_shown.clear();
        order.Set({ "Fallout4.esm", "DLCRobot.esm", "MyMod.esp" }, { "ccTest.esl" });
        Load("Save1");
        CHECK(Until([] { return !g_shown.empty(); }));
        CHECK(!g_shown.empty() && g_shown[0] == "Small.esl is missing. 1 saved record of it won't be in your next save.");
        g_shown.clear();

        // A load that failed is left alone, and so is a load order that doesn't look like one.
        Load("Save2", false);
        order.Set({ "Nonsense.esm" }, {});
        Load("Save2");
        CHECK(logged("The load order couldn't be read"));
        Put(At(0x58CF080), uint64_t{ 0xDEAD0000 });
        Load("Save2");
        Until([] { return false; }, 2);
        CHECK(g_shown.empty());

    }
    if (part == "warnings") {
        const auto text = [](uint32_t offset, const char* words) { return static_cast<const char*>(std::memcpy(At(offset), words, std::strlen(words) + 1)); };
        const char* const kept = text(0x2D40000, "Could not find form %08X with change flags %08X during BGSSaveLoadGame::SaveGame()");
        const char* const pose = text(0x2D40200, "Behavior ragdoll save/load state mismatch. Actor %s %08X pose may be incorrect.");
        const char* const changed = text(0x2D40400, "(Load Error) Form '%s' (%08X) was saved with form type %s, but currently has form type %s.  Its loading will be skipped.");
        const char* const gone = text(0x2D37A60, "test: base %08X of %08X is gone");         // the game's own words aren't known here
        const char* const missing = text(0x2D36B10, "test: no plugin %s");
        int raised = 0;

        // While saving: in the log and the JSON, not on the screen.
        Save(saves, "Save3", usual, { false, false, true, 40, [&] { warn(kept, 0x02000900, 1, 0, 0, 0); warn(kept, 0x02000900, 1, 0, 0, 0); warn(kept, 0xFE001900, 1, 0, 0, 0); raised += 3; } });
        CHECK(logged("Save3.fos:\nThe game raised 3 warnings while saving:\n"));
        CHECK(log().find("  [MyMod.esp] Could not find form 02000900 with change flags 00000001 during BGSSaveLoadGame::SaveGame()  (2 times)\n") != std::string::npos);
        CHECK(log().find("  [Small.esl] Could not find form FE001900") != std::string::npos);
        CHECK(Until([&] { return json().find("\"warnings\": {\"total\": 3, \"dropped\": 0, \"list\": [{\"when\": \"save\", \"plugin\": \"MyMod.esp\"") != std::string::npos; }));
        CHECK(json().find("\"warnings\": null") != std::string::npos);      // the two saves before it
        CHECK(g_shown.empty());

        // While loading: one line for what was skipped. Bad addresses among the values do no harm: normally the game
        // never looks at them, so nobody would have noticed.
        warn(pose, "Dogmeat", 0x0001D162, 0, 0, 0);
        ++raised;
        Load("Save1", true, [&] {
            warn(changed, "MyGun", 0x02000801, "WEAP", "ARMO", 0);
            warn(changed, reinterpret_cast<const char*>(uint64_t{ 0xDEAD0000 }), 0x02000802, nullptr, reinterpret_cast<const char*>(~0ull), 0);
            warn(gone, 0x02000803, 0xFF000900, 0, 0, 0);
            std::thread([&] { warn(gone, 0, 0xFF000901, 0, 0, 0); }).join();
            warn(pose, "Dogmeat", 0x0001D162, 0, 0, 0);
            raised += 5;
        });
        CHECK(Until([] { return !g_shown.empty(); }));
        CHECK(g_shown.size() == 1 && g_shown[0] == "The game skipped 4 saved records while loading, most of them of MyMod.esp. Details are in SaveHealth.log.");
        CHECK(logged("Save1.fos:\nThe game raised 5 warnings while loading:\n"));
        CHECK(log().find("[MyMod.esp] (Load Error) Form '?' (02000802) was saved with form type (null), but currently has form type ?.") != std::string::npos);
        CHECK(log().find("[made during play] test: base 00000000 of FF000901 is gone") != std::string::npos);
        CHECK(log().find("The game raised 1 warning while playing:\n  [Fallout4.esm] Behavior ragdoll") != std::string::npos);
        g_shown.clear();

        // Harmless ones stay off the screen, and a missing plugin is mentioned once and not twice.
        Load("Save2", true, [&] { warn(pose, "Dogmeat", 0x0001D162, 0, 0, 0); ++raised; });
        CHECK(Until([&] { const std::string l = log(); return l.find("Save2.fos:\nThe game raised 1 warning while loading:") != std::string::npos; }));
        CHECK(g_shown.empty());
        order.Set({ "Fallout4.esm", "DLCRobot.esm" }, usual.light);
        Load("Save1", true, [&] { warn(missing, "MyMod.esp", 0, 0, 0, 0); ++raised; });
        CHECK(Until([] { return !g_shown.empty(); }));
        CHECK(logged("[MyMod.esp] test: no plugin MyMod.esp"));
        Until([] { return false; }, 1);
        CHECK(g_shown.size() == 1 && g_shown[0].starts_with("MyMod.esp is missing."));
        g_shown.clear();
        order.Set(usual.full, usual.light);

        // A flood from four threads. The game must not notice: neither what it gets nor how long it takes.
        const int already = g_warnings;
        CHECK(already == raised);
        const uint64_t sum = g_warningSum;
        std::atomic<uint64_t> expected = 0;
        double each = 0;
        Load("Save1", true, [&] {
            LARGE_INTEGER from, to, frequency;
            QueryPerformanceFrequency(&frequency);
            QueryPerformanceCounter(&from);
            std::vector<std::thread> threads;
            for (uint64_t t = 0; t < 4; ++t)
                threads.emplace_back([&, t] {
                    for (uint64_t i = 0; i < 5000; ++i) {
                        warn(changed, "SomeEditorID", 0x02000000 + t * 0x10000 + i, "WEAP", "ARMO", i);
                        expected += reinterpret_cast<uint64_t>(changed) + reinterpret_cast<uint64_t>("SomeEditorID") + (0x02000000 + t * 0x10000 + i) * 3 + i * 5;
                    }
                });
            for (std::thread& t : threads)
                t.join();
            QueryPerformanceCounter(&to);
            each = 1e6 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(frequency.QuadPart) / 20000;
        });
        std::printf("20,000 warnings from four threads: %.2f us each\n", each);
        CHECK(g_warnings == already + 20000 && g_warningSum - sum == expected);
        CHECK(logged("  15,904 more didn't fit in the list."));
        CHECK(Until([] { return !g_shown.empty(); }));
        CHECK(!g_shown.empty() && g_shown[0] == "The game skipped at least 4,096 saved records of MyMod.esp while loading. Details are in SaveHealth.log.");
        g_shown.clear();
        CHECK(At(kSaveGameWarning)[0] == 0xE9 && std::memcmp(before + 5, At(kSaveGameWarning) + 5, sizeof before - 5) == 0);
    }
    if (part == "busy") {
        // The game can delete or replace a save at any moment.
        bool blocked = false;
        for (int i = 0; i < 25; ++i) {
            Save(saves, "Busy", usual);
            for (int k = 0; k < 10; ++k) {
                Sleep(5);
                if (k == i % 10)
                    blocked |= !DeleteFileW((saves / "Busy.fos").c_str());
            }
        }
        CHECK(!blocked);

        // Once the game begins a newer save, the plugin must let go of the old file at once: Windows can refuse to
        // replace a file that is open. A large save makes sure some of these moments fall in the middle of a read.
        FakeSave large = usual;
        large.scriptBytes = 150 << 20;
        int reading = 0, stillOpen = 0;
        uint64_t slowest = 0;               // ms that this holds up the game
        for (int i = 0; i < 6; ++i) {
            Save(saves, "Large", large);
            bool open = false;
            for (const uint64_t end = GetTickCount64() + 3000; !open && GetTickCount64() < end;)
                open = InUse(saves / "Large.fos");
            reading += open;
            const uint64_t signal = GetTickCount64();
            Send(kPreSaveGame, "Large", 5);         // returns only when the file is closed
            slowest = std::max(slowest, GetTickCount64() - signal);
            stillOpen += InUse(saves / "Large.fos");
        }
        std::printf("caught in the middle of a read: %d of 6; still open afterwards: %d; held up the save for at most %llu ms\n", reading, stillOpen, static_cast<unsigned long long>(slowest));
        CHECK(reading > 0);
        CHECK(stillOpen == 0 && slowest <= 50);
        Save(saves, "Last", usual);
        CHECK(Until([&] { return log().find("Last.fos: good") != std::string::npos; }, 60));    // the worker has caught up
        CHECK(g_shown.empty());                 // a newer save under way must not look like one that never finished
        for (const std::string& text : g_shown)
            std::printf("false alarm: %s\n", text.c_str());
    }
    const auto kept = [&](const std::string& save) { return savehealth::ListBackups({ user / "Save Health Backups" }, save, "Nora"); };
    // Every backup is a good save with the .f4se that F4SE wrote during that same save.
    const auto allMatch = [&](const std::string& save) {
        const std::vector<savehealth::Backup> all = kept(save);
        return std::all_of(all.begin(), all.end(), [](const savehealth::Backup& b) {
            const std::string text = ReadText(b.folder / b.save), partner = ReadText((b.folder / b.save).replace_extension(".f4se"));
            const savehealth::SaveReport r = savehealth::CheckSave({ text.begin(), text.end() });
            return r.verdict == savehealth::Verdict::Good && partner.starts_with(PartnerText(r.saveNumber, 0));
        });
    };
    if (part == "backups") {
        const auto save = [&](const std::string& name, uint32_t number, SaveOptions options = {}) {
            FakeSave s = usual;
            s.number = number;
            s.savedAt = std::time(nullptr) + number;                // a second or more apart, without the waiting
            Save(saves, name, s, options);
        };
        const std::string tail = "_1A2B3C4DM4E6F7261_SanctuaryHillsWorld_000134_20251231140640_12_2";
        const auto newest = [&](uint32_t number) {
            return Until([&] { const auto all = kept("Save1" + tail); return !all.empty() && ReadText((all[0].folder / all[0].save).replace_extension(".f4se")).starts_with(PartnerText(number, 0)); });
        };
        save("Save1" + tail, 1);
        CHECK(newest(1));
        const std::vector<savehealth::Backup> first = kept("Save1" + tail);
        CHECK(first.size() == 1 && first[0].folder.parent_path().filename() == "Nora (1A2B3C4D)");
        CHECK(!first.empty() && ReadText(first[0].folder / first[0].save) == ReadText(saves / ("Save1" + tail + ".fos")));
        CHECK(!first.empty() && fs::last_write_time(first[0].folder / first[0].save) == fs::last_write_time(saves / ("Save1" + tail + ".fos")));
        CHECK(json().find("\"backup\": \"Nora (1A2B3C4D)/") != std::string::npos);
        for (uint32_t n = 2; n <= 4; ++n)
            save("Autosave" + std::to_string(n) + tail, n);
        CHECK(newest(4));
        CHECK(logged("removed the older backup"));
        CHECK(kept("Save1" + tail).size() == 3 && allMatch("Save1" + tail));
        CHECK(g_shown.empty());

        // A damaged save isn't copied, pushes nothing out, and the message says what there is to go back to.
        save("Save5" + tail, 5, { true });
        CHECK(Until([] { return !g_shown.empty(); }));
        const std::string good = "This save looks incomplete. Don't rely on it. Last good backup: ";
        CHECK(g_shown.size() == 1 && g_shown[0].starts_with(good) && g_shown[0].ends_with(".") && g_shown[0].size() >= good.size() + 6);
        CHECK(kept("Save1" + tail).size() == 3 && newest(4) && allMatch("Save1" + tail));
        g_shown.clear();

        // A save made while the game closes is seen at the next load. Loading an older one makes no copy.
        FakeSave closing = usual;
        closing.number = 6;
        closing.savedAt = std::time(nullptr) + 6;
        const std::vector<uint8_t> bytes = closing.Build();
        WriteFile(saves / ("Exitsave0" + tail + ".fos"), bytes, bytes.size());
        WritePartner(saves / ("Exitsave0" + tail + ".f4se"), PartnerText(6));
        Load("Exitsave0" + tail);
        CHECK(newest(6));
        Load("Save1" + tail);
        CHECK(Until([&] { const std::string j = json(); return j.rfind("\"backup\": null") != std::string::npos && j.rfind("\"backup\": null") > j.rfind("Exitsave0"); }));
        CHECK(newest(6) && kept("Save1" + tail).size() == 3);

        // Saves under one name in quick succession, with a large file from F4SE: the pair must never be mixed up, and
        // F4SE must always find its file closed. WritePartner checks that it can delete it and make it again.
        int reading = 0;
        for (uint32_t n = 10; n < 18; ++n) {
            save("Quicksave0" + tail, n, { false, false, true, 60u << 20 });
            for (const uint64_t end = GetTickCount64() + (n % 4 ? 1500 : 0); GetTickCount64() < end;)
                if (InUse(saves / ("Quicksave0" + tail + ".f4se"))) {
                    ++reading;
                    break;
                }
        }
        std::printf("a new save began while the .f4se was being read: %d of 6\n", reading);
        CHECK(reading > 0);
        save("Save20" + tail, 20);
        CHECK(newest(20) && allMatch("Save1" + tail));
        CHECK(g_shown.empty());
    }
    if (part == "nospace") {
        CHECK(Until([] { return !g_shown.empty(); }));          // about the two saves at the top: said once
        CHECK(logged("not backed up: Only"));
        Save(saves, "Save3", usual);
        CHECK(logged("Save3.fos: good"));
        Until([] { return false; }, 1);
        CHECK(g_shown.size() == 1 && g_shown[0] == "The disk is almost full, so your saves are not being backed up.");
        CHECK(kept("Save1").empty());
    }
    if (part == "full") {
        const auto space = [&] { return fs::space(saves).available; };
        CHECK(fs::space(saves).capacity <= (200u << 20));
        if (fs::space(saves).capacity > (200u << 20))
            return Finish();
        CHECK(Until([&] { return kept("Save1").size() == 2; }));
        const fs::path filler = work / "filler";
        const auto leave = [&](uint64_t bytes) {                // fill the disk up to this
            std::ofstream out(filler, std::ios::binary | std::ios::app);
            const std::string block(4096, 'f');
            while (space() > bytes + 4096 && out.write(block.data(), 4096).flush()) {}
        };
        leave(45000);                       // a save needs about 80,000
        Save(saves, "Save3", grown);
        CHECK(Until([] { return !g_shown.empty(); }));
        CHECK(!g_shown.empty() && g_shown[0].starts_with("This save looks incomplete. Don't rely on it. Last good backup: "));
        CHECK(kept("Save1").size() == 2 && allMatch("Save1"));
        g_shown.clear();

        fs::remove(saves / "Save3.fos");    // room for the next save, not for a copy of it
        fs::remove(filler);
        leave(130000);
        Save(saves, "Save4", usual);
        CHECK(Until([] { return !g_shown.empty(); }));
        CHECK(!g_shown.empty() && g_shown[0] == "The disk is almost full, so your saves are not being backed up.");
        CHECK(kept("Save1").size() == 2 && allMatch("Save1"));
        g_shown.clear();

        fs::remove(filler);
        Save(saves, "Save5", usual);
        CHECK(Until([&] { const auto all = kept("Save1"); return !all.empty() && all[0].save == "Save5.fos"; }));
        CHECK(allMatch("Save1") && g_shown.empty());
        return Finish();
    }
    if (part == "loads") {
        warn("%s", "no one listens", 0, 0, 0, 0);
        CHECK(g_warnings == 1 && std::memcmp(before, At(kSaveGameWarning), sizeof before) == 0);
    }
    if (part == "loads")
        CHECK(!fs::exists(user / "Save Health Backups"));       // switched off in the .ini
    CHECK(log().find("The check stopped") == std::string::npos);

    // The files the plugin wrote, and nothing else changed.
    size_t files = 0;
    for (const auto& entry : fs::directory_iterator(saves)) {
        const std::string name = entry.path().filename().string();
        files += name.starts_with("Save") || name.starts_with("Quicksave") || name.starts_with("Autosave") || name.starts_with("Exitsave") || name.starts_with("Busy") || name.starts_with("Last") || name.starts_with("Large") ? 0 : 1;
    }
    CHECK(files == 0);
    CHECK(ReadText(saves / "Save1.fos").size() == usual.Build().size());
    CHECK(fs::exists(user / "F4SE" / "SaveHealth.json") && !fs::exists(user / "F4SE" / "SaveHealth.json.tmp"));
    return Finish();
}
