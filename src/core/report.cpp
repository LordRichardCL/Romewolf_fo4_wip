#include "report.h"

#include <algorithm>
#include <cstdio>
#include <ctime>

namespace savehealth {

const char* VerdictWord(Verdict v)
{
    switch (v) {
    case Verdict::Good: return "good";
    case Verdict::Unsure: return "not sure";
    case Verdict::Damaged: return "damaged";
    }
    return "";
}

std::string Number(uint64_t n)
{
    std::string s = std::to_string(n);
    for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3)
        s.insert(static_cast<size_t>(i), ",");
    return s;
}

std::string Size(uint64_t bytes)
{
    char text[32];
    if (bytes < 1024)
        std::snprintf(text, sizeof text, "%d bytes", static_cast<int>(bytes));
    else if (bytes < 1024 * 1024)
        std::snprintf(text, sizeof text, "%.1f KB", static_cast<double>(bytes) / 1024);
    else if (bytes < 1024ull * 1024 * 1024)
        std::snprintf(text, sizeof text, "%.1f MB", static_cast<double>(bytes) / (1024 * 1024));
    else
        std::snprintf(text, sizeof text, "%.1f GB", static_cast<double>(bytes) / (1024 * 1024 * 1024));
    return text;
}

static size_t Utf8Length(const std::string& s, size_t i)    // of the character at i; 0 if it isn't valid UTF-8
{
    const auto c = static_cast<unsigned char>(s[i]);
    const size_t n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
    if (!n || i + n > s.size())
        return 0;
    for (size_t k = 1; k < n; ++k)
        if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80)
            return 0;
    const auto next = n > 1 ? static_cast<unsigned char>(s[i + 1]) : 0;
    if ((c == 0xE0 && next < 0xA0) || (c == 0xED && next >= 0xA0) || (c == 0xF0 && next < 0x90) || (c == 0xF4 && next >= 0x90))
        return 0;
    return n;
}

std::string ToUtf8(const std::string& s)
{
    bool valid = true;
    for (size_t i = 0, n; valid && i < s.size(); i += n)
        valid = (n = Utf8Length(s, i)) != 0;
    if (valid)
        return s;
    std::string out;                                        // otherwise read it as Western European text
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x80) {
            out += ch;
        } else {
            out += static_cast<char>(0xC0 | c >> 6);
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

std::string HideUserName(std::string s)
{
    std::string lower = s;
    for (char& c : lower)
        c = c == '/' ? '\\' : c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    const std::string mark = ":\\users\\";
    for (size_t at = 0; (at = lower.find(mark, at)) != std::string::npos;) {
        const size_t start = at + mark.size(), end = std::min(lower.find('\\', start), lower.size());
        s.replace(start, end - start, "...");
        lower.replace(start, end - start, "...");
        at = start;
    }
    // Anything between the first bracket and the date is hidden: a user name can have brackets and dashes itself.
    if (const size_t version = s.rfind(", EXE Version:"); version != std::string::npos) {
        const size_t open = s.find('('), date = s.rfind(" - ", version);
        if (date != std::string::npos) {
            const size_t start = open < date ? open + 1 : 0;
            s.replace(start, date - start, "...");
        }
    }
    return s;
}

static std::string When(int64_t time)
{
    if (!time)
        return "unknown date";
    const std::time_t t = static_cast<std::time_t>(time);
    char text[32] = "unknown date";
    if (const std::tm* local = std::localtime(&t))
        std::strftime(text, sizeof text, "%Y-%m-%d %H:%M", local);
    return text;
}

std::string OneLine(const SaveReport& r)
{
    std::string s = VerdictWord(r.verdict);
    s.resize(10, ' ');
    s += Size(r.fileSize);
    if (!r.gameVersion.empty())
        s += ", " + ToUtf8(r.character) + ", level " + std::to_string(r.level) + ", " + ToUtf8(r.location) + ", " + When(r.savedAt);
    return s;
}

static std::string Column(std::string s, size_t width, bool right)
{
    size_t shown = 0;                                       // characters, not bytes
    for (const char c : s)
        shown += (static_cast<unsigned char>(c) & 0xC0) != 0x80;
    const std::string pad(shown < width ? width - shown : 0, ' ');
    return right ? pad + s : s + pad;
}

std::string FullText(const SaveReport& r, size_t maxPlugins)
{
    std::string s;
    for (const std::string& p : r.problems)
        s += "  ! " + ToUtf8(p) + "\n";
    if (r.plugins.empty())
        return s;
    size_t light = 0;
    for (const PluginTotals& p : r.plugins)
        light += p.light;
    s += "  Save " + std::to_string(r.saveNumber) + ", played " + ToUtf8(r.playTime) + ", game " + ToUtf8(r.gameVersion) + ", " +
         std::to_string(r.plugins.size() - light) + " full and " + std::to_string(light) + " light plugins\n";
    s += "  " + Number(r.records) + (r.records == 1 ? " record (" : " records (") + Size(r.recordBytes) + "), script data " + Size(r.scriptBytes) + "\n";

    std::vector<PluginTotals> rows;
    for (const PluginTotals& p : r.plugins)
        if (p.records)
            rows.push_back(p);
    std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.bytes > b.bytes; });
    const size_t quiet = r.plugins.size() - rows.size(), more = rows.size() > maxPlugins ? rows.size() - maxPlugins : 0;
    rows.resize(rows.size() - more);
    if (r.created.records) {
        rows.push_back(r.created);
        rows.back().name = "(created during play)";
    }
    if (r.unknown.records) {
        rows.push_back(r.unknown);
        rows.back().name = r.ownersKnown ? "(no plugin found)" : "(unknown: the list of IDs is cut off)";
    }
    if (!rows.empty())
        s += "\n  " + Column("Records belong to", 44, false) + Column("records", 10, true) + Column("size", 12, true) + "\n";
    for (const PluginTotals& p : rows)
        s += "  " + Column(ToUtf8(p.name), 44, false) + Column(Number(p.records), 10, true) + Column(Size(p.bytes), 12, true) + "\n";
    if (more)
        s += "  and " + std::to_string(more) + (more == 1 ? " more plugin that stores less\n" : " more plugins that store less\n");
    if (quiet && r.ownersKnown)
        s += "  " + std::to_string(quiet) + (quiet == 1 ? " plugin has" : " plugins have") + " no records of their own in this save\n";

    if (!r.notes.empty()) {
        s += "\n  The game's own save history, " + Number(r.notes.size()) + (r.notes.size() == 1 ? " note:\n" : " notes:\n");
        constexpr size_t kMost = 200;
        const size_t first = r.notes.size() > kMost ? r.notes.size() - kMost : 0;
        if (first)
            s += "    (only the last " + std::to_string(kMost) + " are shown)\n";
        for (size_t i = first; i < r.notes.size(); ++i) {
            std::string note = HideUserName(ToUtf8(r.notes[i]));
            while (!note.empty() && (note.back() == '\n' || note.back() == '\r'))
                note.pop_back();
            s += "    " + note + "\n";
        }
    }
    return s;
}

