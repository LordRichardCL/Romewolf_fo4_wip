// Tests the backup store on real files. Usage: backup_tests <work folder>
#include "../src/core/backup.h"
#include "check.h"
#include "save_builder.h"

#include <algorithm>
#include <ctime>
#include <fstream>
#include <chrono>
#include <random>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace savehealth;

static fs::path g_work;
constexpr int64_t kStart = 1767190000;      // some moment in December 2025, far from a change of the clocks

static void Wipe(const fs::path& p)         // remove_all, but also for very long paths
{
#ifdef _WIN32
    std::wstring s = p.wstring();
    if (!s.starts_with(L"\\\\?\\"))
        s = L"\\\\?\\" + fs::path(s).make_preferred().wstring();
    WIN32_FIND_DATAW found;
    const HANDLE search = FindFirstFileW((s + L"\\*").c_str(), &found);
    if (search != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = found.cFileName;
            if (name != L"." && name != L"..")
                Wipe(s + L"\\" + name);
        } while (FindNextFileW(search, &found));
        FindClose(search);
        RemoveDirectoryW(s.c_str());
    }
    DeleteFileW(s.c_str());
#else
    fs::remove_all(p);
#endif
}

static BackupRules Rules(const std::string& folder)
{
    BackupRules r;
    r.folder = g_work / folder;
    Wipe(r.folder);
    r.minutesApart = 0;
    r.keepFree = 0;
    return r;
}

// A save whose .f4se can be told to belong to it.
static SavePair Pair(int number, int64_t savedAt, const std::string& id = "1A2B3C4D", const std::string& character = "Nora", uint32_t scriptBytes = 5000)
{
    FakeSave s;
    s.number = static_cast<uint32_t>(number);
    s.savedAt = savedAt;
    s.character = character;
    s.scriptBytes = scriptBytes;
    SavePair p;
    p.name = "Save" + std::to_string(number) + (id.empty() ? "" : "_" + id + "M4E6F7261_SanctuaryHillsWorld_000134_20251231140640_12_2");
    p.character = character;
    p.savedAt = savedAt;
    p.fos = s.Build();
    const std::string partner = "F4SE part of save " + std::to_string(number) + std::string(3000, '.');
    p.f4se.assign(partner.begin(), partner.end());
    p.hasF4se = true;
    return p;
}

static std::vector<uint8_t> Read(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary | std::ios::ate);
    std::vector<uint8_t> bytes(in ? static_cast<size_t>(in.tellg()) : 0);
    in.seekg(0);
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return bytes;
}

// The copy is a good save, and the .f4se next to it is the one that was made with it.
static bool Whole(const Backup& b)
{
    const std::vector<uint8_t> fos = Read(b.folder / fs::path(std::u8string(b.save.begin(), b.save.end())));
    const SaveReport r = CheckSave(fos);
    const std::vector<uint8_t> f4se = Read(b.folder / fs::path(std::u8string(b.save.begin(), b.save.end())).replace_extension(".f4se"));
    const std::string expected = "F4SE part of save " + std::to_string(r.saveNumber) + ".";
    return r.verdict == Verdict::Good && f4se.size() > 3000 && std::equal(expected.begin(), expected.end(), f4se.begin());
}

static std::vector<uint32_t> Numbers(const std::vector<Backup>& all)      // of the saves kept, newest first
{
    std::vector<uint32_t> n;
    for (const Backup& b : all)
        n.push_back(static_cast<uint32_t>(std::stoul(b.save.substr(4))));
    return n;
}
static std::vector<uint32_t> Kept(const BackupRules& r, const std::string& id = "1A2B3C4D", const std::string& character = "Nora")
{
    return Numbers(ListBackups(r, "Save0_" + id + "M4E_x", character));
}
using List = std::vector<uint32_t>;

static void Names()
{
    CHECK(CharacterFolder("Save12_1A2B3C4DM4E6F7261_Commonwealth_000134_20251231140640_12_2", "Nora") == "Nora (1A2B3C4D)");
    CHECK(CharacterFolder("Autosave1_1A2B3C4DSM4E_x", "Nora") == "Nora (1A2B3C4D)");
    CHECK(CharacterFolder("Quicksave0_1A2B3C4D_4E_x", "Nora") == "Nora (1A2B3C4D)");
    CHECK(CharacterFolder("before the boss", "Nora") == "Nora");
    CHECK(CharacterFolder("my_savegame_1", "Nora") == "Nora");
    CHECK(CharacterFolder("Save1_00000000_4E_x", "Nora") == "Nora");
    CHECK(CharacterFolder("Save1_1A2B3C4", "Nora") == "Nora");
    CHECK(CharacterFolder("a", "..\\..\\Windows") == ".._.._Windows");
    CHECK(CharacterFolder("a", "..") == "No name" && CharacterFolder("a", "") == "No name" && CharacterFolder("a", " . ") == "No name");
    CHECK(CharacterFolder("a", "What? <Me>/*:|\"") == "What_ _Me______");
    CHECK(CharacterFolder("a", "CON") == "_CON" && CharacterFolder("a", "com1.x") == "_com1.x" && CharacterFolder("a", "Conan") == "Conan");
    CHECK(CharacterFolder("a", "Zo\xEB") == "Zo\xC3\xAB");
    CHECK(CharacterFolder("a", std::string(200, 'x')) == std::string(24, 'x'));
}

