// A stand-in for Fallout4.exe 1.10.163 that runs the finished SaveHealth.dll from start to end, the way F4SE 0.6.23
// does. Its memory is as large as the game's, so the plugin finds everything at the offsets it expects.
// Usage: fake_game <SaveHealth.dll> <work folder> <saves|loads|busy>    The three parts can run at the same time, each
// in a folder of its own.
#include "../src/plugin/f4se.h"
#include "check.h"
#include "save_builder.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>

namespace fs = std::filesystem;

static uint8_t g_space[0x6A00000];

static uint8_t* At(uint32_t offset)
{
    uint8_t* p = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)) + offset;
    if (p < g_space || p + 512 > g_space + sizeof g_space) {
        std::printf("offset %X is outside the stand-in's memory\n", offset);
        std::exit(3);
    }
    return p;
}

template <class T> static void Put(void* at, T value) { std::memcpy(at, &value, sizeof value); }

// ---- The game's side ----
static std::vector<std::string> g_shown;
static DWORD g_mainThread;
static void ShowHUDMessage(const char* text, const char*, bool, bool)
{
    CHECK(GetCurrentThreadId() == g_mainThread);
    g_shown.push_back(text);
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
static void* Query(uint32_t id) { return id == kF4SEMessaging ? static_cast<void*>(&g_messaging) : id == kF4SETask ? &g_taskInterface : nullptr; }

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

// The game's steps in its order: .tmp, F4SE's messages around the writing, F4SE's own file, the rename at the end.
struct SaveOptions { bool cut = false, stuck = false, partner = true; };
static void Save(const fs::path& folder, const std::string& name, FakeSave save, SaveOptions options = {})
{
    const std::vector<uint8_t> bytes = save.Build();
    const fs::path fos = folder / (name + ".fos"), unfinished = folder / (name + ".fos.tmp");
    fs::remove(unfinished);
    char saveName[260] = {};
    name.copy(saveName, 259);
    WriteFile(unfinished, bytes, 100);
    std::thread([&] { Send(kPreSaveGame, saveName, static_cast<uint32_t>(name.size())); }).join();     // not always the main thread
    WriteFile(unfinished, bytes, options.cut ? bytes.size() * 2 / 3 : bytes.size());
    if (options.partner)
        std::ofstream(folder / (name + ".f4se")) << "F4SE's part";
    Send(kPostSaveGame, saveName, static_cast<uint32_t>(name.size()));
    std::memset(saveName, '?', 259);        // the name isn't the plugin's to keep
    Sleep(400);
    if (!options.stuck)
        fs::rename(unfinished, fos);
}

static void Load(const std::string& name, bool worked = true)
{
    Send(kPreLoadGame, name.c_str(), static_cast<uint32_t>(name.size()));
    Send(kPostLoadGame, reinterpret_cast<const void*>(static_cast<uintptr_t>(worked)), 1);
}

int main(int count, char** words)
{
    const std::string part = count == 4 ? words[3] : "";
    if (part != "saves" && part != "loads" && part != "busy") {
        std::printf("fake_game <SaveHealth.dll> <work folder> <saves|loads|busy>\n");
        return 3;
    }
    g_mainThread = GetCurrentThreadId();
    const fs::path work = fs::absolute(words[2]), user = work / "My Games" / "Fallout4", saves = user / "Saves", plugins = work / "Plugins";
    fs::remove_all(user);
    fs::remove_all(plugins);
    fs::create_directories(saves);
    fs::create_directories(plugins);
    fs::copy_file(words[1], plugins / "SaveHealth.dll", fs::copy_options::overwrite_existing);
    std::ofstream(plugins / "SaveHealth.ini") << "[General]\nbCheckSaves=1\nbShowMessages=1\niWaitSeconds=2\niMessageDelay=1\n";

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

    // A healthy save says nothing on screen. The other parts need these two as well.
    Save(saves, "Save1", usual);
    CHECK(logged("Save1.fos: good"));
    CHECK(Until([&] { return json().find("\"file\": \"Save1.fos\", \"result\": \"good\"") != std::string::npos; }));
    CHECK(g_shown.empty());

    // The next one shows what grew.
    FakeSave grown = usual;
    grown.records.push_back({ 0x02000900, std::string(5000, 'g') });
    Save(saves, "Save2", grown);
    CHECK(logged("MyMod.esp"));
    CHECK(log().find("+1 record ") != std::string::npos);
    CHECK(g_shown.empty());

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
        const auto inUse = [&] {
            const HANDLE file = CreateFileW((saves / "Large.fos").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            const bool busy = file == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION;
            if (file != INVALID_HANDLE_VALUE)
                CloseHandle(file);
            return busy;
        };
        int reading = 0;
        uint64_t slowest = 0;               // ms from the game's signal until the file is closed
        for (int i = 0; i < 6; ++i) {
            Save(saves, "Large", large);
            bool open = false;
            for (const uint64_t end = GetTickCount64() + 3000; !open && GetTickCount64() < end;)
                open = inUse();
            reading += open;
            Send(kPreSaveGame, "Large", 5);
            const uint64_t signal = GetTickCount64();
            while (inUse() && GetTickCount64() < signal + 3000)
                Sleep(1);
            slowest = std::max(slowest, GetTickCount64() - signal);
        }
        std::printf("caught in the middle of a read: %d of 6; closed at most %llu ms after the signal\n", reading, static_cast<unsigned long long>(slowest));
        CHECK(reading > 0);
        CHECK(slowest <= 50);
        Save(saves, "Last", usual);
        CHECK(Until([&] { return log().find("Last.fos: good") != std::string::npos; }, 60));    // the worker has caught up
        CHECK(g_shown.empty());                 // a newer save under way must not look like one that never finished
        for (const std::string& text : g_shown)
            std::printf("false alarm: %s\n", text.c_str());
    }
    CHECK(log().find("The check stopped") == std::string::npos);

    // The files the plugin wrote, and nothing else changed.
    size_t files = 0;
    for (const auto& entry : fs::directory_iterator(saves)) {
        const std::string name = entry.path().filename().string();
        files += name.starts_with("Save") || name.starts_with("Quicksave") || name.starts_with("Busy") || name.starts_with("Last") || name.starts_with("Large") ? 0 : 1;
    }
    CHECK(files == 0);
    CHECK(ReadText(saves / "Save1.fos").size() == usual.Build().size());
    CHECK(fs::exists(user / "F4SE" / "SaveHealth.json") && !fs::exists(user / "F4SE" / "SaveHealth.json.tmp"));
    return Finish();
}
