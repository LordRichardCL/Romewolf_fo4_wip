#pragma once
// Keeps good saves as matched pairs: <folder>/<character>/<date and time>/<save>.fos and .f4se.
//
// A pair is written to a folder called "unfinished", which gets its real name only when everything is on the disk, so
// a pair is either whole or not there. Old pairs go only after the new one is in place. Only folders that still have
// the name given here and hold nothing but one pair are ever removed: renaming one, or adding a file, keeps it.
#include "save_file.h"

#include <optional>

namespace savehealth {

struct BackupRules {
    std::filesystem::path folder;
    uint32_t pairs = 5;                         // for each character
    uint32_t minutesApart = 10;                 // thins out saves made shortly after each other; 0 keeps each one
    uint64_t maxBytes = 2048ull << 20;          // all characters together; 0 for no limit
    uint64_t keepFree = 1024ull << 20;          // a backup must leave this much of the disk free
};

struct SavePair {
    std::string name;                           // of the save, without .fos
    std::string character;
    int64_t savedAt = 0;                        // seconds since 1970
    std::vector<uint8_t> fos, f4se;
    bool hasF4se = false;
    uint64_t fosTime = 0, f4seTime = 0;         // Windows file times, so that the copies keep them; 0 to leave out
};

struct Backup {
    std::filesystem::path folder;
    std::string when;                           // the folder's name: "2026-12-31 14.32.05", or with " (2)" after it
    int64_t time = 0;
    uint64_t bytes = 0;
    std::string save;                           // file name of the .fos
    uint64_t saveBytes = 0;
};

enum class BackupResult { Made, AlreadyThere, DiskFull, Failed };
struct BackupOutcome {
    BackupResult result = BackupResult::Failed;
    std::string where;                          // "Nora (1A2B3C4D)/2026-12-31 14.32.05"
    std::string problem;                        // why it failed, or what couldn't be tidied up afterwards
    std::vector<std::string> removed;           // older pairs that made room
};

BackupOutcome MakeBackup(const BackupRules& rules, const SavePair& pair);

// The character's backups, newest first.
std::vector<Backup> ListBackups(const BackupRules& rules, const std::string& save, const std::string& character);

// "Nora (1A2B3C4D)". The game puts the playthrough's ID in the names it gives to saves, which tells two characters with
// the same name apart. Saves named by the player have none.
std::string CharacterFolder(const std::string& save, const std::string& character);

// Which of these times (newest first) to give up, for one character. Never the newest.
std::vector<size_t> Surplus(const std::vector<int64_t>& times, uint32_t pairs, uint32_t minutesApart);

}  // namespace savehealth