static void WhichToGiveUp()
{
    CHECK(Surplus({}, 5, 10).empty() && Surplus({ 100 }, 0, 10).empty());
    CHECK((Surplus({ 5, 4, 3, 2, 1 }, 3, 0) == std::vector<size_t>{ 3, 4 }));
    CHECK((Surplus({ 5, 4, 3 }, 1, 0) == std::vector<size_t>{ 1, 2 }));

    // Playing for hours with a save every so many seconds: what is there after each one?
    for (const int64_t every : { 5, 60, 290, 600, 1800 }) {
        std::vector<int64_t> have;
        bool newest = true, few = true, reach = true;
        for (int64_t now = 0; now < 5 * 3600; now += every) {
            have.insert(have.begin(), now);
            const std::vector<size_t> out = Surplus(have, 5, 10);
            for (size_t i = out.size(); i--;)
                have.erase(have.begin() + static_cast<std::ptrdiff_t>(out[i]));
            newest &= have[0] == now;
            few &= have.size() <= 5;
            reach &= now < 3600 || now - have.back() >= 25 * 60;    // however often someone saves
        }
        CHECK(newest && few && reach);
        std::printf("a save every %4d s: backups from", static_cast<int>(every));
        for (const int64_t t : have)
            std::printf(" %d", static_cast<int>((have[0] - t) / 60));
        std::printf(" minutes before the last one\n");
    }
}

static void Copies()
{
    const BackupRules r = Rules("copies");
    CHECK(ListBackups(r, "x", "Nora").empty());
    const SavePair p = Pair(1, kStart);
    const BackupOutcome made = MakeBackup(r, p);
    CHECK(made.result == BackupResult::Made && made.problem.empty() && made.removed.empty());
    CHECK(made.where.starts_with("Nora (1A2B3C4D)/2025-12-31 ") || made.where.starts_with("Nora (1A2B3C4D)/2026-01-01 "));
    const std::vector<Backup> all = ListBackups(r, p.name, "Nora");
    CHECK(all.size() == 1 && all[0].time == kStart && all[0].save == p.name + ".fos" && all[0].bytes == p.fos.size() + p.f4se.size());
    CHECK(Read(all[0].folder / (p.name + ".fos")) == p.fos && Read(all[0].folder / (p.name + ".f4se")) == p.f4se);
    CHECK(Whole(all[0]));
    CHECK(!fs::exists(r.folder / "Nora (1A2B3C4D)" / "unfinished") && fs::exists(r.folder / "How to restore a save.txt"));

    CHECK(MakeBackup(r, p).result == BackupResult::AlreadyThere);
    CHECK(ListBackups(r, p.name, "Nora").size() == 1);
    CHECK(MakeBackup(r, Pair(2, kStart)).where.ends_with(" (2)"));         // two saves in one second
    CHECK((Kept(r) == List{ 2, 1 }));

    SavePair alone = Pair(3, kStart + 60);
    alone.hasF4se = false;
    CHECK(MakeBackup(r, alone).result == BackupResult::Made && ListBackups(r, p.name, "Nora")[0].bytes == alone.fos.size());

    // The same name, another playthrough. Then a playthrough whose character gets a new name.
    CHECK(MakeBackup(r, Pair(4, kStart, "99999999")).where.starts_with("Nora (99999999)/"));
    CHECK(MakeBackup(r, Pair(5, kStart + 9, "99999999", "Grognak")).where.starts_with("Nora (99999999)/"));
    CHECK((Kept(r, "99999999", "Grognak") == List{ 5, 4 }));
    CHECK(MakeBackup(r, Pair(6, kStart, "")).where.starts_with("Nora/"));

    // Paths longer than Windows normally allows, and letters outside the English alphabet.
    BackupRules deep = Rules("deep");
    for (int i = 0; i < 6; ++i)
        deep.folder /= "a folder with a rather long name, number " + std::to_string(i);
    SavePair special = Pair(7, kStart, "1A2B3C4D", "Zo\xEB");
    special.name += "_\xC3\xA9t\xC3\xA9";
    const BackupOutcome distant = MakeBackup(deep, special);
    CHECK(distant.result == BackupResult::Made);
    const std::vector<Backup> found = ListBackups(deep, special.name, special.character);
    CHECK(found.size() == 1 && found[0].save == special.name + ".fos" && found[0].saveBytes == special.fos.size());
    CHECK(!found.empty() && found[0].folder.native().size() + found[0].save.size() > 300);
    deep.pairs = 2;
    for (int i = 8; i <= 12; ++i) {
        SavePair next = Pair(i, kStart + i * 100, "1A2B3C4D", "Zo\xEB");
        const BackupOutcome more = MakeBackup(deep, next);
        CHECK(more.result == BackupResult::Made && more.problem.empty());
    }
    CHECK((Kept(deep, "1A2B3C4D", "Zo\xEB") == List{ 12, 11 }));
}

