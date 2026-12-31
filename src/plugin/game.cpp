#include "game.h"

#include <windows.h>

#include <cstdint>

namespace game {
namespace {

// Offsets from the start of Fallout4.exe 1.10.163. The plugin only loads for that version.
constexpr uint64_t kUserFolder = 0x5EDB640;         // char[260]: ...\My Games\Fallout4\ .
constexpr uint64_t kLocalSavePath = 0x36D5168;      // const char*: the value of sLocalSavePath:General, normally "Saves\"
constexpr uint64_t kDataHandler = 0x58CF080;        // TESDataHandler*
constexpr uint64_t kShowHUDMessage = 0x0AE1E90;     // void (const char* text, const char* sound, bool, bool)
// TESDataHandler: two arrays of TESFile*, the full plugins and the light ones. TESFile: the file name.
constexpr uint64_t kFullFiles = 0xFC0, kLightFiles = 0xFD8, kFileName = 0x70;
struct Array { uint64_t items; uint32_t capacity, pad0; uint32_t size, pad1; };

template <class T>
bool Read(uint64_t address, T& out) { return ReadBytes(address, &out, sizeof out); }

bool ReadText(uint64_t address, std::string& out, size_t limit)
{
    out.clear();
    for (char c; address && out.size() < limit && Read(address + out.size(), c); out += c)
        if (c == 0)
            return true;
    return false;
}

bool ReadFiles(uint64_t array, uint32_t most, std::vector<std::string>& out)
{
    Array a{};
    if (!Read(array, a) || a.size > most || a.size > a.capacity)
        return false;
    for (uint32_t i = 0; i < a.size; ++i) {
        uint64_t file = 0;
        std::string name;
        if (!Read(a.items + i * 8ull, file) || !ReadText(file + kFileName, name, MAX_PATH) || name.size() < 5)
            return false;
        out.push_back(name);
    }
    return true;
}

}  // namespace

uint64_t Base()
{
    static const uint64_t base = reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
    return base;
}

uint64_t ImageSize()
{
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(Base());
    return reinterpret_cast<const IMAGE_NT_HEADERS64*>(Base() + static_cast<uint64_t>(dos->e_lfanew))->OptionalHeader.SizeOfImage;
}

bool ReadBytes(uint64_t address, void* out, size_t size)
{
    SIZE_T got = 0;
    return address && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), out, size, &got) && got == size;
}

std::wstring FromGameText(const std::string& s)
{
    std::wstring wide(s.size(), L'\0');
    wide.resize(static_cast<size_t>(MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), wide.data(), static_cast<int>(wide.size()))));
    return wide;
}

std::string PathText(const std::filesystem::path& p)
{
    const auto u = p.u8string();
    return { u.begin(), u.end() };
}

std::filesystem::path UserFolder()
{
    std::string folder;
    if (!ReadText(Base() + kUserFolder, folder, MAX_PATH) || folder.size() < 3 || folder[1] != ':')
        return {};
    return FromGameText(folder);
}

std::filesystem::path SaveFolder()
{
    const std::filesystem::path user = UserFolder();
    uint64_t text = 0;
    std::string local;
    if (user.empty() || !Read(Base() + kLocalSavePath, text) || !ReadText(text, local, MAX_PATH))
        return {};
    return user / FromGameText(local);
}

savehealth::LoadOrder LoadedPlugins()
{
    savehealth::LoadOrder order;
    uint64_t handler = 0;
    if (!Read(Base() + kDataHandler, handler) || !handler || !ReadFiles(handler + kFullFiles, 255, order.full) ||
        order.full.empty() || _stricmp(order.full[0].c_str(), "Fallout4.esm") != 0 || !ReadFiles(handler + kLightFiles, 4096, order.light))
        return {};
    return order;
}

void ShowMessage(const std::string& text)
{
    const auto show = reinterpret_cast<void (*)(const char*, const char*, bool, bool)>(Base() + kShowHUDMessage);
    show(text.c_str(), nullptr, false, false);
}

}  // namespace game
