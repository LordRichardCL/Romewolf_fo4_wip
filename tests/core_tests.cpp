#include "../src/core/report.h"
#include "check.h"
#include "save_builder.h"

#include <algorithm>
#include <random>

using namespace savehealth;

static const PluginTotals* Find(const SaveReport& r, const std::string& name)
{
    for (const PluginTotals& p : r.plugins)
        if (p.name == name)
            return &p;
    return nullptr;
}

static bool Mentions(const SaveReport& r, const std::string& text)
{
    return std::any_of(r.problems.begin(), r.problems.end(), [&](const std::string& p) { return p.find(text) != std::string::npos; });
}

static void GoodSaves()
{
    FakeSave s;
    s.notes = { "***Saving game: C:\\Users\\Someone\\Documents\\My Games\\Fallout4\\Saves\\Save7 (1.10.163.0)", "a warning", "" };
    const SaveReport r = CheckSave(s.Build());
    CHECK(r.verdict == Verdict::Good);
    CHECK(r.problems.empty());
    CHECK(r.character == "Nora" && r.level == 12 && r.location == "Sanctuary" && r.saveNumber == 7 && r.savedAt == 1700000000);
    CHECK(r.gameVersion == "1.10.163.0" && r.formVersion == 68);
    CHECK(r.plugins.size() == 5 && !r.plugins[2].light && r.plugins[3].light);
    CHECK(r.records == 7);
    CHECK(Find(r, "Fallout4.esm")->records == 2);
    CHECK(Find(r, "MyMod.esp")->records == 2 && Find(r, "MyMod.esp")->bytes == 11 + 5 + 11 + 40);
    CHECK(Find(r, "DLCRobot.esm")->records == 1 && Find(r, "DLCRobot.esm")->bytes == 9 + 8 + 70000);
    CHECK(Find(r, "Small.esl")->records == 1 && Find(r, "ccTest.esl")->records == 0);
    CHECK(r.created.records == 1 && r.unknown.records == 0);
    CHECK(r.scriptBytes == 5000);
    CHECK(r.notes.size() == 3 && r.notes[1] == "a warning");
    uint64_t sum = r.created.bytes;
    for (const PluginTotals& p : r.plugins)
        sum += p.bytes;
    CHECK(sum == r.recordBytes && r.recordBytes == s.at.globals3 - s.at.records);

    FakeSave empty;                         // a new game: no records, no notes, no light plugins
    empty.records.clear();
    empty.light.clear();
    empty.width = empty.height = 0;
    CHECK(CheckSave(empty.Build()).verdict == Verdict::Good);

    FakeSave older;                         // before light plugins there was no list of them
    older.formVersion = 67;
    older.gameVersion = "1.9.4.0";
    older.records = { { 0x00000014, "player" }, { 0x02000800, "mymod" } };
    const SaveReport o = CheckSave(older.Build());
    CHECK(o.verdict == Verdict::Good && o.plugins.size() == 3);

    FakeSave full;                          // 254 full plugins and a light one far down the list
    full.full.assign(254, "Fallout4.esm");
    full.full[253] = "Last.esp";
    full.light.assign(4096, "x.esl");
    full.light[4095] = "LastLight.esl";
    full.records = { { 0xFD000001, "a" }, { 0xFEFFF801, "b" } };
    const SaveReport f = CheckSave(full.Build());
    CHECK(f.verdict == Verdict::Good && Find(f, "Last.esp")->records == 1 && Find(f, "LastLight.esl")->records == 1);
}

// The test from the design: a save that stops anywhere must fail. Every length is tried, not a sample.
static void CutSaves()
{
    FakeSave s;
    s.records.back().data.resize(2000);     // keeps it small enough to try them all
    s.scriptBytes = 600;
    s.notes = { "***Saving game", "---Finished saving game" };
    const std::vector<uint8_t> whole = s.Build();
    size_t wrong = 0;
    for (size_t length = 0; length < whole.size(); ++length)
        wrong += CheckSave({ whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(length) }).verdict != Verdict::Damaged;
    CHECK(wrong == 0);
    std::printf("cut at each of %zu lengths\n", whole.size());

    const SaveReport inRecords = CheckSave({ whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(s.at.records + 30) });
    CHECK(!inRecords.ownersKnown);
    CHECK(Mentions(inRecords, "cut short") && Mentions(inRecords, "ends in the middle of the saved records"));

    // A disk that fills up can also leave the full size with zeros at the end.
    wrong = 0;
    for (size_t from = 0; from < whole.size(); from += 7) {
        std::vector<uint8_t> blank = whole;
        std::fill(blank.begin() + static_cast<std::ptrdiff_t>(from), blank.end(), uint8_t{ 0 });
        wrong += CheckSave(blank).verdict == Verdict::Good;
    }
    CHECK(wrong == 0);
}