static void Trimming()
{
    BackupRules r = Rules("trimming");
    r.pairs = 3;
    BackupOutcome last;
    for (int i = 1; i <= 5; ++i)
        last = MakeBackup(r, Pair(i, kStart + i * 1000));
    CHECK((Kept(r) == List{ 5, 4, 3 }));
    CHECK(last.removed.size() == 1 && last.problem.empty());

    // What the player has touched stays: a renamed folder, and one with something else in it.
    std::vector<Backup> all = ListBackups(r, "Save0_1A2B3C4DM_x", "Nora");
    const fs::path group = all[0].folder.parent_path();
    fs::rename(all[2].folder, group / "before the Institute");
    std::ofstream(all[1].folder / "note.txt") << "mine";
    for (int i = 6; i <= 12; ++i)
        MakeBackup(r, Pair(i, kStart + i * 1000));
    CHECK((Kept(r) == List{ 12, 11, 10 }));
    CHECK(fs::exists(group / "before the Institute" / all[2].save) && fs::exists(all[1].folder / "note.txt") && fs::exists(all[1].folder / all[1].save));

    // The clock was set back: the new save looks older than the rest, and still it is the one to keep.
    CHECK(MakeBackup(r, Pair(13, kStart + 1)).result == BackupResult::Made);
    const List after = Kept(r);
    CHECK(std::find(after.begin(), after.end(), 13u) != after.end());

    // The size limit counts all characters, takes the oldest first, and leaves everyone their newest.
    BackupRules s = Rules("size");
    s.pairs = 100;
    const uint64_t one = Pair(1, kStart).fos.size() + Pair(1, kStart).f4se.size();
    s.maxBytes = one * 6 + one / 2;
    for (int i = 1; i <= 3; ++i)
        MakeBackup(s, Pair(i, kStart + i * 10, "AAAAAAAA", "Nate"));
    for (int i = 4; i <= 9; ++i)
        MakeBackup(s, Pair(i, kStart + i * 10));
    CHECK((Kept(s, "AAAAAAAA", "Nate") == List{ 3 }));
    CHECK((Kept(s) == List{ 9, 8, 7, 6, 5 }));
    s.maxBytes = 1;
    MakeBackup(s, Pair(10, kStart + 100));
    CHECK((Kept(s, "AAAAAAAA", "Nate") == List{ 3 }) && (Kept(s) == List{ 10 }));
    s.maxBytes = 0;
    for (int i = 11; i <= 20; ++i)
        MakeBackup(s, Pair(i, kStart + i * 10));
    CHECK(Kept(s).size() == 11);
}

static void WhenItFails()
{
    BackupRules r = Rules("failing");
    r.pairs = 2;
    MakeBackup(r, Pair(1, kStart + 10));
    MakeBackup(r, Pair(2, kStart + 20));
    const fs::path group = r.folder / "Nora (1A2B3C4D)";

    r.keepFree = 1ull << 62;                                // no disk has this much
    const BackupOutcome full = MakeBackup(r, Pair(3, kStart + 30));
    CHECK(full.result == BackupResult::DiskFull && full.problem.find("free") != std::string::npos);
    CHECK((Kept(r) == List{ 2, 1 }));
    r.keepFree = 0;

    // Left over from a game that was closed in the middle of a backup.
    fs::create_directory(group / "unfinished");
    std::ofstream(group / "unfinished" / "Save9.fos") << "half";
    CHECK((Kept(r) == List{ 2, 1 }));
    CHECK(MakeBackup(r, Pair(4, kStart + 40)).result == BackupResult::Made);
    CHECK((Kept(r) == List{ 4, 2 }) && !fs::exists(group / "unfinished"));

    // Someone else's file in there isn't ours to delete.
    fs::create_directory(group / "unfinished");
    std::ofstream(group / "unfinished" / "diary.txt") << "mine";
    CHECK(MakeBackup(r, Pair(5, kStart + 50)).result == BackupResult::Failed);
    CHECK(fs::exists(group / "unfinished" / "diary.txt") && (Kept(r) == List{ 4, 2 }));
    fs::remove_all(group / "unfinished");

    for (const int64_t date : { int64_t{ 0 }, int64_t{ -5000000 }, int64_t{ 400000000000 }, int64_t{ 1 } << 60 })
        CHECK(MakeBackup(r, Pair(6, date)).result == BackupResult::Failed);
    CHECK(fs::exists(group / "unfinished") == false && (Kept(r) == List{ 4, 2 }));

    // A file where the folder should be.
    BackupRules blocked = Rules("blocked");
    std::ofstream(blocked.folder) << "x";
    CHECK(MakeBackup(blocked, Pair(6, kStart)).result == BackupResult::Failed);

#ifndef _WIN32
    // Writing stops halfway, as on a disk that fills up.
    std::signal(SIGXFSZ, SIG_IGN);
    rlimit before{};
    getrlimit(RLIMIT_FSIZE, &before);
    for (const rlim_t limit : { 0, 1, 40000 }) {
        const rlimit small{ limit, before.rlim_max };
        setrlimit(RLIMIT_FSIZE, &small);
        const BackupOutcome cut = MakeBackup(r, Pair(7, kStart + 70));
        setrlimit(RLIMIT_FSIZE, &before);
        CHECK(cut.result == BackupResult::Failed && !cut.problem.empty() && cut.removed.empty());
        CHECK((Kept(r) == List{ 4, 2 }) && !fs::exists(group / "unfinished"));
    }
#endif
}

