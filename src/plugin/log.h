#pragma once
#include <filesystem>
#include <string>

void OpenLog(const std::filesystem::path& file);    // keeps the previous session's as <name>_previous.log
void Log(const std::string& text);                  // lines written before OpenLog are kept until then
