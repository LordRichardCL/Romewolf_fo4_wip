#include "log.h"

#include <windows.h>

#include <cstdio>
#include <ctime>
#include <mutex>
#include <share.h>

// Never destroyed: a thread may still be logging while the game closes.
static std::mutex& Lock() { static auto* lock = new std::mutex; return *lock; }
static std::string& Early() { static auto* text = new std::string; return *text; }
static FILE* g_file;

void OpenLog(const std::filesystem::path& file)
{
    std::scoped_lock hold(Lock());
    if (g_file)
        return;
    std::filesystem::path previous = file;
    previous.replace_filename(file.stem().wstring() + L"_previous.log");
    MoveFileExW(file.c_str(), previous.c_str(), MOVEFILE_REPLACE_EXISTING);
    g_file = _wfsopen(file.c_str(), L"wb", _SH_DENYWR);     // others may read it while the game runs
    if (g_file) {
        std::fputs(Early().c_str(), g_file);
        std::fflush(g_file);
    }
    Early().clear();
}

void Log(const std::string& text)
{
    SYSTEMTIME now;
    GetLocalTime(&now);
    char time[16];
    std::snprintf(time, sizeof time, "%02u:%02u:%02u  ", now.wHour % 100u, now.wMinute % 100u, now.wSecond % 100u);
    std::scoped_lock hold(Lock());
    const std::string line = time + text + (text.ends_with('\n') ? "" : "\n");
    if (g_file) {
        std::fputs(line.c_str(), g_file);
        std::fflush(g_file);
    } else if (Early().size() < 65536) {
        Early() += line;
    }
}
