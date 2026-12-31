#include "../src/core/warnings.h"
#include "check.h"

#include <cstring>
#include <string>
#include <thread>

using namespace savehealth;

// Stands in for the game's memory. Reading outside it fails, as it does for a bad address in the real thing.
alignas(4096) static char g_memory[16 * 4096];
static size_t g_used;
static bool Read(uint64_t address, void* out, size_t size)
{
    const auto start = reinterpret_cast<uint64_t>(g_memory);
    if (address < start || address - start > sizeof g_memory - size)
        return false;
    std::memcpy(out, reinterpret_cast<const void*>(address), size);
    return true;
}
static uint64_t Text(const std::string& s)
{
    std::memcpy(g_memory + g_used, s.c_str(), s.size() + 1);
    g_used += s.size() + 1;
    return reinterpret_cast<uint64_t>(g_memory + g_used - s.size() - 1);
}
static uint64_t Base() { return reinterpret_cast<uint64_t>(g_memory); }

template <class... T> static void Raise(WarningList& list, uint64_t format, T... values)
{
    const uint64_t all[] = { static_cast<uint64_t>(values)..., 0xBAD, 0xBAD, 0xBAD, 0xBAD, 0xBAD, 0xBAD, 0xBAD, 0xBAD };
    list.Add(format, all);
}