#ifndef _WIN32
// The game can be closed or crash at any moment. Whatever is listed afterwards must be whole, the newest finished pair
// must never be lost, and the next backup must work.
static void KilledHalfway()
{
    BackupRules r = Rules("killed");
    r.pairs = 3;
    r.minutesApart = 10;                    // so that there is something to tidy up nearly every time
    // How long one takes, start of the process included, so that the ends fall into every part of it.
    int64_t usual = 0;
    for (int i = -8; i < 0; ++i) {
        const SavePair p = Pair(100000 + i, kStart + i * 300, "1A2B3C4D", "Nora", 60000);
        const auto start = std::chrono::steady_clock::now();
        const pid_t child = fork();
        if (child == 0) {
            MakeBackup(r, p);
            _exit(0);
        }
        waitpid(child, nullptr, 0);
        usual = std::max<int64_t>(usual, std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
    }
    fs::remove_all(r.folder);
    MakeBackup(r, Pair(1, kStart, "1A2B3C4D", "Nora", 60000));
    std::mt19937 random(7);
    int cut = 0, broken = 0, lost = 0, tidying = 0, writing = 0;
    uint32_t newest = 1;
    constexpr int kRounds = 400;
    for (int i = 2; i < 2 + kRounds; ++i) {
        const SavePair p = Pair(i, kStart + i * 300, "1A2B3C4D", "Nora", 60000);
        int done[2];
        if (pipe(done) != 0)
            break;
        const pid_t child = fork();
        if (child == 0) {
            MakeBackup(r, p);
            _exit(write(done[1], "x", 1) == 1 ? 0 : 1);
        }
        close(done[1]);
        usleep(static_cast<useconds_t>(random() % static_cast<uint64_t>(usual + 1)));
        kill(child, SIGKILL);
        waitpid(child, nullptr, 0);
        char c;
        const bool finished = read(done[0], &c, 1) == 1;
        close(done[0]);
        cut += !finished;
        const std::vector<Backup> all = ListBackups(r, p.name, "Nora");
        for (const Backup& b : all)
            broken += !Whole(b);
        const uint32_t now = all.empty() ? 0 : Numbers(all)[0];
        writing += !finished && now != static_cast<uint32_t>(i);
        tidying += !finished && now == static_cast<uint32_t>(i);
        lost += now < newest || (finished && now != static_cast<uint32_t>(i));
        newest = std::max(newest, now);
    }
    std::printf("stopped %d of %d backups halfway (%d before the pair was in place, %d while tidying up): %d broken pairs, %d lost\n", cut, kRounds, writing, tidying, broken, lost);
    CHECK(writing > 20 && tidying > 5 && cut < kRounds);
    CHECK(broken == 0 && lost == 0);
    CHECK(MakeBackup(r, Pair(9999, kStart + 999900)).result == BackupResult::Made);
    CHECK(Kept(r).size() == 3 && !fs::exists(r.folder / "Nora (1A2B3C4D)" / "unfinished"));
}
#endif

int main(int count, char** words)
{
    if (count != 2) {
        std::printf("backup_tests <work folder>\n");
        return 3;
    }
    g_work = fs::absolute(words[1]);
    fs::create_directories(g_work);
    Names();
    WhichToGiveUp();
    Copies();
    Trimming();
    WhenItFails();
#ifndef _WIN32
    KilledHalfway();
#endif
    return Finish();
}
