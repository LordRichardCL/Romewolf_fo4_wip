#pragma once
// The game's own save and load warnings: what was caught while the game ran, turned into something readable.
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace savehealth {

enum class Phase : uint8_t { Playing, Loading, Saving };

constexpr int kMaxArgs = 8, kMaxTexts = 4, kTextSize = 80;

// One warning as it was raised.
struct RawWarning {
    uint16_t format = 0;                    // position in the list of formats
    Phase phase = Phase::Playing;
    uint32_t count = 0;                     // how often exactly this one was raised
    uint64_t args[kMaxArgs] = {};           // of an address only whether it was null: the rest differs each time
    char texts[kMaxTexts][kTextSize] = {};  // copies of the %s arguments, in order
};

// The part of a format that stands for one argument: "%08X".
struct Spec {
    uint16_t at = 0, length = 0;
    char kind = 0;                          // s, d, u, x, X, p, c or f
    bool wide = false;                      // 64 bits
};
// Returns how many there are, at most kMaxArgs. Stops at anything it doesn't know. Doesn't allocate or throw.
int ReadFormat(const char* format, Spec (&specs)[kMaxArgs]) noexcept;

struct Format {
    uint64_t offset = 0;                    // of the text in Fallout4.exe, which tells the messages apart
    char text[256] = {};
    Spec specs[kMaxArgs];
    int count = 0;
};

// Catches the warnings while the game runs. Add is called in the middle of the game's own work, on any of its threads:
// it uses only the memory it has from the start, never throws, and doesn't trust an address it is given.
class WarningList {
public:
    using ReadMemory = bool (*)(uint64_t address, void* out, size_t size);      // false if it isn't readable

    WarningList(uint64_t game, uint64_t gameSize, ReadMemory read) : game_(game), gameSize_(gameSize), read_(read) {}
    void Now(Phase phase) noexcept { phase_ = phase; }
    void Add(uint64_t format, const uint64_t* args) noexcept;

    struct Taken {
        std::vector<RawWarning> warnings;
        std::vector<Format> formats;
        uint64_t dropped = 0;               // there was no room for these
    };
    Taken Take();                           // everything so far, and starts again

    static constexpr int kMost = 4096, kMostFormats = 128;

private:
    int FindFormat(uint64_t address) noexcept;
    bool CopyText(uint64_t address, char* out, size_t size) noexcept;

    const uint64_t game_, gameSize_;
    const ReadMemory read_;
    std::atomic<Phase> phase_{ Phase::Playing };
    std::mutex lock_;                       // for everything below
    RawWarning warnings_[kMost];
    uint16_t slots_[kMost * 2] = {};        // where in warnings_, plus one; found by the warning's contents
    int count_ = 0;
    uint64_t dropped_ = 0;
    Format formats_[kMostFormats];          // these stay: the messages are the same all session
    int formatCount_ = 0;
};

// The game turns the form IDs in a save into those of the current load order as soon as it reads them, so the plugins
// loaded now are the right ones for every warning, also for those raised while loading.
struct LoadOrder {
    std::vector<std::string> full, light;
};
// The plugin whose record this is. Empty for no ID or one outside the load order.
std::string OwnerOf(uint32_t formID, const LoadOrder& order);

struct Warning {
    Phase phase = Phase::Playing;
    std::string text;                       // the game's own words, filled in
    std::string plugin;                     // that the record belongs to
    bool created = false;                   // the record belongs to no plugin: it was made during play
    bool missingPlugin = false;             // the warning that a plugin isn't loaded; there is a better message for that
    std::string meaning;                    // in plain words, where it is known for certain
    bool loses = false;                     // saved data is skipped
    uint64_t count = 0;
};
// Equal ones are counted together. Those that lose data come first, then the most frequent.
std::vector<Warning> Summarize(const std::vector<RawWarning>& raw, const std::vector<Format>& formats, const LoadOrder& order);

std::string WarningsText(const std::vector<Warning>& all, uint64_t dropped);
std::string WarningsJson(const std::vector<Warning>& all, uint64_t dropped);
// For the screen, after a load: only what was certainly skipped. Empty if there is nothing like that.
std::string SkippedLine(const std::vector<Warning>& all, uint64_t dropped);

}  // namespace savehealth
