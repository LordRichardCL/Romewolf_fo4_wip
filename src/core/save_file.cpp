#include "save_file.h"
#include "report.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#else
#include <fstream>
#endif

// The layout follows the order in which 1.10.163 writes a save (BGSSaveLoadGame::SaveGame, 0x140CDE4F0):
//   "FO4_SAVEGAME", header, screenshot, form version, game version, plugin lists, a 100-byte table of offsets
//   and counts, global data 1, global data 2, records, global data 3, form IDs, worldspace IDs, history.
// Each part starts exactly where the one before it ends, and the history ends the file. That is what makes a
// cut-off save certain to be found.
namespace savehealth {
namespace {

constexpr uint8_t kOldestFormVersion = 60, kNewestFormVersion = 68, kFirstWithLightPlugins = 68;
constexpr uint32_t kRecordTypes = 50;       // the game numbers the types it can save from 0 to 49
constexpr uint32_t kScriptData = 1001;

struct Broken : std::runtime_error { using std::runtime_error::runtime_error; };

class Reader {
public:
    Reader(const std::vector<uint8_t>& file) : file_(file) {}
    uint64_t At() const { return at_; }
    uint64_t Left() const { return file_.size() - at_; }
    void Need(uint64_t bytes, const char* part) const
    {
        if (bytes > Left())
            throw Broken(std::string("The file ends in the middle of ") + part + ".");
    }
    void Go(uint64_t to, const char* part)
    {
        if (to > file_.size())
            throw Broken(std::string("The file ends before ") + part + ".");
        at_ = to;
    }
    void Skip(uint64_t bytes, const char* part) { Need(bytes, part); at_ += bytes; }
    template <class T> T Get(const char* part)
    {
        Need(sizeof(T), part);
        T value;
        std::memcpy(&value, file_.data() + at_, sizeof(T));     // little-endian, like every PC this runs on
        at_ += sizeof(T);
        return value;
    }
    std::string Text(const char* part)
    {
        const uint16_t length = Get<uint16_t>(part);
        Need(length, part);
        std::string s(reinterpret_cast<const char*>(file_.data() + at_), length);
        // The game writes text up to its first zero, so one inside means that part of the file was blanked.
        if (s.find('\0') != std::string::npos)
            throw Broken(std::string("Text in ") + part + " is partly blank.");
        at_ += length;
        return s;
    }

private:
    const std::vector<uint8_t>& file_;
    uint64_t at_ = 0;
};

struct Table {
    uint32_t formIDs, history, globals1, globals2, records, globals3;       // offsets
    uint32_t globals1Count, globals2Count, globals3Count, recordCount;
};

class Checker {
public:
    explicit Checker(const std::vector<uint8_t>& file) : file_(file), r_(file) { out_.fileSize = file.size(); }

    SaveReport Run()
    {
        try {
            Start();
            const Table table = ReadTable();
            Globals(table.globals1, table.globals2, table.globals1Count, 0, 12, "the first block of world data");
            Globals(table.globals2, table.records, table.globals2Count, 100, 118, "the second block of world data");
            const uint64_t afterRecords = table.globals3;
            FormIDs(table);
            Records(table, afterRecords);
            Globals(table.globals3, table.formIDs, table.globals3Count, 1000, 1008, "the script data");
            History(table);
        } catch (const Broken& e) {
            Damaged(e.what());
        }
        if (out_.verdict == Verdict::Damaged && !LayoutKnown()) {
            out_.verdict = Verdict::Unsure;
            out_.problems.insert(out_.problems.begin(), "This save comes from game version " + (out_.gameVersion.empty() ? "unknown" : out_.gameVersion) +
                                 ", which may store saves differently, so the result isn't certain.");
        }
        return std::move(out_);
    }

private:
    void Damaged(const std::string& why)
    {
        out_.verdict = Verdict::Damaged;
        out_.problems.push_back(why);
    }
    void Unsure(const std::string& why)
    {
        if (out_.verdict == Verdict::Good)
            out_.verdict = Verdict::Unsure;
        out_.problems.push_back(why);
    }

    // Up to the version this reader was written for. Later ones are read the same way, but never called damaged.
    bool LayoutKnown() const
    {
        if (!headRead_)
            return true;        // it broke before the version, where the layout has always been the same
        int major = 0, minor = 0, build = 0;
        if (std::sscanf(out_.gameVersion.c_str(), "%d.%d.%d", &major, &minor, &build) != 3)
            return false;
        return out_.formVersion >= kOldestFormVersion && out_.formVersion <= kNewestFormVersion &&
               (major < 1 || (major == 1 && (minor < 10 || (minor == 10 && build <= 163))));
    }

