#include "backup.h"
#include "report.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace savehealth {
namespace {

constexpr const char* kUnfinished = "unfinished";

// Save names are long, so these paths can pass the usual limit of 260 characters. This form has no such limit.
fs::path Full(const fs::path& p)
{
#ifdef _WIN32
    std::error_code error;
    const std::wstring s = fs::absolute(p, error).lexically_normal().make_preferred().wstring();
    if (!error && s.size() > 3 && s[1] == L':' && s[2] == L'\\')
        return L"\\\\?\\" + s;
#endif
    return p;
}

// The few things done with files here. On Windows with its own functions: parts of std::filesystem fail there for the
// form of path above, depending on the compiler.
struct Entry {
    fs::path path;
    std::string name;
    bool folder = false;
    uint64_t size = 0;
};

#ifdef _WIN32
bool Exists(const fs::path& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
bool MakeFolder(const fs::path& p) { return CreateDirectoryW(p.c_str(), nullptr) != 0; }
bool Move(const fs::path& from, const fs::path& to) { return MoveFileExW(from.c_str(), to.c_str(), 0) != 0; }
bool DeleteOneFile(const fs::path& p) { return DeleteFileW(p.c_str()) != 0; }
bool DeleteEmptyFolder(const fs::path& p) { return RemoveDirectoryW(p.c_str()) != 0; }
std::string WhyNot() { return "Windows error " + std::to_string(GetLastError()) + "."; }
bool FreeSpace(const fs::path& folder, uint64_t& bytes)
{
    ULARGE_INTEGER free{};
    const bool ok = GetDiskFreeSpaceExW(folder.c_str(), &free, nullptr, nullptr) != 0;
    bytes = free.QuadPart;
    return ok;
}
#else
bool Exists(const fs::path& p) { std::error_code e; return fs::exists(p, e); }
bool MakeFolder(const fs::path& p) { std::error_code e; return fs::create_directory(p, e) && !e; }
bool Move(const fs::path& from, const fs::path& to) { std::error_code e; fs::rename(from, to, e); return !e; }
bool DeleteOneFile(const fs::path& p) { std::error_code e; return fs::remove(p, e) && !e; }
bool DeleteEmptyFolder(const fs::path& p) { return rmdir(p.c_str()) == 0; }
std::string WhyNot() { return "Error " + std::to_string(errno) + "."; }
bool FreeSpace(const fs::path& folder, uint64_t& bytes)
{
    std::error_code e;
    bytes = fs::space(folder, e).available;
    return !e;
}
#endif

fs::path FromUtf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string Text(const fs::path& p)
{
    const auto u = p.u8string();
    return { u.begin(), u.end() };
}

// False if the folder can't be listed to the end.
bool ListFolder(const fs::path& folder, std::vector<Entry>& out)
{
    out.clear();
#ifdef _WIN32
    WIN32_FIND_DATAW found;
    const HANDLE search = FindFirstFileW((folder / L"*").c_str(), &found);
    if (search == INVALID_HANDLE_VALUE)
        return false;
    do {
        const std::wstring name = found.cFileName;
        if (name != L"." && name != L"..")
            out.push_back({ folder / name, Text(name), (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0,
                            static_cast<uint64_t>(found.nFileSizeHigh) << 32 | found.nFileSizeLow });
    } while (FindNextFileW(search, &found));
    const bool whole = GetLastError() == ERROR_NO_MORE_FILES;
    FindClose(search);
    return whole;
#else
    std::error_code e;
    for (fs::directory_iterator it(folder, e), end; !e && it != end; it.increment(e)) {
        std::error_code ignored;
        const bool isFolder = it->is_directory(ignored);
        out.push_back({ it->path(), Text(it->path().filename()), isFolder, isFolder ? 0 : it->file_size(ignored) });
    }
    return !e;
#endif
}

bool MakeFolders(const fs::path& p)
{
    return Exists(p) || (p.has_relative_path() && MakeFolders(p.parent_path()) && MakeFolder(p));
}

std::string Lower(std::string s)
{
    for (char& c : s)
        c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    return s;
}

std::string PlaythroughID(const std::string& save)      // "Save12_1A2B3C4DM4E6F7261_..." has 1A2B3C4D
{
    const size_t at = save.find('_');
    if (at == std::string::npos || save.size() < at + 10)
        return {};
    const std::string id = save.substr(at + 1, 8);
    const char next = save[at + 9];
    const bool hex = std::all_of(id.begin(), id.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'); });
    return hex && id != "00000000" && (next == '_' || next == 'S' || next == 'M') ? id : std::string();
}

std::string Stamp(int64_t time)
{
    const std::time_t t = static_cast<std::time_t>(time);
    char text[32] = "";
    if (const std::tm* local = std::localtime(&t))
        std::strftime(text, sizeof text, "%Y-%m-%d %H.%M.%S", local);
    return text;
}

bool ReadStamp(const std::string& name, int64_t& time)  // only names that this file makes
{
    std::tm t{};
    int used = 0, copy = 2;
    if (name.size() < 19 || std::sscanf(name.c_str(), "%4d-%2d-%2d %2d.%2d.%2d%n", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec, &used) != 6 || used != 19)
        return false;
    if (name.size() > 19 && (std::sscanf(name.c_str() + 19, " (%2d)%n", &copy, &used) != 1 || name != name.substr(0, 19) + " (" + std::to_string(copy) + ")"))
        return false;
    t.tm_year -= 1900;
    t.tm_mon -= 1;
    t.tm_isdst = -1;
    time = std::mktime(&t);
    return time > 0;
}

// Fills in a Backup if the folder is one of ours, whole and untouched.
bool ReadBackup(const fs::path& folder, Backup& b)
{
    b = {};
    b.folder = folder;
    b.when = Text(folder.filename());
    if (!ReadStamp(b.when, b.time))
        return false;
    std::string partner;
    std::vector<Entry> files;
    if (!ListFolder(folder, files))
        return false;
    for (const Entry& e : files) {
        const std::string kind = Lower(Text(e.path.extension()));
        if (kind == ".fos" && !e.folder && b.save.empty()) {
            b.save = e.name;
            b.saveBytes = e.size;
        } else if (kind == ".f4se" && !e.folder && partner.empty()) {
            partner = e.name;
        } else {
            return false;
        }
        b.bytes += e.size;
    }
    return !b.save.empty() && (partner.empty() || partner == b.save.substr(0, b.save.size() - 4) + ".f4se");
}

std::vector<Backup> ListGroup(const fs::path& group)
{
    std::vector<Backup> all;
    std::vector<Entry> folders;
    ListFolder(group, folders);
    for (const Entry& e : folders)
        if (Backup b; e.folder && ReadBackup(e.path, b))
            all.push_back(std::move(b));
    std::sort(all.begin(), all.end(), [](const Backup& a, const Backup& b) { return a.time != b.time ? a.time > b.time : a.when > b.when; });
    return all;
}

// The same playthrough keeps its folder when the character gets another name.
fs::path GroupFolder(const fs::path& root, const std::string& save, const std::string& character)
{
    const std::string name = CharacterFolder(save, character), id = PlaythroughID(save);
    std::vector<Entry> groups;
    if (!id.empty() && !Exists(root / FromUtf8(name)) && ListFolder(root, groups))
        for (const Entry& e : groups)
            if (e.folder && e.name.ends_with("(" + id + ")"))
                return e.path;
    return root / FromUtf8(name);
}

// Virus scanners and sync programs open new files for a moment, and Windows then refuses to rename their folder.
bool MovePatiently(const fs::path& from, const fs::path& to)
{
    for (int attempt = 1; !Move(from, to); ++attempt) {
        if (attempt == 15)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    return true;
}

// Removes the "unfinished" folder of a group. Takes only the two kinds of files that belong in it.
bool Clear(const fs::path& unfinished)
{
    if (!Exists(unfinished))
        return true;
    std::vector<Entry> files;
    ListFolder(unfinished, files);
    for (const Entry& e : files)
        if (const std::string kind = Lower(Text(e.path.extension())); !e.folder && (kind == ".fos" || kind == ".f4se"))
            DeleteOneFile(e.path);
    return DeleteEmptyFolder(unfinished);
}

// Under the name "unfinished" first, so that half a pair never looks like a whole one.
bool Remove(const Backup& b)
{
    const fs::path unfinished = b.folder.parent_path() / kUnfinished;
    return Clear(unfinished) && Move(b.folder, unfinished) && Clear(unfinished);
}

bool WriteNew(const fs::path& path, const std::vector<uint8_t>& bytes, [[maybe_unused]] uint64_t fileTime, std::string& problem)
{
#ifdef _WIN32
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool ok = file != INVALID_HANDLE_VALUE;
    for (size_t at = 0; ok && at < bytes.size();) {
        DWORD wrote = 0;
        ok = WriteFile(file, bytes.data() + at, static_cast<DWORD>(std::min<size_t>(bytes.size() - at, 1u << 20)), &wrote, nullptr) && wrote > 0;
        at += wrote;
    }
    if (ok && fileTime) {
        const FILETIME time{ static_cast<DWORD>(fileTime), static_cast<DWORD>(fileTime >> 32) };
        SetFileTime(file, nullptr, nullptr, &time);
    }
    ok = ok && FlushFileBuffers(file);              // really on the disk before older pairs go
    const DWORD error = GetLastError();
    if (file != INVALID_HANDLE_VALUE)
        ok = CloseHandle(file) && ok;
    if (!ok)
        problem = "Windows can't write it (error " + std::to_string(error) + ").";
    return ok;
#else
    FILE* file = std::fopen(path.c_str(), "wbx");
    bool ok = file && std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size() && std::fflush(file) == 0 && fsync(fileno(file)) == 0;
    if (file)
        ok = std::fclose(file) == 0 && ok;
    if (!ok)
        problem = "It can't be written.";
    return ok;
#endif
}

void WriteHelp(const fs::path& root)
{
    const fs::path file = root / "How to restore a save.txt";
    if (Exists(file))
        return;
    const std::string text =
        "Save Health keeps copies of saves here that passed its check.\r\n\r\n"
        "To restore one:\r\n"
        "1. Close the game.\r\n"
        "2. Open your character's folder, then the date and time you want.\r\n"
        "3. Copy everything in it (the .fos and the .f4se file) to your saves folder. That is normally\r\n"
        "   Documents\\My Games\\Fallout4\\Saves. The two files belong together, so always copy both.\r\n"
        "4. Start the game and load that save.\r\n\r\n"
        "To keep a copy for good, rename its folder. Save Health only removes folders that still have the\r\n"
        "name it gave them.\r\n";
    std::string ignored;
    WriteNew(file, { text.begin(), text.end() }, 0, ignored);
}

// Gives up older pairs. `made` always stays.
void Trim(const BackupRules& rules, const fs::path& root, const fs::path& group, const fs::path& made, BackupOutcome& out)
{
    const auto give = [&](const Backup& b) {
        if (b.folder == made)
            return false;
        const std::string name = Text(b.folder.parent_path().filename()) + "/" + b.when;
        const bool gone = Remove(b);
        if (gone)
            out.removed.push_back(name);
        else
            out.problem = "The older backup " + name + " can't be removed.";
        return gone;
    };
    const std::vector<Backup> mine = ListGroup(group);
    std::vector<int64_t> times;
    for (const Backup& b : mine)
        times.push_back(b.time);
    for (const size_t i : Surplus(times, rules.pairs, rules.minutesApart))
        give(mine[i]);

    if (!rules.maxBytes)
        return;
    uint64_t total = 0;
    std::vector<Backup> spare;                              // everything but each character's newest
    std::vector<Entry> groups;
    ListFolder(root, groups);
    for (const Entry& e : groups) {
        const std::vector<Backup> theirs = e.folder ? ListGroup(e.path) : std::vector<Backup>();
        for (size_t i = 0; i < theirs.size(); ++i) {
            total += theirs[i].bytes;
            if (i)
                spare.push_back(theirs[i]);
        }
    }
    std::sort(spare.begin(), spare.end(), [](const Backup& a, const Backup& b) { return a.time < b.time; });
    for (const Backup& b : spare)
        if (total > rules.maxBytes && give(b))
            total -= b.bytes;
}

}  // namespace

std::string CharacterFolder(const std::string& save, const std::string& character)
{
    std::string name;
    size_t letters = 0;
    for (const char c : ToUtf8(character)) {
        const auto u = static_cast<unsigned char>(c);
        if ((u & 0xC0) != 0x80 && ++letters > 24)
            break;
        name += u < 0x20 || u == 0x7F || std::string("<>:\"/\\|?*").find(c) != std::string::npos ? '_' : c;
    }
    while (!name.empty() && (name.back() == ' ' || name.back() == '.'))
        name.pop_back();
    while (!name.empty() && name.front() == ' ')
        name.erase(0, 1);
    if (name.empty())
        name = "No name";
    const std::string id = PlaythroughID(save);
    if (!id.empty())
        return name + " (" + id + ")";
    // Windows keeps some names for itself, also with an ending: CON, NUL.txt, COM1 ...
    const std::string first = Lower(name.substr(0, name.find('.')));
    const bool numbered = first.size() == 4 && (first.starts_with("com") || first.starts_with("lpt")) && first[3] >= '0' && first[3] <= '9';
    return numbered || first == "con" || first == "nul" || first == "aux" || first == "prn" ? "_" + name : name;
}

std::vector<size_t> Surplus(const std::vector<int64_t>& times, uint32_t pairs, uint32_t minutesApart)
{
    std::vector<size_t> out;
    size_t kept = 0;                                        // the last one that stays, while going back in time
    for (size_t i = 1, stay = 1; i < times.size(); ++i) {
        // One between two others goes if those two are close enough to each other without it.
        const bool crowded = i + 1 < times.size() && times[kept] - times[i + 1] < static_cast<int64_t>(minutesApart) * 60;
        if (crowded || stay >= std::max(pairs, 1u)) {
            out.push_back(i);
        } else {
            kept = i;
            ++stay;
        }
    }
    return out;
}

std::vector<Backup> ListBackups(const BackupRules& rules, const std::string& save, const std::string& character)
{
    return ListGroup(GroupFolder(Full(rules.folder), save, character));
}

BackupOutcome MakeBackup(const BackupRules& rules, const SavePair& pair)
{
    BackupOutcome out;
    const fs::path root = Full(rules.folder), group = GroupFolder(root, pair.name, pair.character), unfinished = group / kUnfinished;
    const std::string stamp = Stamp(pair.savedAt), save = pair.name + ".fos";
    int64_t again = 0;
    if (!ReadStamp(stamp, again) || pair.name.empty()) {        // it must be recognised later, or it would never go
        out.problem = "The save has no usable date or name.";
        return out;
    }
    std::string when = stamp;
    for (const Backup& b : ListGroup(group))
        if (b.when.starts_with(stamp) && b.save == save && b.saveBytes == pair.fos.size()) {
            out.result = BackupResult::AlreadyThere;
            out.where = Text(group.filename()) + "/" + b.when;
            return out;
        }

    if (!MakeFolders(group)) {
        out.problem = "The folder can't be made. " + WhyNot();
        return out;
    }
    uint64_t space = 0;
    if (!FreeSpace(group, space)) {
        out.problem = "The free disk space can't be read.";
        return out;
    }
    if (space < pair.fos.size() + pair.f4se.size() + rules.keepFree) {
        out.result = BackupResult::DiskFull;
        out.problem = "Only " + Size(space) + " of disk space is free.";
        return out;
    }
    WriteHelp(root);

    if (!Clear(unfinished) || !MakeFolder(unfinished)) {
        out.problem = "The folder \"unfinished\" can't be used. " + WhyNot();
        return out;
    }
    if (!WriteNew(unfinished / FromUtf8(save), pair.fos, pair.fosTime, out.problem) ||
        (pair.hasF4se && !WriteNew(unfinished / FromUtf8(pair.name + ".f4se"), pair.f4se, pair.f4seTime, out.problem))) {
        Clear(unfinished);
        return out;
    }
    for (int n = 2; Exists(group / when) && n < 100; ++n)
        when = stamp + " (" + std::to_string(n) + ")";
    if (!MovePatiently(unfinished, group / when)) {
        out.problem = "The finished folder can't be renamed. " + WhyNot();
        Clear(unfinished);
        return out;
    }
    out.result = BackupResult::Made;
    out.where = Text(group.filename()) + "/" + when;
    Trim(rules, root, group, group / when, out);
    return out;
}

}  // namespace savehealth