static void DamagedSaves()
{
    FakeSave s;
    const std::vector<uint8_t> whole = s.Build();
    const auto changed = [&](size_t at, std::vector<uint8_t> bytes) {
        std::vector<uint8_t> copy = whole;
        std::copy(bytes.begin(), bytes.end(), copy.begin() + static_cast<std::ptrdiff_t>(at));
        return CheckSave(copy);
    };
    CHECK(CheckSave({}).verdict == Verdict::Damaged);
    CHECK(Mentions(CheckSave(std::vector<uint8_t>(5000)), "blank"));
    CHECK(Mentions(CheckSave(std::vector<uint8_t>(5000, 'x')), "doesn't start like"));
    CHECK(Mentions(changed(s.at.table, std::vector<uint8_t>(100)), "never finished writing"));

    // Every single value in the table of contents matters.
    size_t passed = 0;
    for (size_t value = 0; value < 10; ++value)
        for (const std::vector<uint8_t>& bytes : { std::vector<uint8_t>(4), std::vector<uint8_t>(4, 0xFF), std::vector<uint8_t>{ 1, 0, 0, 0 } })
            passed += changed(s.at.table + value * 4, bytes).verdict == Verdict::Good;
    CHECK(passed == 0);

    CHECK(Mentions(changed(s.at.records, std::vector<uint8_t>(200)), "Record 1 of 7 is blank"));
    CHECK(changed(s.at.records + 7, { 0xC0 }).verdict == Verdict::Damaged);         // an impossible length field
    CHECK(changed(s.at.records + 7, { 0x3F }).verdict == Verdict::Damaged);         // a type the game doesn't have
    CHECK(changed(s.at.records, { 0x3F, 0xFF, 0xFF }).verdict == Verdict::Damaged); // an object that isn't in the list
    CHECK(changed(s.at.history, { 0xFF, 0xFF, 0xFF, 0xFF }).verdict == Verdict::Damaged);

    std::vector<uint8_t> longer = whole;
    longer.push_back(0);
    CHECK(CheckSave(longer).verdict == Verdict::Unsure);        // something extra isn't damage

    FakeSave stray;
    stray.records.push_back({ 0x55000001, "nobody" });
    const SaveReport r = CheckSave(stray.Build());
    CHECK(r.verdict == Verdict::Unsure && r.unknown.records == 1);

    // Saves of later game versions: read, but never called damaged.
    FakeSave later;
    later.gameVersion = "1.10.984.0";
    std::vector<uint8_t> next = later.Build();
    CHECK(CheckSave(next).verdict == Verdict::Good);
    next.resize(next.size() - 10);
    const SaveReport n = CheckSave(next);
    CHECK(n.verdict == Verdict::Unsure && n.problems[0].find("1.10.984.0") != std::string::npos);
}

// Random damage: any answer is allowed, a crash or a read outside the file isn't (run with the sanitizers on).
static void ScrambledSaves()
{
    FakeSave s;
    s.records.back().data.resize(500);
    s.scriptBytes = 200;
    const std::vector<uint8_t> whole = s.Build();
    std::mt19937 random(163);
    size_t results[3] = {};
    for (int round = 0; round < 40000; ++round) {
        std::vector<uint8_t> copy = whole;
        for (uint32_t n = 1 + random() % 4; n; --n) {
            const uint8_t kinds[] = { 0, 0xFF, 0x7F, static_cast<uint8_t>(random()) };
            copy[random() % copy.size()] = kinds[random() % 4];
        }
        if (random() % 8 == 0)
            copy.resize(random() % copy.size());
        const SaveReport r = CheckSave(copy);
        ++results[static_cast<int>(r.verdict)];
        if (round % 50 == 0) {
            FullText(r, 5);
            ToJson("x", r, nullptr);
        }
    }
    std::printf("scrambled: %zu good (the damage hit text or data), %zu not sure, %zu damaged\n", results[0], results[1], results[2]);
    CHECK(results[0] + results[1] + results[2] == 40000);
}

