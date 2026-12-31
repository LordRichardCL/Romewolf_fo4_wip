#pragma once
// Waits for the game to finish a save. F4SE says "saved" while the file is still called <name>.fos.tmp; the game
// renames it to <name>.fos a moment later. Only names and dates are looked at here, so nothing gets in the game's way.
#include <cstdint>
#include <filesystem>
#include <functional>

enum class Finish {
    Renamed,        // <name>.fos is there, newer than the start of the save, and the .tmp is gone
    LeftBehind,     // the .tmp is still there: the game couldn't finish
    Gone,           // neither: deleted or renamed in the meantime
    Replaced,       // a newer save of the same name has begun; that one gets its own check
};

uint64_t FileTimeNow();
uint64_t WrittenAt(const std::filesystem::path& file);        // 0 if it isn't there
Finish WaitForSave(const std::filesystem::path& fos, uint64_t startedAt, uint32_t seconds, const std::function<bool()>& replaced);

enum class Partner { Present, Missing, Old };       // the .f4se file with the script extender's part of the save
Partner CheckPartner(const std::filesystem::path& fos, uint64_t startedAt);
