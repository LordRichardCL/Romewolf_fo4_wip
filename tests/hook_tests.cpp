// The hook on its own, on a function built like the game's: when it must stay away, and that it changes nothing for the
// game when it doesn't.
#include "../src/plugin/hook.h"
#include "../src/plugin/game.h"
#include "check.h"
#include "game_memory.h"

#include <atomic>
#include <cstdarg>
#include <random>
#include <string>
#include <thread>
#include <vector>

struct Call {
    uint64_t message = 0, values[9] = {};
    int count = 0;
    void Set(uint64_t m, const uint64_t* v) { message = m; std::memcpy(values, v, sizeof values); ++count; }
};
static thread_local Call t_game, t_recorded;
static void Game(const char* message, const uint64_t* values) { t_game.Set(reinterpret_cast<uint64_t>(message), values); }
static void Record(uint64_t message, const uint64_t* values)
{
    t_recorded.Set(message, values);
    // What a compiler may do to the registers a function doesn't have to keep.
    static std::atomic<uint64_t> sink;
    sink.fetch_add(message * 31 + values[0], std::memory_order_relaxed);
}

static uint8_t* g_pool;
static size_t g_poolUsed;
static bool g_noPool, g_noRoom, g_far;
static void* Allocate(uint32_t plugin, size_t size)
{
    CHECK(plugin == 9);
    if (g_noRoom || g_poolUsed + size > 0x10000)
        return nullptr;
    if (g_far) {
        for (uint64_t at = 0x10000000000; at < 0x20000000000; at += 0x1000000000)
            if (void* p = VirtualAlloc(reinterpret_cast<void*>(at), size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE))
                return p;
        return nullptr;
    }
    void* p = g_pool + g_poolUsed;
    g_poolUsed += size;
    return p;
}
static F4SETrampolineInterface g_trampoline{ 1, &Allocate, nullptr };
static void* Query(uint32_t id) { return id == kF4SETrampoline && !g_noPool ? &g_trampoline : nullptr; }
static const F4SEInterface g_f4se{ 0x00060170, kRuntime_1_10_163, 0, 0, &Query, [] { return 9u; }, [] { return 1u; } };

// Calls it with values that can't be mistaken for each other. True if both sides got exactly these.
static bool CallAndCompare(WarningFunction warn, std::mt19937_64& random, bool& hooked)
{
    uint64_t v[9];
    for (uint64_t& x : v)
        x = random();
    const auto message = reinterpret_cast<const char*>(random());
    const int game = t_game.count, recorded = t_recorded.count;
    warn(message, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8]);
    hooked = t_recorded.count != recorded;
    const auto same = [&](const Call& c) { return c.message == reinterpret_cast<uint64_t>(message) && std::memcmp(c.values, v, sizeof v) == 0; };
    return t_game.count == game + 1 && same(t_game) && (!hooked || (t_recorded.count == recorded + 1 && same(t_recorded)));
}

#ifdef _MSC_VER
// The same few lines in C++, compiled by the compiler family the game was made with.
static volatile int g_sink;
static void* volatile g_object;
__declspec(noinline) static void Channel(int channel, const char* format, va_list* args) { g_sink = channel + (format != nullptr) + (*args != nullptr); }
__declspec(noinline) static void AddNote(void* object, const char* format, va_list args) { g_sink = (object != nullptr) + (format != nullptr) + *reinterpret_cast<int*>(args); }
__declspec(noinline) static void LikeTheGames(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    Channel(6, format, &args);
    if (void* object = g_object)
        AddNote(object, format, args);
}
#endif