int main()
{
    const LoadOrder order{ { "Fallout4.esm", "DLCRobot.esm", "MyMod.esp" }, { "Small.esl", "Other.esl" } };
    static WarningList first(Base(), sizeof g_memory, &Read), second(Base(), sizeof g_memory, &Read);
    WarningList* current = &first;
    const auto take = [&] {
        const WarningList::Taken t = current->Take();
        return Summarize(t.warnings, t.formats, order);
    };
    const auto one = [&] {
        const std::vector<Warning> all = take();
        CHECK(all.size() == 1);
        return all.empty() ? Warning{} : all[0];
    };

    // Form IDs.
    CHECK(OwnerOf(0x00000014, order) == "Fallout4.esm" && OwnerOf(0x02ABCDEF, order) == "MyMod.esp");
    CHECK(OwnerOf(0xFE000800, order) == "Small.esl" && OwnerOf(0xFE001FFF, order) == "Other.esl" && OwnerOf(0xFE002000, order).empty());
    CHECK(OwnerOf(0, order).empty() && OwnerOf(0x03000001, order).empty() && OwnerOf(0xFF000001, order).empty() && OwnerOf(0x01000001, {}).empty());

    // Messages.
    Spec specs[kMaxArgs];
    CHECK(ReadFormat("%s 100%% %08X %-5d%I64u %llu %p %.3f %i", specs) == 8);
    CHECK(specs[0].kind == 's' && specs[1].kind == 'X' && specs[1].at == 9 && specs[1].length == 4 && !specs[1].wide && specs[3].wide && specs[4].wide && specs[5].kind == 'p' && specs[7].kind == 'd');
    CHECK(ReadFormat("%u %n %u", specs) == 1 && ReadFormat("%*d", specs) == 0 && ReadFormat("50%", specs) == 0 && ReadFormat("%", specs) == 0);
    CHECK(ReadFormat("%999d", specs) == 0 && ReadFormat("%d%d%d%d%d%d%d%d%d%d", specs) == kMaxArgs && ReadFormat("", specs) == 0);

    const uint64_t changed = Text("(Load Error) Form '%s' (%08X) was saved with form type %s, but currently has form type %s.  Its loading will be skipped.\n");
    first.Now(Phase::Loading);
    Raise(first, changed, Text("MyGun"), 0xFFFFFFFF02000812u, Text("WEAP"), Text("ARMO"));       // the upper half of a 32-bit value is anything
    Warning w = one();
    CHECK(w.text == "(Load Error) Form 'MyGun' (02000812) was saved with form type WEAP, but currently has form type ARMO.  Its loading will be skipped.");
    CHECK(w.plugin == "MyMod.esp" && w.phase == Phase::Loading && w.count == 1 && w.loses && !w.meaning.empty() && !w.created);
    CHECK(take().empty());

    Raise(first, Text("%i %u %d 5%% %x %5u|%-4d|%I64d %c%c"), 0xFFFFFFFFu, 0xFFFFFFFFu, 7, 0xABC, 42, 3, static_cast<uint64_t>(-5), 'o');
    CHECK(one().text == "-1 4294967295 7 5% abc    42|3   |-5 o%c");        // the ninth value isn't kept
    Raise(first, Text("%.1f"), 0x3FF8000000000000u);
    CHECK(one().text == "1.5");
    first.Now(Phase::Playing);
    Raise(first, Text("Item: %p and %p"), 0x12345678, 0);
    CHECK(one().text == "Item: (address) and (null)");

    // Which of the values is the record: neither flags nor a stack number.
    const uint64_t kept = Text("Could not find form %08X with change flags %08X during BGSSaveLoadGame::SaveGame()");
    Raise(first, kept, 0xFE001900u, 0x02000001);
    CHECK(one().plugin == "Other.esl");
    Raise(first, kept, 0x7F000001, 0x02000001);
    CHECK(one().plugin.empty());
    Raise(first, Text("Reference %s %08X with type %s and with changes %08X could not revert its changed location"), Text("a"), 0xFF000812u, Text("REFR"), 0x02000001);
    w = one();
    CHECK(w.plugin.empty() && w.created);

    // Those known only by their address in the game: the values come from the table. Here the game starts such that the
    // text lands on 0x2D37A60, "what a placed object was made from is gone".
    {
        const uint64_t text = Text("base %08X ref %08X");
        static WarningList other(text - 0x2D37A60, 0x6000000, &Read);
        other.Now(Phase::Loading);
        Raise(other, text, 0x01000F00, 0xFF000A00u);
        Raise(other, text, 0, 0xFF000A01u);                 // its plugin is gone, so the ID is 0
        Raise(other, text, 0, 0x02000A02);
        const WarningList::Taken t = other.Take();
        const std::vector<Warning> all = Summarize(t.warnings, t.formats, order);
        CHECK(all.size() == 3 && all[0].loses);
        int found = 0;
        for (const Warning& x : all)
            found += (x.plugin == "DLCRobot.esm" && !x.created) || (x.plugin.empty() && x.created) || (x.plugin == "MyMod.esp" && !x.created);
        CHECK(found == 3);
        CHECK(SkippedLine(all, 0) == "The game skipped 3 saved records while loading. Details are in SaveHealth.log.");
    }
    {
        const uint64_t text = Text("no plugin %s");
        static WarningList other(text - 0x2D36B10, 0x6000000, &Read);
        other.Now(Phase::Loading);
        Raise(other, text, Text("Gone.esp"));
        const WarningList::Taken t = other.Take();
        const std::vector<Warning> all = Summarize(t.warnings, t.formats, order);
        CHECK(all.size() == 1 && all[0].plugin == "Gone.esp" && all[0].missingPlugin);
        CHECK(SkippedLine(all, 0).empty());                    // the check of the save says this better
    }

    // Repeats count as one, unless anything about them differs.
    first.Now(Phase::Loading);
    for (int i = 0; i < 1000; ++i)
        Raise(first, changed, reinterpret_cast<uint64_t>(g_memory + 1), 0x02000001 + i % 3 / 2, 0, 0);
    first.Now(Phase::Saving);
    Raise(first, changed, reinterpret_cast<uint64_t>(g_memory + 1), 0x02000001, 0, 0);
    std::vector<Warning> all = take();
    CHECK(all.size() == 3 && all[0].count == 667 && all[1].count == 333 && all[2].count == 1 && all[2].phase == Phase::Saving);
    CHECK(all[0].text.find("form type (null), but") != std::string::npos);
    CHECK(SkippedLine(all, 0) == "The game skipped 1,000 saved records of MyMod.esp while loading. Details are in SaveHealth.log.");
    const std::string text = WarningsText(all, 5), json = WarningsJson(all, 5);
    CHECK(text.find("The game raised 1,000 warnings while loading:\n  [MyMod.esp] (Load Error)") == 0 && text.find("(667 times)") != std::string::npos);
    CHECK(text.find("The game raised 1 warning while saving:") != std::string::npos && text.find("5 more didn't fit") != std::string::npos);
    CHECK(json.find("{\"total\": 1006, \"dropped\": 5, \"list\": [{\"when\": \"load\", \"plugin\": \"MyMod.esp\", \"losesData\": true, \"count\": 667, ") == 0);
    CHECK(WarningsText({}, 0).empty() && SkippedLine({}, 0).empty());

    // Bad addresses, long texts and texts right at the end of what can be read.
    g_used = 0;
    current = &second;
    const uint64_t name = Text("name '%s'");
    for (const uint64_t bad : { uint64_t{ 1 }, uint64_t{ 0xDEADBEEF00 }, ~uint64_t{ 0 }, Base() + sizeof g_memory }) {
        Raise(second, name, bad);
        CHECK(one().text == "name '?'");
        Raise(second, bad, 1, 2, 3);
        CHECK(one().text == "(unreadable)");
    }
    char* const end = g_memory + sizeof g_memory;
    std::memcpy(end - 4, "end", 4);
    Raise(second, name, reinterpret_cast<uint64_t>(end - 4));
    CHECK(one().text == "name 'end'");
    std::memset(end - 4, 'x', 4);                           // no end at all
    Raise(second, name, reinterpret_cast<uint64_t>(end - 4));
    CHECK(one().text == "name '?'");
    Raise(second, name, Text(std::string(300, 'n')));
    CHECK(one().text == "name '" + std::string(79, 'n') + "'");
    Raise(second, name, Text(std::string(78, 'n') + "\xC3\xA9 and more"));        // cut in the middle of an e with an accent
    CHECK(one().text == "name '" + std::string(78, 'n') + "'");
    Raise(second, Text(std::string(400, 'f') + "%s"), 1);
    CHECK(one().text == std::string(255, 'f'));
    Raise(second, Text("%s %s %s %s %s"), name, name, name, name, name);
    CHECK(one().text == "name '%s' name '%s' name '%s' name '%s' ?");

    // A message that isn't part of the game may be another one the next time, at the same address.
    {
        static WarningList other(1, 1, &Read);
        const uint64_t place = Text("first %u...............");
        Raise(other, place, 1);
        std::memcpy(reinterpret_cast<char*>(place), "second %s", 10);
        Raise(other, place, Text("one"));
        const WarningList::Taken t = other.Take();
        all = Summarize(t.warnings, t.formats, order);
        CHECK(all.size() == 2 && all[0].text.find("first 1") == 0 && all[1].text == "second one");
    }

    // A full list, from many threads at once: each warning is either there or counted as left out.
    const uint64_t number = Text("number %u of thread %u");
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t)
        threads.emplace_back([&, t] {
            for (int i = 0; i < 3000; ++i)
                Raise(second, number, i % 1000, t);           // 8,000 different ones, each three times
        });
    uint64_t seen = 0, dropped = 0;
    std::thread reader([&] {
        for (int i = 0; i < 20; ++i) {
            const WarningList::Taken t = second.Take();
            for (const RawWarning& r : t.warnings)
                seen += r.count;
            dropped += t.dropped;
        }
    });
    for (std::thread& t : threads)
        t.join();
    reader.join();
    WarningList::Taken rest = second.Take();
    for (const RawWarning& r : rest.warnings)
        seen += r.count;
    CHECK(seen + dropped + rest.dropped == 24000);

    for (int i = 0; i < WarningList::kMost + 10; ++i)
        Raise(second, number, i, 9);
    Raise(second, number, 5, 9);
    rest = second.Take();
    CHECK(rest.warnings.size() == WarningList::kMost && rest.dropped == 10 && rest.warnings[5].count == 2);
    all = Summarize(rest.warnings, rest.formats, order);
    CHECK(all.size() == WarningList::kMost);
    CHECK(WarningsText(all, rest.dropped).find("  and 4,056 more kinds\n") != std::string::npos);
    CHECK(second.Take().warnings.empty());

    // More kinds of messages than there is room for.
    g_used = 0;
    static WarningList many(Base(), sizeof g_memory, &Read);
    for (int i = 0; i < 200; ++i)
        Raise(many, Text("kind " + std::to_string(i)));
    rest = many.Take();
    CHECK(rest.warnings.size() == WarningList::kMostFormats && rest.dropped == 200 - WarningList::kMostFormats);
    return Finish();
}