static void Comparing()
{
    FakeSave before, after;
    after.full = { "Fallout4.esm", "MyMod.esp" };               // DLCRobot removed, so MyMod moved up
    after.records = { { 0x00000014, "player" }, { 0x01000800, std::string(5000, 'm') }, { 0xFF000A01, "created" } };
    after.scriptBytes = 5100;
    const SaveReport a = CheckSave(before.Build()), b = CheckSave(after.Build());
    const std::vector<Change> changes = CompareSaves(a, b);
    CHECK(!changes.empty() && changes[0].name == "DLCRobot.esm" && changes[0].records == -1 && changes[0].bytes == -70017);
    const auto mod = std::find_if(changes.begin(), changes.end(), [](const Change& c) { return c.name == "MyMod.esp"; });
    CHECK(mod != changes.end() && mod->records == -1 && mod->bytes == 5013 - 67);
    CHECK(std::any_of(changes.begin(), changes.end(), [](const Change& c) { return c.name == "Script data" && c.bytes == 100; }));
    CHECK(CompareSaves(a, a).empty());

    const std::vector<MissingPlugin> missing = FindMissing(a, { "fallout4.ESM", "MyMod.esp", "ccTest.esl" });
    CHECK(missing.size() == 2 && missing[0].name == "DLCRobot.esm" && missing[0].records == 1 && missing[1].name == "Small.esl");
    CHECK(FindMissing(a, { "Fallout4.esm", "DLCRobot.esm", "MyMod.esp", "ccTest.esl", "Small.esl" }).empty());
}

static void Words()
{
    CHECK(Number(0) == "0" && Number(999) == "999" && Number(1000) == "1,000" && Number(1234567) == "1,234,567");
    CHECK(HideUserName("a C:\\Users\\Jane Doe\\Documents\\x and d:/users/joe") == "a C:\\Users\\...\\Documents\\x and d:/users/...");
    CHECK(HideUserName("no path") == "no path");
    for (const std::string name : { "Jane", "Jane Doe", "J-D - (work)", "x", "" })
        CHECK(HideUserName("***Saving game: Save7_1A2B3C4D_4E (" + name + " - 12/31/2026 14:32:05, EXE Version: 1.10.163.0, Save Version 15.1)") ==
              "***Saving game: Save7_1A2B3C4D_4E (... - 12/31/2026 14:32:05, EXE Version: 1.10.163.0, Save Version 15.1)");
    CHECK(HideUserName("Jane - 12/31/2026 14:32:05, EXE Version: 1") == "... - 12/31/2026 14:32:05, EXE Version: 1");
    CHECK(HideUserName(", EXE Version: 1") == ", EXE Version: 1");
    CHECK(ToUtf8("Nora") == "Nora" && ToUtf8("Zo\xEB") == "Zo\xC3\xAB" && ToUtf8("Zo\xC3\xAB") == "Zo\xC3\xAB" && ToUtf8("\xED\xA0\x80") != "\xED\xA0\x80");
    FakeSave s;
    s.character = "A \"quoted\" \\ name\n";
    s.notes = { "***Saving game: C:\\Users\\Someone\\Documents\\Save7", "***Saving game: Save7 (Someone - 1/2/2026 03:04:05, EXE Version: 1.10.163.0, Save Version 15.1)" };
    const SaveReport r = CheckSave(s.Build());
    const std::string json = ToJson("Save7.fos", r, nullptr), text = FullText(r, 2);
    CHECK(json.find("A \\\"quoted\\\" \\\\ name\\u000a") != std::string::npos);
    CHECK(json.find("Someone") == std::string::npos && text.find("Someone") == std::string::npos);
    CHECK(text.find("and 2 more plugins that store less") != std::string::npos && text.find("1 plugin has no records") != std::string::npos);
}

int main(int count, char** words)
{
    if (count > 2 && std::string(words[1]) == "--write") {      // examples to try other programs on
        FakeSave s;
        s.notes = { "***Saving game: C:\\Users\\Someone\\Documents\\Save7", "a \"warning\"" };
        const std::vector<uint8_t> bytes = s.Build();
        FILE* f = std::fopen(words[2], "wb");
        return f && std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size() && std::fclose(f) == 0 ? 0 : 1;
    }
    GoodSaves();
    CutSaves();
    DamagedSaves();
    ScrambledSaves();
    Comparing();
    Words();
    return Finish();
}
