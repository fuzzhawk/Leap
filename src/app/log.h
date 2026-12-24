#pragma once
#include <string>

// Keeps recent events for the diagnostics report. Safe from any thread.
namespace applog {
void add(const std::string& line);
std::string text();
}
std::string utf8(const std::wstring& w);
std::wstring wide(const std::string& s);
std::wstring dataDir();  // %LOCALAPPDATA%\LeapMIDI, created if needed
