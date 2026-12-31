#include "warnings.h"
#include "report.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <tuple>

namespace savehealth {
namespace {

// Which arguments are form IDs, for the messages whose text isn't known, from the calls in the decompilation. The one
// that says most comes first: for a placed object that can't be made any more, that is the missing object and not the
// placed one. -1 ends the list.
struct Known {
    uint32_t offset;
    int8_t ids[3];
};
constexpr Known kKnown[] = {
    { 0x2C52CB0, { -1 } },          { 0x2C52D00, { -1 } },          { 0x2D2D470, { -1 } },
    { 0x2D36990, { -1 } },          { 0x2D36B10, { -1 } },          { 0x2D36C10, { 1, -1 } },
    { 0x2D36E60, { 0, -1 } },       { 0x2D36ED0, { 1, -1 } },       { 0x2D36F30, { 0, -1 } },
    { 0x2D36F90, { 0, 1, 2 } },     { 0x2D36FF0, { 0, -1 } },       { 0x2D37438, { -1 } },
    { 0x2D37468, { -1 } },          { 0x2D37498, { -1 } },          { 0x2D374C8, { -1 } },
    { 0x2D37840, { 1, 3, -1 } },    { 0x2D37890, { 0, 1, -1 } },    { 0x2D37910, { 1, 3, -1 } },
    { 0x2D37978, { 2, 0, -1 } },    { 0x2D379C0, { 1, 3, 5 } },     { 0x2D37A60, { 0, 1, -1 } },
    { 0x2D37AB0, { 2, 1, 3 } },     { 0x2D38480, { 0, -1 } },       { 0x2D384E0, { 0, -1 } },
    { 0x2D38540, { 1, -1 } },       { 0x2D38770, { -1 } },          { 0x2D38C70, { 1, -1 } },
    { 0x2D38D90, { 1, -1 } },       { 0x2D38DF0, { 1, -1 } },       { 0x2D41B50, { 1, -1 } },
    { 0x2D4A400, { 1, -1 } },       { 0x2D58980, { 1, -1 } },
};
constexpr uint32_t kMissingPlugin = 0x2D36B10;

// What a message means, only where the code around it leaves no doubt.
struct Meaning {
    uint32_t offset;            // 0: go by the text
    const char* text;           // part of the game's message
    const char* words;
    bool loses;
};
constexpr Meaning kMeanings[] = {
    { 0, "was saved with form type", "This is another kind of record now than when it was saved. Its saved data is skipped.", true },
    { 0x2D36C10, "", "This is another kind of record now than when it was saved. Its saved data is skipped.", true },
    { 0x2D36B10, "", "The save uses this plugin, but it isn't loaded. Its saved data is skipped.", true },
    { 0x2D36E60, "", "The place where this object was can't be found. The object is skipped.", true },
    { 0x2D37A60, "", "A placed object can't be made any more, because what it was made from is gone.", true },
    { 0x2D37AB0, "", "A placed object can't be made any more.", true },
    { 0, "during BGSSaveLoadGame::SaveGame()", "The game kept changes for a record that no longer exists. They can't be saved.", true },
    { 0, "it already has a buffer", "The game skipped storing this object's state once.", false },
    { 0, "because it has no 3D", "Only the pose or physics of this object is affected.", false },
    { 0, "pose may be incorrect", "Only the pose of this character is affected.", false },
    { 0, "only happen with art changes", "The object's model changed since the save. Only its pose or physics is affected.", false },
};

bool EndsWith(const char* text, size_t length, const char* end)
{
    const size_t n = std::strlen(end);
    return length >= n && std::memcmp(text + length - n, end, n) == 0;
}

std::string Render(const Format& format, const RawWarning& raw)
{
    std::string out;
    size_t at = 0;
    const auto plain = [&](size_t to) {
        for (; at < to; ++at) {
            out += format.text[at];
            if (format.text[at] == '%' && format.text[at + 1] == '%')
                ++at;
        }
    };
    int text = 0;
    for (int i = 0; i < format.count; ++i) {
        const Spec& s = format.specs[i];
        plain(s.at);
        at = s.at + s.length;
        const uint64_t v = raw.args[i];
        if (s.kind == 's') {
            out += text < kMaxTexts ? raw.texts[text] : "?";
            ++text;
            continue;
        }
        // The same flags and width, with a size that always fits what is passed.
        std::string one(format.text + s.at, s.length);
        while (one.size() > 1 && (std::isalpha(static_cast<unsigned char>(one.back())) || (one.size() > 3 && (one.ends_with("64") || one.ends_with("32")) && one[one.size() - 3] == 'I')))
            one.erase(one.size() - (std::isalpha(static_cast<unsigned char>(one.back())) ? 1 : 2));
        char number[64] = "";
        if (s.kind == 'd') {
            std::snprintf(number, sizeof number, (one + "lld").c_str(), s.wide ? static_cast<long long>(v) : static_cast<long long>(static_cast<int32_t>(v)));
        } else if (s.kind == 'f') {
            double d;
            std::memcpy(&d, &v, sizeof d);
            std::snprintf(number, sizeof number, "%g", d);
        } else if (s.kind == 'c') {
            number[0] = static_cast<char>(v);
        } else if (s.kind == 'p') {
            std::snprintf(number, sizeof number, v ? "(address)" : "(null)");
        } else {
            std::snprintf(number, sizeof number, (one + "ll" + s.kind).c_str(), static_cast<unsigned long long>(s.wide ? v : static_cast<uint32_t>(v)));
        }
        out += number;
    }
    plain(std::strlen(format.text));
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' '))
        out.pop_back();
    return out;
}

