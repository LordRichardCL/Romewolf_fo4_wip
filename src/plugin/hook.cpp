#include "hook.h"
#include "game.h"

#include <windows.h>

#include <cstdio>
#include <cstring>

namespace hook {
namespace {

// Offsets from the start of Fallout4.exe 1.10.163.
constexpr uint64_t kSaveGameWarning = 0x0CD9DA0;    // void (const char* format, ...), 80 bytes
constexpr uint64_t kSaveLoadGame = 0x5A73360;       // BGSSaveLoadGame*: the function looks at this

// How every function with "..." begins: it puts its four register arguments on the stack, where the others already are.
constexpr uint8_t kBeginning[] = {
    0x48, 0x89, 0x4C, 0x24, 0x08,                   // mov [rsp+8], rcx
    0x48, 0x89, 0x54, 0x24, 0x10,                   // mov [rsp+10h], rdx
    0x4C, 0x89, 0x44, 0x24, 0x18,                   // mov [rsp+18h], r8
    0x4C, 0x89, 0x4C, 0x24, 0x20,                   // mov [rsp+20h], r9
};

// The first of those instructions is replaced by a jump to this. It is just as long, so nothing else has to move.
constexpr uint8_t kDetour[] = {
    0x48, 0x89, 0x4C, 0x24, 0x08,                   //  0  the same four, the replaced one included
    0x48, 0x89, 0x54, 0x24, 0x10,                   //  5
    0x4C, 0x89, 0x44, 0x24, 0x18,                   // 10
    0x4C, 0x89, 0x4C, 0x24, 0x20,                   // 15
    0x48, 0x83, 0xEC, 0x28,                         // 20  sub rsp, 28h
    0x48, 0x8D, 0x54, 0x24, 0x38,                   // 24  lea rdx, [rsp+38h]       the values after the message
    0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,             // 29  mov rax, <record>
    0xFF, 0xD0,                                     // 39  call rax                 rcx is still the message
    0x48, 0x83, 0xC4, 0x28,                         // 41  add rsp, 28h
    0x48, 0x8B, 0x4C, 0x24, 0x08,                   // 45  mov rcx, [rsp+8]
    0x48, 0x8B, 0x54, 0x24, 0x10,                   // 50  mov rdx, [rsp+10h]
    0x4C, 0x8B, 0x44, 0x24, 0x18,                   // 55  mov r8, [rsp+18h]
    0x4C, 0x8B, 0x4C, 0x24, 0x20,                   // 60  mov r9, [rsp+20h]
    0xFF, 0x25, 0, 0, 0, 0,                         // 65  jmp [rip]                on with the game's function
    0, 0, 0, 0, 0, 0, 0, 0,                         // 71  <its second instruction>
};
constexpr size_t kRecordAt = 31, kReturnAt = 71;

// Whether the code loads the pointer to BGSSaveLoadGame: mov <register>, [rip + distance]. Every function with "..."
// begins the same way, so this is what says that it is the right one.
bool UsesSaveLoadGame(const uint8_t (&code)[80], uint64_t address)
{
    for (size_t i = sizeof kBeginning; i + 7 <= sizeof code; ++i) {
        int32_t distance;
        std::memcpy(&distance, code + i + 3, 4);
        if (code[i] == 0x48 && code[i + 1] == 0x8B && (code[i + 2] & 0xC7) == 0x05 && address + i + 7 + static_cast<int64_t>(distance) == game::Base() + kSaveLoadGame)
            return true;
    }
    return false;
}

}  // namespace

std::string Install(const F4SEInterface* f4se, void (*record)(uint64_t, const uint64_t*))
{
    const uint64_t address = game::Base() + kSaveGameWarning;
    uint8_t code[80];
    if (!game::ReadBytes(address, code, sizeof code))
        return "the game's code can't be read.";
    if (std::memcmp(code, kBeginning, sizeof kBeginning) != 0) {
        std::string found;
        for (size_t i = 0; i < sizeof kBeginning; ++i) {
            char two[4];
            std::snprintf(two, sizeof two, " %02X", code[i]);
            found += two;
        }
        return "the function doesn't begin as expected, so another plugin may have changed it:" + found;
    }
    if (!UsesSaveLoadGame(code, address))
        return "the function begins as expected, but isn't the right one.";

    auto* memory = static_cast<F4SETrampolineInterface*>(f4se->QueryInterface(kF4SETrampoline));
    auto* detour = memory ? static_cast<uint8_t*>(memory->AllocateFromBranchPool(f4se->GetPluginHandle(), sizeof kDetour)) : nullptr;
    if (!detour)
        return "F4SE has no room for it.";
    std::memcpy(detour, kDetour, sizeof kDetour);
    const uint64_t rest = address + 5;
    std::memcpy(detour + kRecordAt, &record, 8);
    std::memcpy(detour + kReturnAt, &rest, 8);
    FlushInstructionCache(GetCurrentProcess(), detour, sizeof kDetour);

    const int64_t distance = static_cast<int64_t>(reinterpret_cast<uint64_t>(detour) - (address + 5));
    if (distance != static_cast<int32_t>(distance) || address % 8)
        return "F4SE's memory is too far away.";

    // Eight bytes in one step, and only if they are still the ones seen above: another thread finds either the old
    // instruction or the new one, never half of each.
    LONG64 before, after;
    std::memcpy(&before, code, 8);
    after = before;
    const auto jump = static_cast<int32_t>(distance);
    reinterpret_cast<uint8_t*>(&after)[0] = 0xE9;
    std::memcpy(reinterpret_cast<uint8_t*>(&after) + 1, &jump, 4);
    DWORD old;
    auto* place = reinterpret_cast<LONG64*>(address);
    if (!VirtualProtect(place, 8, PAGE_EXECUTE_READWRITE, &old))
        return "Windows doesn't let the code be changed, error " + std::to_string(GetLastError()) + ".";
    const bool done = InterlockedCompareExchange64(place, after, before) == before;
    VirtualProtect(place, 8, old, &old);
    FlushInstructionCache(GetCurrentProcess(), place, 8);
    return done ? "" : "the function was changed by something else at this very moment.";
}

}  // namespace hook
