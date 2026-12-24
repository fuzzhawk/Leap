#include "log.h"

#include <windows.h>
#include <deque>
#include <mutex>

namespace {
std::mutex g_mutex;
std::deque<std::string> g_lines;
}

void applog::add(const std::string& line) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char stamp[32];
    wsprintfA(stamp, "%02d:%02d:%02d.%03d  ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    std::lock_guard<std::mutex> lock(g_mutex);
    g_lines.push_back(stamp + line);
    if (g_lines.size() > 600) g_lines.pop_front();
}

std::string applog::text() {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::string s;
    for (const auto& l : g_lines) s += l + "\r\n";
    return s;
}

std::string utf8(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring wide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::wstring dataDir() {
    wchar_t base[MAX_PATH] = L".";
    GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    const std::wstring dir = std::wstring(base) + L"\\LeapMIDI";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}