    void Start()
    {
        if (file_.empty())
            throw Broken("The file is empty.");
        if (std::all_of(file_.begin(), file_.end(), [](uint8_t b) { return b == 0; }))
            throw Broken("The file is blank: it has a size, but only zeros in it.");
        if (file_.size() < 12 || std::memcmp(file_.data(), "FO4_SAVEGAME", 12) != 0)
            throw Broken("The file doesn't start like a Fallout 4 save.");
        r_.Skip(12, "the header");

        const uint32_t headerSize = r_.Get<uint32_t>("the header");
        const uint64_t headerStart = r_.At();
        r_.Need(headerSize, "the header");
        out_.saveVersion = r_.Get<uint32_t>("the header");
        out_.saveNumber = r_.Get<uint32_t>("the header");
        out_.character = r_.Text("the header");
        out_.level = r_.Get<uint32_t>("the header");
        out_.location = r_.Text("the header");
        out_.playTime = r_.Text("the header");
        r_.Text("the header");                              // race
        r_.Skip(2 + 4 + 4, "the header");                   // sex, experience, experience for the next level
        const uint64_t time = r_.Get<uint64_t>("the header");
        constexpr uint64_t k1970 = 116444736000000000ull;   // 100 ns steps from 1601 to 1970
        if (time > k1970)
            out_.savedAt = static_cast<int64_t>((time - k1970) / 10000000u);
        const uint32_t width = r_.Get<uint32_t>("the header"), height = r_.Get<uint32_t>("the header");
        if (r_.At() - headerStart != headerSize)
            throw Broken("The header's size doesn't match what is in it.");
        // Two 32-bit numbers can't overflow here, but four bytes per pixel can.
        if (static_cast<uint64_t>(width) * height > r_.Left())
            throw Broken("The file ends in the middle of the screenshot.");
        r_.Skip(static_cast<uint64_t>(width) * height * 4, "the screenshot");

        out_.formVersion = r_.Get<uint8_t>("the version");
        out_.gameVersion = r_.Text("the version");
        headRead_ = true;

        const uint32_t listSize = r_.Get<uint32_t>("the plugin list");
        const uint64_t listStart = r_.At();
        r_.Need(listSize, "the plugin list");
        fullPlugins_ = r_.Get<uint8_t>("the plugin list");
        for (uint32_t i = 0; i < fullPlugins_; ++i)
            out_.plugins.push_back({ r_.Text("the plugin list"), false });
        if (out_.formVersion >= kFirstWithLightPlugins) {
            const uint16_t light = r_.Get<uint16_t>("the plugin list");
            for (uint32_t i = 0; i < light; ++i)
                out_.plugins.push_back({ r_.Text("the plugin list"), true });
        }
        if (r_.At() - listStart != listSize)
            throw Broken("The plugin list's size doesn't match what is in it.");
        if (out_.plugins.empty())
            Unsure("The save lists no plugins, not even Fallout4.esm.");
    }

    Table ReadTable()
    {
        Table t{};
        for (uint32_t* value : { &t.formIDs, &t.history, &t.globals1, &t.globals2, &t.records, &t.globals3,
                                 &t.globals1Count, &t.globals2Count, &t.globals3Count, &t.recordCount })
            *value = r_.Get<uint32_t>("the table of contents");
        r_.Skip(15 * 4, "the table of contents");           // unused by the game

        // The game writes this table as zeros, then everything else, then comes back to fill it in.
        if (!t.formIDs && !t.history && !t.globals1 && !t.globals2 && !t.records && !t.globals3)
            throw Broken("The game never finished writing this save: its table of contents is still blank.");
        const uint64_t order[] = { r_.At(), t.globals1, t.globals2, t.records, t.globals3, t.formIDs, t.history };
        if (order[1] != order[0] || !std::is_sorted(std::begin(order), std::end(order)))
            throw Broken("The table of contents is wrong: the parts it lists aren't in order.");
        if (t.history >= file_.size())
            Damaged("The save is cut short: the file has " + Number(file_.size()) + " bytes, but its last part starts at " + Number(t.history) + ".");
        return t;
    }

    // Ends a part that should stop exactly at `end`.
    void EndOfPart(uint64_t end, const std::string& part)
    {
        if (r_.At() > end)
            throw Broken("The save doesn't fit together: " + part + " runs " + Number(r_.At() - end) + " bytes into the next part.");
        if (r_.At() < end)
            Unsure("There are " + Number(end - r_.At()) + " unexplained bytes after " + part + ".");
    }