int main()
{
    g_pool = NearMemory(0x10000);
    CHECK(g_pool != nullptr);
    if (!g_pool)
        return Finish();
    std::mt19937_64 random(163);
    uint8_t before[80];
    const auto keep = [&] { std::memcpy(before, At(kSaveGameWarning), sizeof before); };
    const auto untouched = [&] { return std::memcmp(before, At(kSaveGameWarning), sizeof before) == 0; };
    bool hooked = false;

    // When it must stay away: the code isn't there, another plugin's jump, another function with "...", no memory.
    keep();
    CHECK(hook::Install(&g_f4se, &Record).find("doesn't begin as expected, so another plugin may have changed it: 00 00") != std::string::npos && untouched());
    WarningFunction warn = PutSaveGameWarning(&Game);
    DWORD old;
    VirtualProtect(At(kSaveGameWarning), 80, PAGE_EXECUTE_READWRITE, &old);
    Put(At(kSaveGameWarning), uint8_t{ 0xE9 });
    keep();
    CHECK(hook::Install(&g_f4se, &Record).find(": E9 89 4C") != std::string::npos && untouched());
    warn = PutSaveGameWarning(&Game, kSaveLoadGame + 8);
    keep();
    CHECK(hook::Install(&g_f4se, &Record).find("isn't the right one") != std::string::npos && untouched());
    warn = PutSaveGameWarning(&Game);
    keep();
    for (bool* problem : { &g_noPool, &g_noRoom, &g_far }) {
        *problem = true;
        const std::string why = hook::Install(&g_f4se, &Record);
        CHECK(why == (problem == &g_far ? "F4SE's memory is too far away." : "F4SE has no room for it.") && untouched());
        *problem = false;
    }
    CHECK(CallAndCompare(warn, random, hooked) && !hooked);

    // In place: both get everything, five bytes differ, and the page is as protected as before.
    CHECK(hook::Install(&g_f4se, &Record).empty());
    CHECK(At(kSaveGameWarning)[0] == 0xE9 && std::memcmp(before + 5, At(kSaveGameWarning) + 5, 75) == 0);
    MEMORY_BASIC_INFORMATION page{};
    VirtualQuery(At(kSaveGameWarning), &page, sizeof page);
    CHECK(page.Protect == PAGE_EXECUTE_READ);
    bool right = true;
    for (int i = 0; i < 10000; ++i)
        right &= CallAndCompare(warn, random, hooked) && hooked;
    CHECK(right);
    keep();
    CHECK(hook::Install(&g_f4se, &Record).find(": E9 ") != std::string::npos && untouched());      // not twice

    // Put in place while other threads are in the middle of the function, again and again.
    LONG64 first;
    warn = PutSaveGameWarning(&Game);
    std::memcpy(&first, At(kSaveGameWarning), 8);
    VirtualProtect(At(kSaveGameWarning), 80, PAGE_EXECUTE_READWRITE, &old);
    std::atomic<bool> stop = false;
    std::atomic<int> wrong = 0, plain = 0, caught = 0;
    std::vector<std::thread> threads;
    for (int t = 0; t < 3; ++t)
        threads.emplace_back([&, t] {
            std::mt19937_64 mine(static_cast<unsigned>(t));
            for (bool hit; !stop;) {
                wrong += !CallAndCompare(warn, mine, hit);
                ++(hit ? caught : plain);
            }
        });
    int installed = 0;
    for (int i = 0; i < 500; ++i) {
        installed += hook::Install(&g_f4se, &Record).empty();
        SwitchToThread();
        InterlockedExchange64(reinterpret_cast<LONG64*>(At(kSaveGameWarning)), first);
        SwitchToThread();
    }
    stop = true;
    for (std::thread& t : threads)
        t.join();
    std::printf("installed %d times under way: %d calls with it, %d without, %d wrong\n", installed, caught.load(), plain.load(), wrong.load());
    CHECK(installed == 500 && wrong == 0 && caught > 100 && plain > 100);

    // How long the game waits for one warning: a new one each time, with an editor ID and two names of types.
    static savehealth::WarningList list(game::Base(), game::ImageSize(), &game::ReadBytes);
    const uint64_t start = GetTickCount64();
    int count = 0;
    for (; GetTickCount64() - start < 500; ++count) {
        const uint64_t values[9] = { reinterpret_cast<uint64_t>("SomeEditorID"), 0x02000000u + static_cast<uint64_t>(count), reinterpret_cast<uint64_t>("WEAP"), reinterpret_cast<uint64_t>("ARMO") };
        list.Add(reinterpret_cast<uint64_t>("Form '%s' (%08X) was saved with form type %s, but currently has form type %s."), values);
        if (count % 4000 == 3999)
            list.Take();
    }
    std::printf("one warning takes %.2f us\n", 500000.0 / count);

#ifdef _MSC_VER
    LikeTheGames("%d", 1);
    const auto* code = reinterpret_cast<const uint8_t*>(&LikeTheGames);
    std::printf("Visual C++ makes this of it:");
    for (int i = 0; i < 80; ++i)
        std::printf(" %02X", code[i]);
    std::printf("\n");
    CHECK(std::memcmp(code, &first, 8) == 0 && std::memcmp(code + 5, At(kSaveGameWarning) + 5, 15) == 0);
#endif
    return Finish();
}
