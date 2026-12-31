#include "hook.h"
#include "game.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>

namespace hook {
namespace {

// Offsets from the start of Fallout4.exe 1.10.163.
constexpr uint64_t kSaveGameWarning = 0x0CD9DA0;    // void (const char* format, ...), 80 bytes
constexpr uint64_t kSaveLoadGame = 0x5A73360;       // BGSSaveLoadGame*: the function looks at this

// How Visual C++ begins a function with "...": it puts the four register arguments on the stack, where the others already
// are, by way of rsp or of a copy of it. Which of these the game has isn't known for certain. `whole` is how many bytes
// of it make room for the jump; they are complete instructions that work anywhere.
struct Beginning {
    uint8_t bytes[20];
    size_t size, whole;
};
constexpr Beginning kBeginnings[] = {
    { { 0x4C, 0x8B, 0xDC,                           // mov r11, rsp
        0x49, 0x89, 0x4B, 0x08,                     // mov [r11+8], rcx
        0x49, 0x89, 0x53, 0x10,                     // mov [r11+10h], rdx
        0x4D, 0x89, 0x43, 0x18,                     // mov [r11+18h], r8
        0x4D, 0x89, 0x4B, 0x20 }, 19, 7 },          // mov [r11+20h], r9
    { { 0x48, 0x8B, 0xC4,                           // mov rax, rsp
        0x48, 0x89, 0x48, 0x08,                     // mov [rax+8], rcx
        0x48, 0x89, 0x50, 0x10,                     // mov [rax+10h], rdx
        0x4C, 0x89, 0x40, 0x18,                     // mov [rax+18h], r8
        0x4C, 0x89, 0x48, 0x20 }, 19, 7 },          // mov [rax+20h], r9
    { { 0x48, 0x89, 0x4C, 0x24, 0x08,               // mov [rsp+8], rcx
        0x48, 0x89, 0x54, 0x24, 0x10,               // mov [rsp+10h], rdx
        0x4C, 0x89, 0x44, 0x24, 0x18,               // mov [rsp+18h], r8
        0x4C, 0x89, 0x4C, 0x24, 0x20 }, 20, 5 },    // mov [rsp+20h], r9
};

// The function starts with a jump to this. Then come the instructions that the jump replaced, and a jump to the rest.
constexpr uint8_t kDetour[] = {
    0x48, 0x89, 0x4C, 0x24, 0x08,                   //  0  mov [rsp+8], rcx         all four on the stack
    0x48, 0x89, 0x54, 0x24, 0x10,                   //  5  mov [rsp+10h], rdx
    0x4C, 0x89, 0x44, 0x24, 0x18,                   // 10  mov [rsp+18h], r8
    0x4C, 0x89, 0x4C, 0x24, 0x20,                   // 15  mov [rsp+20h], r9
    0x48, 0x83, 0xEC, 0x28,                         // 20  sub rsp, 28h
    0x48, 0x8D, 0x54, 0x24, 0x38,                   // 24  lea rdx, [rsp+38h]       the values after the message
    0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,             // 29  mov rax, <record>
    0xFF, 0xD0,                                     // 39  call rax                 rcx is still the message
    0x48, 0x83, 0xC4, 0x28,                         // 41  add rsp, 28h
    0x48, 0x8B, 0x4C, 0x24, 0x08,                   // 45  mov rcx, [rsp+8]         and back
    0x48, 0x8B, 0x54, 0x24, 0x10,                   // 50  mov rdx, [rsp+10h]
    0x4C, 0x8B, 0x44, 0x24, 0x18,                   // 55  mov r8, [rsp+18h]
    0x4C, 0x8B, 0x4C, 0x24, 0x20,                   // 60  mov r9, [rsp+20h]
};
constexpr uint8_t kJump[] = { 0xFF, 0x25, 0, 0, 0, 0 };     // jmp [rip]: to the address that follows; changes no register
constexpr size_t kRecordAt = 31, kLongest = sizeof kDetour + 7 + sizeof kJump + 8;

// Whether the code loads the pointer to BGSSaveLoadGame: mov <register>, [rip + distance]. Every function with "..."
// begins the same way, so this is what says that it is the right one.
bool UsesSaveLoadGame(const uint8_t (&code)[80], uint64_t address)
{
    for (size_t i = 0; i + 7 <= sizeof code; ++i) {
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
    const auto* form = std::find_if(std::begin(kBeginnings), std::end(kBeginnings), [&](const Beginning& b) { return std::memcmp(code, b.bytes, b.size) == 0; });
    if (form == std::end(kBeginnings)) {
        std::string found;
        for (int i = 0; i < 20; ++i) {
            char two[4];
            std::snprintf(two, sizeof two, " %02X", code[i]);
            found += two;
        }
        return "the function doesn't begin as expected, so another plugin may have changed it:" + found;
    }
    if (!UsesSaveLoadGame(code, address))
        return "the function begins as expected, but isn't the right one.";

    auto* memory = static_cast<F4SETrampolineInterface*>(f4se->QueryInterface(kF4SETrampoline));
    auto* detour = memory ? static_cast<uint8_t*>(memory->AllocateFromBranchPool(f4se->GetPluginHandle(), kLongest)) : nullptr;
    if (!detour)
        return "F4SE has no room for it.";
    std::memcpy(detour, kDetour, sizeof kDetour);
    std::memcpy(detour + kRecordAt, &record, 8);
    const uint64_t rest = address + form->whole;
    uint8_t* end = detour + sizeof kDetour;
    std::memcpy(end, code, form->whole);
    std::memcpy(end + form->whole, kJump, sizeof kJump);
    std::memcpy(end + form->whole + sizeof kJump, &rest, 8);
    FlushInstructionCache(GetCurrentProcess(), detour, kLongest);

    const int64_t distance = static_cast<int64_t>(reinterpret_cast<uint64_t>(detour) - (address + 5));
    if (distance != static_cast<int32_t>(distance) || address % 8)
        return "F4SE's memory is too far away.";

    // Eight bytes in one step, and only if they are still the ones seen above: nobody ever finds half a jump there. (A
    // thread that is right between the first two instructions of a form with rax or r11 would still be lost. F4SE loads
    // plugins before the game starts, so nothing is saving or loading yet.)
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