    void Globals(uint64_t start, uint64_t end, uint32_t count, uint32_t firstType, uint32_t endType, const char* part)
    {
        r_.Go(start, part);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t type = r_.Get<uint32_t>(part), size = r_.Get<uint32_t>(part);
            r_.Skip(size, part);
            if (r_.At() > end)
                break;
            if (type < firstType || type >= endType)
                Unsure("Unknown kind of data (" + std::to_string(type) + ") in " + part + ".");
            if (type == kScriptData)
                out_.scriptBytes += size;
        }
        EndOfPart(end, part);
    }

    // Full IDs that records refer to by position, counted from 1. If the file was cut before this part, the
    // records can still be checked, only not matched to plugins.
    void FormIDs(const Table& t)
    {
        const char* part = "the list of form IDs";
        if (t.history >= file_.size())
            return;
        r_.Go(t.formIDs, part);
        const uint32_t count = r_.Get<uint32_t>(part);
        r_.Need(static_cast<uint64_t>(count) * 4, part);
        formIDs_.resize(count);
        if (count)
            std::memcpy(formIDs_.data(), file_.data() + r_.At(), static_cast<size_t>(count) * 4);
        r_.Skip(static_cast<uint64_t>(count) * 4, part);
        const uint32_t worldspaces = r_.Get<uint32_t>("the list of worldspaces");
        r_.Skip(static_cast<uint64_t>(worldspaces) * 4, "the list of worldspaces");
        EndOfPart(t.history, "the list of worldspaces");
        out_.ownersKnown = true;
    }

    PluginTotals& Owner(uint32_t packed)
    {
        uint32_t id = packed & 0x3FFFFF;
        if (packed & 0x800000)
            return out_.created;
        if (!(packed & 0x400000)) {                         // a position in the list, not an ID
            if (id == 0 || id > formIDs_.size())
                return out_.unknown;
            id = formIDs_[id - 1];
            if (id == 0)
                return out_.unknown;
        }
        const uint32_t top = id >> 24;
        if (top == 0xFF)
            return out_.created;
        const size_t index = top == 0xFE ? fullPlugins_ + (id >> 12 & 0xFFF) : top;
        if (index >= out_.plugins.size() || (top != 0xFE && top >= fullPlugins_))
            return out_.unknown;
        return out_.plugins[index];
    }

    void Records(const Table& t, uint64_t end)
    {
        const char* part = "the saved records";
        r_.Go(t.records, part);
        for (uint32_t i = 0; i < t.recordCount; ++i) {
            const uint64_t start = r_.At();
            const std::string which = "Record " + Number(i + 1) + " of " + Number(t.recordCount);
            uint8_t head[9];
            for (uint8_t& b : head)
                b = r_.Get<uint8_t>(part);
            const uint32_t packed = head[0] << 16 | head[1] << 8 | head[2];
            const uint32_t type = head[7] & 0x3F, width = head[7] >> 6;
            uint32_t stored = 0;
            if (width == 0) {
                stored = r_.Get<uint8_t>(part);
                r_.Skip(1, part);                           // the size before compression, or 0
            } else if (width == 1) {
                stored = r_.Get<uint16_t>(part);
                r_.Skip(2, part);
            } else if (width == 2) {
                stored = r_.Get<uint32_t>(part);
                r_.Skip(4, part);
            } else {
                throw Broken(which + " is unreadable.");
            }
            if (std::all_of(head, head + 9, [](uint8_t b) { return b == 0; }))
                throw Broken(which + " is blank.");
            if (type >= kRecordTypes || (packed & 0xC00000) == 0xC00000)
                throw Broken(which + " is of a kind the game doesn't have.");
            if (out_.ownersKnown && !(packed & 0xC00000) && packed > formIDs_.size())
                throw Broken(which + " belongs to an object that isn't in the save's list.");
            r_.Skip(stored, part);
            if (r_.At() > end)
                break;
            const uint64_t size = r_.At() - start;
            PluginTotals& owner = Owner(packed);
            ++owner.records;
            owner.bytes += size;
            ++out_.records;
            out_.recordBytes += size;
        }
        EndOfPart(end, part);
        if (out_.ownersKnown && out_.unknown.records)
            Unsure(Number(out_.unknown.records) + " records don't belong to any plugin in the save's list.");
    }