void FindOwner(const Format& format, const RawWarning& raw, const LoadOrder& order, Warning& w)
{
    if (format.offset == kMissingPlugin) {
        w.missingPlugin = true;
        w.plugin = raw.texts[0];
        return;
    }
    const auto look = [&](int i) {          // true once the owner is known
        const Spec& s = format.specs[i];
        if (i >= format.count || (s.kind != 'X' && s.kind != 'x' && s.kind != 'u' && s.kind != 'd'))
            return false;                   // not a number after all
        const auto id = static_cast<uint32_t>(raw.args[i]);
        w.created |= id >> 24 == 0xFF;
        w.plugin = OwnerOf(id, order);
        return !w.plugin.empty();
    };
    const auto known = std::find_if(std::begin(kKnown), std::end(kKnown), [&](const Known& k) { return k.offset == format.offset; });
    if (known != std::end(kKnown)) {
        for (const int8_t i : known->ids)
            if (i < 0 || look(i))
                break;
    } else {
        // In the texts that are known, a form ID is always written as %08X, and so are a few other things.
        for (int i = 0; i < format.count; ++i) {
            const Spec& s = format.specs[i];
            if (s.length == 4 && std::memcmp(format.text + s.at, "%08X", 4) == 0 && !EndsWith(format.text, s.at, "flags ") &&
                !EndsWith(format.text, s.at, "changes ") && !EndsWith(format.text, s.at, "Stack: ") && look(i))
                break;
        }
    }
    if (!w.plugin.empty())
        w.created = false;
}

const char* PhaseWords(Phase p)
{
    return p == Phase::Loading ? "while loading" : p == Phase::Saving ? "while saving" : "while playing";
}

}  // namespace

int ReadFormat(const char* f, Spec (&specs)[kMaxArgs]) noexcept
{
    int count = 0;
    for (size_t i = 0; f[i] && count < kMaxArgs;) {
        if (f[i] != '%') {
            ++i;
            continue;
        }
        if (f[i + 1] == '%') {
            i += 2;
            continue;
        }
        Spec s;
        size_t k = i + 1;
        while (f[k] && std::strchr("-+ #0", f[k]))
            ++k;
        const size_t width = k;
        while (f[k] >= '0' && f[k] <= '9')
            ++k;
        if (k - width > 2)
            return count;
        if (f[k] == '.') {
            const size_t precision = ++k;
            while (f[k] >= '0' && f[k] <= '9')
                ++k;
            if (k - precision > 2)
                return count;
        }
        if (f[k] == 'I' && ((f[k + 1] == '6' && f[k + 2] == '4') || (f[k + 1] == '3' && f[k + 2] == '2'))) {
            s.wide = f[k + 1] == '6';
            k += 3;
        } else if (f[k] == 'l' && f[k + 1] == 'l') {
            s.wide = true;
            k += 2;
        } else if (f[k] == 'z') {
            s.wide = true;
            ++k;
        } else {
            while (f[k] == 'l' || f[k] == 'h')
                ++k;
        }
        switch (f[k]) {
        case 'i': case 'd': s.kind = 'd'; break;
        case 'u': case 'x': case 'X': case 's': case 'c': case 'p': s.kind = f[k]; break;
        case 'f': case 'g': case 'e': s.kind = 'f'; break;
        default: return count;                  // *, %n and whatever else: the rest is shown as it is
        }
        s.at = static_cast<uint16_t>(i);
        s.length = static_cast<uint16_t>(k + 1 - i);
        specs[count++] = s;
        i = k + 1;
    }
    return count;
}

std::string OwnerOf(uint32_t id, const LoadOrder& order)
{
    const uint32_t top = id >> 24, small = id >> 12 & 0xFFF;
    if (!id || top == 0xFF)
        return {};
    if (top == 0xFE)
        return small < order.light.size() ? order.light[small] : "";
    return top < order.full.size() ? order.full[top] : "";
}

