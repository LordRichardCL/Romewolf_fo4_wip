#pragma once
// Everything taken from the running game (Fallout4.exe 1.10.163). It only reads; no game code or data is changed here.
#include "../core/warnings.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace game {

uint64_t Base();                            // where Fallout4.exe is in memory
uint64_t ImageSize();
bool ReadBytes(uint64_t address, void* out, size_t size);   // false instead of a crash if it isn't readable

std::filesystem::path UserFolder();         // ...\My Games\Fallout4; empty if it can't be read
std::filesystem::path SaveFolder();         // where the game writes saves, from sLocalSavePath; empty if it can't be read
savehealth::LoadOrder LoadedPlugins();      // empty if it can't be read or looks wrong
void ShowMessage(const std::string& text);  // top left of the HUD. Main thread only.

std::wstring FromGameText(const std::string& s);    // the game uses the Windows code page for paths
std::string PathText(const std::filesystem::path& p);

}  // namespace game
