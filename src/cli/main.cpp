// savecheck: checks Fallout 4 saves without the game.
#include "../core/report.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#endif

namespace fs = std::filesystem;
using namespace savehealth;

static std::string g_report;

static void Say(const std::string& text)
{
    std::fwrite(text.data(), 1, text.size(), stdout);
    g_report += text;
}

static std::string Utf8(const fs::path& p)      // path::string() fails on names outside the Windows code page
{
    const auto u = p.u8string();
    return { u.begin(), u.end() };
}

static std::string Name(const fs::path& p) { return Utf8(p.filename()); }

static bool Write(const fs::path& path, const std::string& text)
{
#ifdef _WIN32
    FILE* f = _wfopen(path.c_str(), L"wb");
#else
    FILE* f = std::fopen(path.c_str(), "wb");
#endif
    const bool ok = f && std::fwrite(text.data(), 1, text.size(), f) == text.size();
    if (!(f && std::fclose(f) == 0 && ok)) {
        std::fprintf(stderr, "Can't write %s\n", Name(path).c_str());
        return false;
    }
    return true;
}

static const char kHelp[] =
    "savecheck: checks Fallout 4 saves (.fos). It only reads them.\n"
    "\n"
    "  savecheck                       every save in Documents\\My Games\\Fallout4\\Saves (Windows)\n"
    "  savecheck <file or folder> ...  these saves\n"
    "  savecheck --compare <old> <new> what each plugin added or lost between two saves\n"
    "\n"
    "  --details        list what each plugin stores, also for good saves\n"
    "  --report <file>  also write the text to a file\n"
    "  --json <file>    also write everything as JSON\n"
    "\n"
    "Exit code: 0 all good, 1 at least one damaged, 2 at least one not sure or unreadable, 3 wrong use.\n";

static int Compare(const fs::path& before, const fs::path& after)
{
    SaveReport reports[2];
    const fs::path* paths[] = { &before, &after };
    for (int i = 0; i < 2; ++i) {
        std::vector<uint8_t> bytes;
        std::string error;
        if (!ReadWholeFile(*paths[i], bytes, error)) {
            Say(Name(*paths[i]) + ": " + error + "\n");
            return 2;
        }
        reports[i] = CheckSave(bytes);
        Say((i ? "New: " : "Old: ") + Name(*paths[i]) + "\n     " + OneLine(reports[i]) + "\n");
    }
    const std::vector<Change> changes = CompareSaves(reports[0], reports[1]);
    Say(changes.empty() ? "\nNothing changed.\n" : "\n" + ChangesText(changes, 40));
    for (const SaveReport& r : reports)
        if (r.verdict != Verdict::Good) {
            Say("\nOne of the two didn't pass its check, so this comparison may be incomplete.\n");
            return r.verdict == Verdict::Damaged ? 1 : 2;
        }
    return 0;
}

static int Run(const std::vector<fs::path>& args)
{
    std::vector<fs::path> inputs, files;
    fs::path report, json;
    bool details = false, compare = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string a = Utf8(args[i]);
        if (a == "--help" || a == "-h" || a == "/?") {
            std::fputs(kHelp, stdout);
            return 0;
        } else if (a == "--details") {
            details = true;
        } else if (a == "--compare") {
            compare = true;
        } else if ((a == "--report" || a == "--json") && i + 1 < args.size()) {
            (a == "--report" ? report : json) = args[++i];
        } else if (a.starts_with("--")) {
            std::fprintf(stderr, "Unknown or incomplete option %s\n\n%s", a.c_str(), kHelp);
            return 3;
        } else {
            inputs.push_back(args[i]);
        }
    }

    int result = 0;
    if (compare) {
        if (inputs.size() != 2) {
            std::fprintf(stderr, "--compare needs two saves: the old one, then the new one.\n");
            return 3;
        }
        result = Compare(inputs[0], inputs[1]);
    } else {
#ifdef _WIN32
        wchar_t documents[MAX_PATH];
        if (inputs.empty() && SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_MYDOCUMENTS, nullptr, SHGFP_TYPE_CURRENT, documents)))
            inputs.push_back(fs::path(documents) / L"My Games" / L"Fallout4" / L"Saves");
#endif
        if (inputs.empty()) {
            std::fputs(kHelp, stdout);
            return 3;
        }
        for (const fs::path& in : inputs) {
            std::error_code error;
            if (!fs::is_directory(in, error)) {
                files.push_back(in);
                continue;
            }
            std::vector<fs::path> found;
            for (const auto& entry : fs::directory_iterator(in, error)) {
                std::string end = Utf8(entry.path().extension());
                std::transform(end.begin(), end.end(), end.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
                if (end == ".fos")
                    found.push_back(entry.path());
            }
            std::sort(found.begin(), found.end());
            if (found.empty())
                Say("No saves in " + HideUserName(Utf8(in)) + "\n");
            files.insert(files.end(), found.begin(), found.end());
        }
        size_t damaged = 0, unsure = 0;
        std::string all;
        for (const fs::path& path : files) {
            std::vector<uint8_t> bytes;
            std::string error;
            if (!ReadWholeFile(path, bytes, error)) {
                ++unsure;
                Say("unreadable " + Name(path) + "\n  ! " + error + "\n");
                continue;
            }
            const SaveReport r = CheckSave(bytes);
            damaged += r.verdict == Verdict::Damaged;
            unsure += r.verdict == Verdict::Unsure;
            Say(Name(path) + "\n  " + OneLine(r) + "\n");
            if (details || r.verdict != Verdict::Good || !r.notes.empty())
                Say(FullText(r, details ? 1000 : 10) + "\n");
            if (!json.empty())
                all += (all.empty() ? "\n" : ",\n") + ToJson(Name(path), r, nullptr);
        }
        if (files.size() > 1)
            Say("\n" + Number(files.size()) + " saves: " + Number(files.size() - damaged - unsure) + " good, " + Number(damaged) + " damaged, " + Number(unsure) + " not sure or unreadable.\n");
        if (!json.empty() && !Write(json, "{\"formatVersion\": 1, \"saves\": [" + all + "\n]}\n"))
            return 2;
        result = damaged ? 1 : unsure || files.empty() ? 2 : 0;
    }
    if (!report.empty() && !Write(report, g_report))
        return 2;
    return result;
}

static int Guarded(const std::vector<fs::path>& args)
{
    try {
        return Run(args);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "savecheck stopped: %s\n", e.what());
        return 2;
    }
}

#ifdef _WIN32
int main()
{
    SetConsoleOutputCP(CP_UTF8);
    int count = 0;
    wchar_t** words = CommandLineToArgvW(GetCommandLineW(), &count);
    std::vector<fs::path> args;
    for (int i = 1; words && i < count; ++i)
        args.emplace_back(words[i]);
    const int result = Guarded(args);
    DWORD others[2];
    if (GetConsoleProcessList(others, 2) == 1) {        // started by double-click or drag and drop: keep the window open
        std::fputs("\nPress Enter to close.", stdout);
        std::fflush(stdout);
        std::getchar();
    }
    return result;
}
#else
int main(int count, char** words) { return Guarded({ words + 1, words + count }); }
#endif
