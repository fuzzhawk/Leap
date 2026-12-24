#include "driver_install.h"

#include <windows.h>
#include <shellapi.h>
#include <vector>

#include "resource.h"

namespace {

constexpr wchar_t kKey[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Drivers32";
constexpr wchar_t kDll[] = L"leapmidi.dll";

bool is64BitWindows() {
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    return si.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_INTEL;
}

std::wstring dllPath(bool wow) {
    wchar_t dir[MAX_PATH] = L"";
    if (wow) GetSystemWow64DirectoryW(dir, MAX_PATH);
    else GetSystemDirectoryW(dir, MAX_PATH);
    return std::wstring(dir) + L"\\" + kDll;
}

std::vector<BYTE> resourceBytes(int id) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!r) return {};
    const BYTE* p = static_cast<const BYTE*>(LockResource(LoadResource(nullptr, r)));
    return std::vector<BYTE>(p, p + SizeofResource(nullptr, r));
}

std::vector<BYTE> fileBytes(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return {};
    std::vector<BYTE> b(GetFileSize(f, nullptr));
    DWORD got = 0;
    if (!b.empty()) ReadFile(f, b.data(), static_cast<DWORD>(b.size()), &got, nullptr);
    CloseHandle(f);
    b.resize(got);
    return b;
}

std::wstring errorText(const std::wstring& what, DWORD err) {
    return what + L" failed (Windows error " + std::to_wstring(err) + L")";
}

std::wstring writeDll(const std::wstring& path, const std::vector<BYTE>& bytes) {
    if (fileBytes(path) == bytes) return L"";
    // A music program that is running may have the old copy loaded. A loaded DLL
    // cannot be overwritten, but it can be renamed out of the way.
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES && !DeleteFileW(path.c_str())) {
        const std::wstring old = path + L"." + std::to_wstring(GetTickCount()) + L".old";
        if (!MoveFileW(path.c_str(), old.c_str())) return errorText(L"Replacing " + path, GetLastError());
        MoveFileExW(old.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    }
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return errorText(L"Writing " + path, GetLastError());
    DWORD wrote = 0;
    const BOOL ok = WriteFile(f, bytes.data(), static_cast<DWORD>(bytes.size()), &wrote, nullptr);
    const DWORD err = GetLastError();
    CloseHandle(f);
    return ok && wrote == bytes.size() ? L"" : errorText(L"Writing " + path, err);
}

HKEY openKey(bool wow, REGSAM access) {
    HKEY k = nullptr;
    RegOpenKeyExW(HKEY_LOCAL_MACHINE, kKey, 0, access | (wow ? KEY_WOW64_32KEY : KEY_WOW64_64KEY), &k);
    return k;
}

std::wstring slotValue(HKEY k, int slot) {
    wchar_t v[MAX_PATH] = L"";
    DWORD size = sizeof v - sizeof(wchar_t);
    const std::wstring name = L"midi" + std::to_wstring(slot);
    RegQueryValueExW(k, name.c_str(), nullptr, nullptr, reinterpret_cast<BYTE*>(v), &size);
    return v;
}

int findOurSlot(HKEY k) {
    for (int i = 1; i <= 9; i++)
        if (!lstrcmpiW(slotValue(k, i).c_str(), kDll)) return i;
    return 0;
}

bool registered(bool wow) {
    HKEY k = openKey(wow, KEY_READ);
    if (!k) return false;
    const bool yes = findOurSlot(k) != 0;
    RegCloseKey(k);
    return yes;
}

std::wstring registerDll(bool wow) {
    HKEY k = openKey(wow, KEY_READ | KEY_WRITE);
    if (!k) return L"Could not open the Drivers32 registry key (administrator rights are needed)";
    std::wstring result;
    if (!findOurSlot(k)) {
        int slot = 0;
        for (int i = 1; i <= 9 && !slot; i++) {
            const std::wstring v = slotValue(k, i);
            // Windows lists its own wdmaud.drv in spare slots on some machines; leave those.
            if (v.empty()) slot = i;
        }
        if (!slot) {
            result = L"All nine Windows MIDI driver slots (midi1-midi9) are in use";
        } else {
            const std::wstring name = L"midi" + std::to_wstring(slot);
            const LSTATUS e = RegSetValueExW(k, name.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(kDll), sizeof kDll);
            if (e) result = errorText(L"Writing the Drivers32 registry value", static_cast<DWORD>(e));
        }
    }
    RegCloseKey(k);
    return result;
}

}  // namespace

namespace driver {

bool installed() {
    const bool x64 = is64BitWindows();
    if (!registered(false) || GetFileAttributesW(dllPath(false).c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    return !x64 || (registered(true) && GetFileAttributesW(dllPath(true).c_str()) != INVALID_FILE_ATTRIBUTES);
}

bool upToDate() {
    return installed() && fileBytes(dllPath(false)) == resourceBytes(IDR_DRIVER64) &&
           fileBytes(dllPath(true)) == resourceBytes(IDR_DRIVER32);
}

std::wstring installElevated() {
    if (!is64BitWindows()) return L"LeapMIDI needs 64-bit Windows";
    const std::vector<BYTE> d64 = resourceBytes(IDR_DRIVER64), d32 = resourceBytes(IDR_DRIVER32);
    if (d64.empty() || d32.empty()) return L"This build does not contain the MIDI driver files";
    std::wstring e = writeDll(dllPath(false), d64);
    if (e.empty()) e = writeDll(dllPath(true), d32);
    if (e.empty()) e = registerDll(false);
    if (e.empty()) e = registerDll(true);
    return e;
}

std::wstring uninstallElevated() {
    std::wstring result;
    for (bool wow : {false, true}) {
        HKEY k = openKey(wow, KEY_READ | KEY_WRITE);
        if (!k) return L"Could not open the Drivers32 registry key (administrator rights are needed)";
        while (int slot = findOurSlot(k))
            if (RegDeleteValueW(k, (L"midi" + std::to_wstring(slot)).c_str())) break;
        RegCloseKey(k);
        const std::wstring path = dllPath(wow);
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES && !DeleteFileW(path.c_str()) &&
            !MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT))
            result = errorText(L"Deleting " + path, GetLastError());
    }
    return result;
}

bool runElevated(bool install, void* owner) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    SHELLEXECUTEINFOW si{};
    si.cbSize = sizeof si;
    si.fMask = SEE_MASK_NOCLOSEPROCESS;
    si.hwnd = static_cast<HWND>(owner);
    si.lpVerb = L"runas";
    si.lpFile = exe;
    si.lpParameters = install ? L"--install-driver" : L"--uninstall-driver";
    si.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&si) || !si.hProcess) return false;
    WaitForSingleObject(si.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(si.hProcess, &code);
    CloseHandle(si.hProcess);
    return code == 0;
}

}  // namespace driver
