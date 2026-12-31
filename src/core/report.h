#pragma once
// Turns a SaveReport into text for people and JSON for other programs.
#include "save_file.h"

#include <string>

namespace savehealth {

const char* VerdictWord(Verdict v);         // "good", "not sure", "damaged"
std::string Number(uint64_t n);             // 1,234,567
std::string Size(uint64_t bytes);           // 12.3 MB
std::string ToUtf8(const std::string& s);   // names in a save can be in the Windows code page
// C:\Users\<name>\... becomes C:\Users\...\..., and so does the name in the game's own history note:
// "***Saving game: <save> (<name> - 12/31/2026 14:32:05, EXE Version: ...". Notes must come here before anyone sees them.
std::string HideUserName(std::string s);

std::string Quote(const std::string& s);    // as JSON
std::string OneLine(const SaveReport& r);
// maxPlugins: how many plugins to list, those that store the most first.
std::string FullText(const SaveReport& r, size_t maxPlugins);
std::string ChangesText(const std::vector<Change>& changes, size_t most);

// One save as a JSON object. `missing` may be null when the load order isn't known.
std::string ToJson(const std::string& file, const SaveReport& r, const std::vector<MissingPlugin>* missing);

}  // namespace savehealth