std::vector<Warning> Summarize(const std::vector<RawWarning>& raw, const std::vector<Format>& formats, const LoadOrder& order)
{
    std::map<std::tuple<Phase, uint16_t, std::string>, Warning> found;
    for (const RawWarning& r : raw) {
        if (r.format >= formats.size())
            continue;
        const Format& f = formats[r.format];
        std::string text = Render(f, r);
        Warning& w = found[{ r.phase, r.format, text }];
        w.count += r.count;
        if (w.count > r.count)
            continue;
        w.phase = r.phase;
        w.text = std::move(text);
        FindOwner(f, r, order, w);
        for (const Meaning& m : kMeanings)
            if (m.offset ? m.offset == f.offset : std::strstr(f.text, m.text) != nullptr) {
                w.meaning = m.words;
                w.loses = m.loses;
                break;
            }
    }
    std::vector<Warning> all;
    for (auto& [key, w] : found)
        all.push_back(std::move(w));
    std::stable_sort(all.begin(), all.end(), [](const Warning& a, const Warning& b) { return a.loses != b.loses ? a.loses : a.count > b.count; });
    return all;
}

std::string WarningsText(const std::vector<Warning>& all, uint64_t dropped)
{
    std::string s;
    constexpr size_t kMost = 40;
    for (const Phase phase : { Phase::Loading, Phase::Saving, Phase::Playing }) {
        std::vector<const Warning*> here;
        uint64_t total = 0;
        for (const Warning& w : all)
            if (w.phase == phase) {
                here.push_back(&w);
                total += w.count;
            }
        if (here.empty())
            continue;
        s += "The game raised " + Number(total) + (total == 1 ? " warning " : " warnings ") + PhaseWords(phase) + ":\n";
        for (size_t i = 0; i < here.size() && i < kMost; ++i) {
            const Warning& w = *here[i];
            s += "  " + (!w.plugin.empty() ? "[" + ToUtf8(w.plugin) + "] " : w.created ? "[made during play] " : "") + HideUserName(ToUtf8(w.text)) + (w.count > 1 ? "  (" + Number(w.count) + " times)" : "") + "\n";
            if (!w.meaning.empty())
                s += "      " + w.meaning + "\n";
        }
        if (here.size() > kMost)
            s += "  and " + Number(here.size() - kMost) + " more kinds\n";
    }
    if (dropped)
        s += "  " + Number(dropped) + " more didn't fit in the list.\n";
    if (!s.empty())
        s += "  The plugin in brackets is the one the record belongs to. It isn't always the cause.\n";
    return s;
}

std::string WarningsJson(const std::vector<Warning>& all, uint64_t dropped)
{
    uint64_t total = dropped;
    for (const Warning& w : all)
        total += w.count;
    std::string s = "{\"total\": " + std::to_string(total) + ", \"dropped\": " + std::to_string(dropped) + ", \"list\": [";
    constexpr size_t kMost = 100;
    for (size_t i = 0; i < all.size() && i < kMost; ++i) {
        const Warning& w = all[i];
        s += std::string(i ? ", " : "") + "{\"when\": \"" + (w.phase == Phase::Loading ? "load" : w.phase == Phase::Saving ? "save" : "play") + "\", \"plugin\": " +
             (w.plugin.empty() ? "null" : Quote(w.plugin)) + ", \"losesData\": " + (w.loses ? "true" : "false") + ", \"count\": " + std::to_string(w.count) +
             ", \"text\": " + Quote(HideUserName(ToUtf8(w.text))) + "}";
    }
    return s + "]}";
}