std::string ChangesText(const std::vector<Change>& changes, size_t most)
{
    const auto sign = [](int64_t n) { return n < 0 ? "-" : "+"; };
    const auto plain = [](int64_t n) { return static_cast<uint64_t>(n < 0 ? -n : n); };
    std::string s;
    for (size_t i = 0; i < changes.size() && i < most; ++i) {
        const Change& c = changes[i];
        s += "  " + Column(ToUtf8(c.name), 44, false);
        s += Column(c.records ? sign(c.records) + Number(plain(c.records)) + (plain(c.records) == 1 ? " record" : " records") : "", 18, true);
        s += Column(sign(c.bytes) + Size(plain(c.bytes)), 12, true) + "\n";
    }
    if (changes.size() > most)
        s += "  and " + std::to_string(changes.size() - most) + " smaller changes\n";
    return s;
}

static std::string Quote(const std::string& raw)
{
    std::string s = "\"";
    for (const char c : ToUtf8(raw)) {
        if (c == '"' || c == '\\') {
            s += '\\';
            s += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char code[8];
            std::snprintf(code, sizeof code, "\\u%04x", c);
            s += code;
        } else {
            s += c;
        }
    }
    return s + "\"";
}

template <class T, class F>
static std::string List(const std::vector<T>& items, F&& one)
{
    std::string s = "[";
    for (const T& item : items)
        s += (s.size() > 1 ? ", " : "") + one(item);
    return s + "]";
}

std::string ToJson(const std::string& file, const SaveReport& r, const std::vector<MissingPlugin>* missing)
{
    const auto totals = [](const PluginTotals& p) { return "\"records\": " + std::to_string(p.records) + ", \"bytes\": " + std::to_string(p.bytes) + "}"; };
    std::string s = "{\"file\": " + Quote(HideUserName(ToUtf8(file))) + ", \"result\": \"" + (r.verdict == Verdict::Unsure ? "unsure" : VerdictWord(r.verdict)) + "\"";
    s += ", \"problems\": " + List(r.problems, Quote);
    s += ", \"fileSize\": " + std::to_string(r.fileSize) + ", \"savedAt\": " + std::to_string(r.savedAt) + ", \"saveNumber\": " + std::to_string(r.saveNumber);
    s += ", \"character\": " + Quote(r.character) + ", \"level\": " + std::to_string(r.level) + ", \"location\": " + Quote(r.location);
    s += ", \"gameVersion\": " + Quote(r.gameVersion) + ", \"formVersion\": " + std::to_string(r.formVersion);
    s += ", \"records\": " + std::to_string(r.records) + ", \"recordBytes\": " + std::to_string(r.recordBytes) + ", \"scriptBytes\": " + std::to_string(r.scriptBytes);
    std::vector<PluginTotals> owners;           // leave out the many that store nothing
    for (const PluginTotals& p : r.plugins)
        if (p.records)
            owners.push_back(p);
    constexpr size_t kMost = 200;               // notes stay in a save for good, so an old one can have very many
    const std::vector<std::string> notes(r.notes.end() - static_cast<std::ptrdiff_t>(std::min(kMost, r.notes.size())), r.notes.end());
    s += ", \"pluginCount\": " + std::to_string(r.plugins.size()) + ", \"plugins\": " + List(owners, [&](const PluginTotals& p) { return "{\"name\": " + Quote(p.name) + ", \"light\": " + (p.light ? "true" : "false") + ", " + totals(p); });
    s += ", \"createdDuringPlay\": {" + totals(r.created) + ", \"noPluginFound\": {" + totals(r.unknown);
    s += ", \"missingPlugins\": " + (missing ? List(*missing, [](const MissingPlugin& m) { return "{\"name\": " + Quote(m.name) + ", \"records\": " + std::to_string(m.records) + "}"; }) : "null");
    s += ", \"historyCount\": " + std::to_string(r.notes.size()) + ", \"history\": " + List(notes, [](const std::string& n) { return Quote(HideUserName(ToUtf8(n))); }) + "}";
    return s;
}

}  // namespace savehealth
