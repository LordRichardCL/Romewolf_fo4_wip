#pragma once
// Reads a Fallout 4 save (.fos), checks that it is complete, and counts what each plugin stores in it.
// Nothing here writes to a save.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace savehealth {

enum class Verdict {
    Good,       // every part is where the save says it is, up to the last byte
    Unsure,     // something this reader doesn't know; not a sign of damage by itself
    Damaged,    // cut short, or the parts don't fit together
};

struct PluginTotals {
    std::string name;
    bool light = false;
    uint64_t records = 0;
    uint64_t bytes = 0;     // as stored in the file, so after the game's compression
};

struct SaveReport {
    Verdict verdict = Verdict::Good;
    std::vector<std::string> problems;      // why it isn't Good, most important first

    uint64_t fileSize = 0;
    uint32_t saveVersion = 0, saveNumber = 0, level = 0;
    std::string character, location, playTime, gameVersion;
    uint8_t formVersion = 0;
    int64_t savedAt = 0;                    // seconds since 1970, UTC; 0 if unknown

    std::vector<PluginTotals> plugins;      // full plugins in load order, then light ones
    PluginTotals created;                   // objects made during play: their ID doesn't name a plugin
    PluginTotals unknown;                   // records whose ID leads to no plugin in the save's list
    bool ownersKnown = false;               // false if the file was cut before its list of IDs: most records are "unknown" then
    uint64_t records = 0, recordBytes = 0;
    uint64_t scriptBytes = 0;               // all Papyrus data together
    std::vector<std::string> notes;         // the game's own save history (empty unless bUseSaveGameHistory was on)
};

SaveReport CheckSave(const std::vector<uint8_t>& file);

// False if the file can't be read; `error` then says why. On Windows the file stays free to be
// renamed or deleted by the game while it is being read. Replacing an open file can still fail there, so `stop` is
// asked before every step of at most 1 MB; if it says true, the file is closed at once and `error` stays empty.
bool ReadWholeFile(const std::filesystem::path& path, std::vector<uint8_t>& out, std::string& error,
                   const std::function<bool()>& stop = {});

struct MissingPlugin {
    std::string name;
    uint64_t records = 0;       // records with its IDs: the game skips these when it loads the save
};
std::vector<MissingPlugin> FindMissing(const SaveReport& save, const std::vector<std::string>& loadedPlugins);

struct Change {
    std::string name;
    int64_t records = 0, bytes = 0;
};
// What changed per plugin between two saves, largest change in bytes first. Unchanged ones are left out.
std::vector<Change> CompareSaves(const SaveReport& before, const SaveReport& after);

}  // namespace savehealth
