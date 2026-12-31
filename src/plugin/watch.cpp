#include "watch.h"

#include <windows.h>

static constexpr uint64_t kSecond = 10000000;       // file times count 100 ns steps

static bool WrittenAt(const std::filesystem::path& file, uint64_t& time)
{
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &info))
        return false;
    time = static_cast<uint64_t>(info.ftLastWriteTime.dwHighDateTime) << 32 | info.ftLastWriteTime.dwLowDateTime;
    return true;
}

uint64_t WrittenAt(const std::filesystem::path& file)
{
    uint64_t time = 0;
    return WrittenAt(file, time) ? time : 0;
}

// Two seconds of room: some drives keep times that roughly.
static bool Since(uint64_t written, uint64_t startedAt) { return written + 2 * kSecond >= startedAt; }

uint64_t FileTimeNow()
{
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    return static_cast<uint64_t>(now.dwHighDateTime) << 32 | now.dwLowDateTime;
}

Finish WaitForSave(const std::filesystem::path& fos, uint64_t startedAt, uint32_t seconds, const std::function<bool()>& replaced)
{
    std::filesystem::path unfinished = fos;
    unfinished += L".tmp";
    const uint64_t end = GetTickCount64() + seconds * 1000ull;
    for (;;) {
        if (replaced())             // from here on the .tmp, or its absence, says nothing about this save
            return Finish::Replaced;
        uint64_t time = 0;
        const bool waiting = WrittenAt(unfinished, time);
        if (!waiting && WrittenAt(fos, time) && Since(time, startedAt))
            return Finish::Renamed;
        if (GetTickCount64() >= end)
            return waiting ? Finish::LeftBehind : Finish::Gone;
        Sleep(100);
    }
}

Partner CheckPartner(const std::filesystem::path& fos, uint64_t startedAt)
{
    std::filesystem::path partner = fos;
    partner.replace_extension(L".f4se");
    uint64_t time = 0;
    if (!WrittenAt(partner, time))
        return Partner::Missing;
    return Since(time, startedAt) ? Partner::Present : Partner::Old;
}
