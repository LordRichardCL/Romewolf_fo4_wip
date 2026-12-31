#pragma once
// Memory as large as the game's, inside this program, so the plugin's code finds everything at the offsets of 1.10.163.
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

inline uint8_t g_space[0x6A00000];

inline uint8_t* At(uint32_t offset)
{
    uint8_t* p = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)) + offset;
    if (p < g_space || p + 512 > g_space + sizeof g_space) {
        std::printf("offset %X is outside the stand-in's memory\n", offset);
        std::exit(3);
    }
    return p;
}

template <class T> void Put(void* at, T value) { std::memcpy(at, &value, sizeof value); }

inline void MakeExecutable(void* at, size_t size)
{
    DWORD old;
    VirtualProtect(at, size, PAGE_EXECUTE_READ, &old);
}

// SaveGameWarning(const char* format, ...), built like the game's: the four arguments go on the stack, then it looks at
// the pointer to BGSSaveLoadGame. If that isn't null, it calls `next` with the format and the address of the values.
// Visual C++ begins such a function in one of three ways. With the same lines in C++ (compiled_warning.cpp), Visual C++
// 2022 takes the one with r11, and the result is 80 bytes long, as in the game.
enum class Form { Rsp, Rax, R11 };
constexpr uint32_t kSaveGameWarning = 0xCD9DA0, kSaveLoadGame = 0x5A73360;
using WarningFunction = void (*)(const char*, ...);
inline WarningFunction PutCode(const uint8_t (&code)[80])
{
    uint8_t* at = At(kSaveGameWarning);
    DWORD old;
    VirtualProtect(at, sizeof code, PAGE_READWRITE, &old);
    std::memcpy(at, code, sizeof code);
    MakeExecutable(at, sizeof code);
    FlushInstructionCache(GetCurrentProcess(), at, sizeof code);
    Put(At(kSaveLoadGame), uint64_t{ 1 });
    return reinterpret_cast<WarningFunction>(at);
}
inline WarningFunction PutSaveGameWarning(void (*next)(const char*, const uint64_t*), Form form = Form::R11, uint32_t looksAt = kSaveLoadGame)
{
    if (form != Form::Rsp) {
        uint8_t code[80] = {
            0x48, 0x8B, 0xC4, 0x48, 0x89, 0x48, 0x08, 0x48, 0x89, 0x50, 0x10, 0x4C, 0x89, 0x40, 0x18, 0x4C, 0x89, 0x48, 0x20,
            0x48, 0x83, 0xEC, 0x28,                 // 19  sub rsp, 28h
            0x48, 0x8D, 0x50, 0x10,                 // 23  lea rdx, [rax+10h]
            0x48, 0x8B, 0x05, 0, 0, 0, 0,           // 27  mov rax, [rip + ...]
            0x48, 0x85, 0xC0,                       // 34  test rax, rax
            0x74, 0x0C,                             // 37  je 51
            0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,     // 39  mov rax, <next>
            0xFF, 0xD0,                             // 49  call rax
            0x48, 0x83, 0xC4, 0x28, 0xC3,           // 51  add rsp, 28h; ret
        };
        if (form == Form::R11) {                    // the same with r11, up to the lea
            const uint8_t other[] = { 0x4C, 0x8B, 0xDC, 0x49, 0x89, 0x4B, 0x08, 0x49, 0x89, 0x53, 0x10, 0x4D, 0x89, 0x43, 0x18, 0x4D, 0x89, 0x4B, 0x20,
                                      0x48, 0x83, 0xEC, 0x28, 0x49, 0x8D, 0x53, 0x10 };
            std::memcpy(code, other, sizeof other);
        }
        Put(code + 30, static_cast<int32_t>(looksAt - (kSaveGameWarning + 34)));
        Put(code + 41, next);
        return PutCode(code);
    }
    uint8_t code[80] = {
        0x48, 0x89, 0x4C, 0x24, 0x08, 0x48, 0x89, 0x54, 0x24, 0x10, 0x4C, 0x89, 0x44, 0x24, 0x18, 0x4C, 0x89, 0x4C, 0x24, 0x20,
        0x53,                                       // 20  push rbx
        0x48, 0x83, 0xEC, 0x20,                     // 21  sub rsp, 20h
        0x48, 0x8B, 0x05, 0, 0, 0, 0,               // 25  mov rax, [rip + ...]
        0x48, 0x85, 0xC0,                           // 32  test rax, rax
        0x74, 0x11,                                 // 35  je 54
        0x48, 0x8D, 0x54, 0x24, 0x38,               // 37  lea rdx, [rsp+38h]
        0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,         // 42  mov rax, <next>
        0xFF, 0xD0,                                 // 52  call rax
        0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3,         // 54  add rsp, 20h; pop rbx; ret
    };
    Put(code + 28, static_cast<int32_t>(looksAt - (kSaveGameWarning + 32)));
    Put(code + 44, next);
    return PutCode(code);
}

// What F4SE's branch pool is: code memory shortly before the program.
inline uint8_t* NearMemory(size_t size)
{
    const auto base = reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
    for (uint64_t at = (base & ~uint64_t{ 0xFFFF }) - 0x10000; at > 0x10000 && base - at < 0x70000000; at -= 0x10000)
        if (void* p = VirtualAlloc(reinterpret_cast<void*>(at), size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE))
            return static_cast<uint8_t*>(p);
    return nullptr;
}