    void History(const Table& t)
    {
        const char* part = "the save history";
        r_.Go(t.history, part);
        const uint32_t size = r_.Get<uint32_t>(part);
        const uint64_t end = r_.At() + size;
        r_.Need(size, part);
        const uint32_t count = r_.Get<uint32_t>(part);
        for (uint32_t i = 0; i < count; ++i)
            out_.notes.push_back(r_.Text(part));
        EndOfPart(end, part);
        r_.Go(end, part);
        if (r_.Left())
            Unsure("There are " + Number(r_.Left()) + " unexplained bytes at the end of the file.");
    }

    const std::vector<uint8_t>& file_;
    Reader r_;
    SaveReport out_;
    bool headRead_ = false;
    size_t fullPlugins_ = 0;
    std::vector<uint32_t> formIDs_;
};

std::string Lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    return s;
}

}  // namespace

SaveReport CheckSave(const std::vector<uint8_t>& file)
{
    return Checker(file).Run();
}

bool ReadWholeFile(const std::filesystem::path& path, std::vector<uint8_t>& out, std::string& error, const std::function<bool()>& stop)
{
    out.clear();
    error.clear();
    if (stop && stop())
        return false;
#ifdef _WIN32
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = "Windows can't open it (error " + std::to_string(GetLastError()) + ").";
        return false;
    }
    const struct Closer { HANDLE file; ~Closer() { CloseHandle(file); } } closer{ file };      // also if memory runs out
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart < 0x100000000ll;      // offsets in a save are 32-bit
    if (!ok) {
        error = "It is too large to be a save.";
    } else {
        const size_t whole = static_cast<size_t>(size.QuadPart);
        out.reserve(whole);             // grown step by step: clearing it all at once would keep the file open for longer
        for (bool more = whole > 0; ok && more;) {
            const size_t at = out.size();
            DWORD got = 0;
            const DWORD want = static_cast<DWORD>(std::min<size_t>(whole - at, 1u << 20));
            if (stop && stop()) {
                ok = false;
                break;
            }
            out.resize(at + want);
            if (!ReadFile(file, out.data() + at, want, &got, nullptr)) {
                error = "Windows can't read it (error " + std::to_string(GetLastError()) + ").";
                ok = false;
            }
            out.resize(at + got);
            more = got > 0 && out.size() < whole;       // got == 0: shorter than when it was opened
        }
    }
    return ok;
#else
    std::error_code problem;
    const uint64_t size = std::filesystem::file_size(path, problem);
    std::ifstream in(path, std::ios::binary);
    if (problem || !in) {
        error = "It can't be opened.";
        return false;
    }
    if (size >= 0x100000000ull) {
        error = "It is too large to be a save.";
        return false;
    }
    out.resize(size);
    in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
    out.resize(static_cast<size_t>(in.gcount()));
    return true;
#endif
}

std::vector<MissingPlugin> FindMissing(const SaveReport& save, const std::vector<std::string>& loadedPlugins)
{
    std::map<std::string, bool> loaded;
    for (const std::string& name : loadedPlugins)
        loaded[Lower(name)] = true;
    std::vector<MissingPlugin> missing;
    for (const PluginTotals& p : save.plugins)
        if (!loaded.count(Lower(p.name)))
            missing.push_back({ p.name, p.records });
    std::stable_sort(missing.begin(), missing.end(), [](const auto& a, const auto& b) { return a.records > b.records; });
    return missing;
}

std::vector<Change> CompareSaves(const SaveReport& before, const SaveReport& after)
{
    std::map<std::string, Change> byName;       // by name: a plugin's place in the load order can change
    const auto add = [&](const PluginTotals& p, const std::string& name, int sign) {
        Change& c = byName[Lower(name)];
        c.name = name;
        c.records += sign * static_cast<int64_t>(p.records);
        c.bytes += sign * static_cast<int64_t>(p.bytes);
    };
    for (const auto& [save, sign] : { std::pair{ &before, -1 }, std::pair{ &after, 1 } }) {
        for (const PluginTotals& p : save->plugins)
            add(p, p.name, sign);
        add(save->created, "Created during play", sign);
        add({ {}, false, 0, save->scriptBytes }, "Script data", sign);
    }
    std::vector<Change> changes;
    for (auto& [key, c] : byName)
        if (c.records || c.bytes)
            changes.push_back(c);
    std::stable_sort(changes.begin(), changes.end(), [](const Change& a, const Change& b) { return std::abs(a.bytes) > std::abs(b.bytes); });
    return changes;
}

}  // namespace savehealth
