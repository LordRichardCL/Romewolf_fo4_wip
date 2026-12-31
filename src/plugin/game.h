#pragma once
// Everything taken from the running game (Fallout4.exe 1.10.163). It only reads; no game code or data is changed.
#include <filesystem>
#include <string>
#include <vector>

namespace game {

std::filesystem::path UserFolder();         // ...\My Games\Fallout4; empty if it can't be read
std::filesystem::path SaveFolder();         // where the game writes saves, from sLocalSavePath; empty if it can't be read
std::vector<std::string> LoadedPlugins();   // full, then light; empty if it can't be read or looks wrong
void ShowMessage(const std::string& text);  // top left of the HUD. Main thread only.

std::wstring FromGameText(const std::string& s);    // the game uses the Windows code page for paths
std::string PathText(const std::filesystem::path& p);

}  // namespace game