std::string SkippedLine(const std::vector<Warning>& all, uint64_t dropped)
{
    std::map<std::string, uint64_t> by;
    uint64_t total = 0;
    for (const Warning& w : all)
        if (w.phase == Phase::Loading && w.loses && !w.missingPlugin) {
            total += w.count;
            if (!w.plugin.empty())
                by[w.plugin] += w.count;
        }
    if (!total)
        return {};
    const auto top = std::max_element(by.begin(), by.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
    std::string s = std::string("The game skipped ") + (dropped ? "at least " : "") + Number(total) + (total == 1 ? " saved record" : " saved records");
    if (top != by.end() && top->second == total)
        s += " of " + ToUtf8(top->first);
    s += " while loading";
    if (top != by.end() && top->second < total && top->second * 2 > total)
        s += ", most of them of " + ToUtf8(top->first);
    return s + ". Details are in SaveHealth.log.";
}

// ---- Catching them ----
bool WarningList::CopyText(uint64_t address, char* out, size_t size) noexcept
{
    // A page at a time: the text may end right before memory that can't be read.
    size_t have = 0;
    while (have < size) {
        const size_t step = std::min<size_t>(size - have, 4096 - ((address + have) & 4095));
        if (!read_(address + have, out + have, step)) {
            std::memset(out, 0, size);
            return false;
        }
        if (const void* end = std::memchr(out + have, 0, step)) {
            const size_t length = static_cast<size_t>(static_cast<const char*>(end) - out);
            std::memset(out + length, 0, size - length);
            return true;
        }
        have += step;
    }
    // Cut, but not in the middle of a letter outside ASCII.
    size_t length = size - 1;
    while (length > 0 && static_cast<unsigned char>(out[length - 1]) >= 0x80)
        --length;
    std::memset(out + length, 0, size - length);
    return true;
}

int WarningList::FindFormat(uint64_t address) noexcept
{
    const uint64_t offset = address - game_;
    const bool fixed = offset < gameSize_;      // part of the game, so it never changes
    Format fresh;
    const auto find = [&](bool compare) {
        for (int i = 0; i < formatCount_; ++i)
            if (formats_[i].offset == offset && (!compare || std::memcmp(formats_[i].text, fresh.text, sizeof fresh.text) == 0))
                return i;
        return -1;
    };
    if (fixed) {
        std::scoped_lock hold(lock_);
        if (const int i = find(false); i >= 0)
            return i;
    }
    fresh.offset = offset;
    if (!CopyText(address, fresh.text, sizeof fresh.text))
        std::memcpy(fresh.text, "(unreadable)", 13);
    fresh.count = ReadFormat(fresh.text, fresh.specs);
    std::scoped_lock hold(lock_);
    if (const int i = find(true); i >= 0)       // another thread was first, or the text isn't the game's
        return i;
    if (formatCount_ == kMostFormats) {
        ++dropped_;
        return -1;
    }
    formats_[formatCount_] = fresh;
    return formatCount_++;
}

void WarningList::Add(uint64_t address, const uint64_t* args) noexcept
{
    const int index = FindFormat(address);
    if (index < 0)
        return;
    const Format& format = formats_[index];     // once there, it never changes
    RawWarning w;
    w.format = static_cast<uint16_t>(index);
    w.phase = phase_;
    for (int i = 0, text = 0; i < format.count; ++i) {
        const Spec& s = format.specs[i];
        if (s.kind == 's') {
            if (text == kMaxTexts)
                continue;
            if (!args[i])
                std::memcpy(w.texts[text], "(null)", 7);
            else if (!CopyText(args[i], w.texts[text], kTextSize))
                w.texts[text][0] = '?';
            ++text;
        } else {
            w.args[i] = s.kind == 'p' ? args[i] != 0 : s.wide || s.kind == 'f' ? args[i] : static_cast<uint32_t>(args[i]);
        }
    }
    uint64_t hash = 14695981039346656037u;
    const auto mix = [&](const void* data, size_t size) {
        for (size_t i = 0; i < size; ++i)
            hash = (hash ^ static_cast<const unsigned char*>(data)[i]) * 1099511628211u;
    };
    mix(&w.format, sizeof w.format);
    mix(&w.phase, sizeof w.phase);
    mix(w.args, sizeof w.args);
    mix(w.texts, sizeof w.texts);

    std::scoped_lock hold(lock_);
    constexpr size_t kSlots = kMost * 2;
    for (size_t slot = hash % kSlots;; slot = (slot + 1) % kSlots) {        // at least half of them are always free
        if (!slots_[slot]) {
            if (count_ == kMost) {
                ++dropped_;
                return;
            }
            w.count = 1;
            warnings_[count_++] = w;
            slots_[slot] = static_cast<uint16_t>(count_);
            return;
        }
        RawWarning& have = warnings_[slots_[slot] - 1];
        if (have.format == w.format && have.phase == w.phase && std::memcmp(have.args, w.args, sizeof w.args) == 0 && std::memcmp(have.texts, w.texts, sizeof w.texts) == 0) {
            ++have.count;
            return;
        }
    }
}

WarningList::Taken WarningList::Take()
{
    Taken t;
    {
        std::scoped_lock hold(lock_);
        if (!count_ && !dropped_)
            return t;
    }
    t.warnings.reserve(kMost);                  // not while the game may be waiting
    t.formats.reserve(kMostFormats);
    std::scoped_lock hold(lock_);
    t.warnings.assign(warnings_, warnings_ + count_);
    t.formats.assign(formats_, formats_ + formatCount_);
    t.dropped = dropped_;
    count_ = 0;
    dropped_ = 0;
    std::memset(slots_, 0, sizeof slots_);
    return t;
}

}  // namespace savehealth
