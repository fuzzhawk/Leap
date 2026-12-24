#include "driver_install.h"

#include <windows.h>
#include <shellapi.h>
#include <vector>

#include "log.h"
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

std::wstring slotValueNamed(HKEY k, const std::wstring& name) {
    wchar_t v[MAX_PATH] = L"";
    DWORD size = sizeof v - sizeof(wchar_t);
    RegQueryValueExW(k, name.c_str(), nullptr, nullptr, reinterpret_cast<BYTE*>(v), &size);
    return v;
}

std::wstring slotValue(HKEY k, int slot) { return slotValueNamed(k, L"midi" + std::to_wstring(slot)); }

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

// Remembers what a borrowed slot contained, so that removing the port can put it back.
constexpr wchar_t kOwnKey[] = L"SOFTWARE\\LeapMIDI";

std::wstring slotName(int slot) { return slot ? L"midi" + std::to_wstring(slot) : L"midi"; }

std::wstring baseName(const std::wstring& path) {
    const size_t cut = path.find_last_of(L"\\/");
    return cut == std::wstring::npos ? path : path.substr(cut + 1);
}

bool isWdmaud(const std::wstring& v) { return !lstrcmpiW(baseName(v).c_str(), L"wdmaud.drv"); }

bool dllMissing(const std::wstring& v, bool wow) {
    std::wstring path = v;
    if (v.find_first_of(L"\\/%") == std::wstring::npos) {
        const std::wstring ours = dllPath(wow);
        path = ours.substr(0, ours.find_last_of(L'\\') + 1) + v;
    } else if (wow || v.find(L'%') != std::wstring::npos) {
        return false;  // redirected or unexpanded path: cannot tell, so assume it is in use
    }
    return GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND;
}

// Windows looks at midi and midi1..midi9 only. Which of the nine can we have? 0 = none.
int chooseSlot(HKEY k, bool wow) {
    std::wstring v[10];
    int wdmaud = 0;
    for (int i = 0; i <= 9; i++) {
        v[i] = i ? slotValue(k, i) : slotValueNamed(k, L"midi");
        wdmaud += isWdmaud(v[i]);
    }
    for (int i = 1; i <= 9; i++)
        if (v[i].empty()) return i;
    // Windows adds an entry for its own driver, wdmaud.drv, for each MIDI device it has ever
    // met. One entry serves all devices, so the repeats are spare.
    if (wdmaud >= 2)
        for (int i = 9; i >= 1; i--)
            if (isWdmaud(v[i])) return i;
    for (int i = 9; i >= 1; i--)
        if (dllMissing(v[i], wow)) return i;  // left behind by an uninstalled program
    return 0;
}

// On Windows 10 version 2004 and later, the Audio Endpoint Builder service sometimes
// rebuilds this list from the installed device drivers, which drops our entry. Installing
// again puts it back.
std::wstring registerDll(bool wow) {
    HKEY k = openKey(wow, KEY_READ | KEY_WRITE);
    if (!k) return L"Could not open the Drivers32 registry key (administrator rights are needed)";
    std::wstring result;
    if (!findOurSlot(k)) {
        const int slot = chooseSlot(k, wow);
        if (!slot) {
            result = L"All nine Windows MIDI driver slots are used by other programs:\n";
            for (int i = 1; i <= 9; i++) result += L"\n" + slotName(i) + L" = " + slotValue(k, i);
            result += L"\n\nUninstall a virtual MIDI device you no longer need, then try again.";
        } else {
            const std::wstring name = slotName(slot), before = slotValue(k, slot);
            HKEY own = nullptr;
            LSTATUS e = RegCreateKeyExW(HKEY_LOCAL_MACHINE, kOwnKey, 0, nullptr, 0,
                                        KEY_WRITE | (wow ? KEY_WOW64_32KEY : KEY_WOW64_64KEY), nullptr, &own, nullptr);
            if (!e && !before.empty())
                e = RegSetValueExW(own, name.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(before.c_str()),
                                   static_cast<DWORD>((before.size() + 1) * sizeof(wchar_t)));
            else if (!e)
                RegDeleteValueW(own, name.c_str());
            if (own) RegCloseKey(own);
            if (!e) e = RegSetValueExW(k, name.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(kDll), sizeof kDll);
            if (e) result = errorText(L"Writing the Drivers32 registry value", static_cast<DWORD>(e));
        }
    }
    RegCloseKey(k);
    return result;
}

bool unregisterDll(bool wow) {
    HKEY k = openKey(wow, KEY_READ | KEY_WRITE);
    if (!k) return false;
    const REGSAM view = wow ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
    HKEY own = nullptr;
    RegOpenKeyExW(HKEY_LOCAL_MACHINE, kOwnKey, 0, KEY_READ | view, &own);
    bool ok = true;
    while (const int slot = ok ? findOurSlot(k) : 0) {
        const std::wstring name = slotName(slot), before = own ? slotValueNamed(own, name) : L"";
        ok = before.empty() ? !RegDeleteValueW(k, name.c_str())
                            : !RegSetValueExW(k, name.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(before.c_str()),
                                              static_cast<DWORD>((before.size() + 1) * sizeof(wchar_t)));
    }
    if (own) RegCloseKey(own);
    if (ok) RegDeleteKeyExW(HKEY_LOCAL_MACHINE, kOwnKey, view, 0);
    RegCloseKey(k);
    return ok;
}

}  // namespace

namespace driver {

State state() {
    const std::vector<BYTE> d64 = fileBytes(dllPath(false)), d32 = fileBytes(dllPath(true));
    if (d64.empty() || d32.empty()) return State::NotInstalled;
    if (!registered(false) || !registered(true)) return State::Removed;
    return d64 == resourceBytes(IDR_DRIVER64) && d32 == resourceBytes(IDR_DRIVER32) ? State::Ready : State::Outdated;
}

std::string slotList() {
    std::string s;
    for (bool wow : {false, true}) {
        s += wow ? "  32-bit:" : "  64-bit:";
        if (HKEY k = openKey(wow, KEY_READ)) {
            for (int i = 0; i <= 9; i++) s += " " + utf8(slotName(i)) + "=" + utf8(slotValueNamed(k, slotName(i)));
            RegCloseKey(k);
        }
        s += "\r\n";
    }
    return s;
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
        if (!unregisterDll(wow)) return L"Could not change the Drivers32 registry key (administrator rights are needed)";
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
