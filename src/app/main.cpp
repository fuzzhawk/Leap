// LeapMIDI's window. Left: what the Leap sees. Right: settings for the current page.
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <objbase.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "driver_install.h"
#include "engine.h"
#include "log.h"
#include "resource.h"

using namespace leap;

namespace {

constexpr int kClientW = 1130, kClientH = 742, kCanvasW = 700, kPanelX = 716, kPanelW = 400;
constexpr COLORREF kBack = RGB(20, 24, 30), kInk = RGB(214, 222, 230), kDim = RGB(120, 132, 145), kCyan = RGB(77, 208, 225),
                   kOrange = RGB(255, 167, 90), kCell = RGB(36, 43, 53);

enum Id {
    kPagePlay = 200, kPageScan, kSrcLeap, kSrcDemo, kSrcMouse, kReport,
    kOutput, kInstall, kMode, kKey, kScale, kOctave, kOctaves, kChannel, kTwoHands, kBpm, kGrip, kSmooth, kExposure, kAutoExposure,
    kBright, kFlipX, kFlipZ, kRelearn,
    kScanEmpty, kScanShots, kScanShot, kScanTimer, kScanEvery, kScanBuild, kScanRelief, kScanReset, kScanStl, kScanPly, kScanDial,
    kScanNear, kScanFar, kScanBottom, kScanTop, kScanExposure, kScanFlip,
    kCc = 400, kLearn = 440, kLabel = 900,
};

struct App {
    HINSTANCE inst = nullptr;
    HWND wnd = nullptr;
    HFONT font = nullptr, bold = nullptr, fine = nullptr;
    double scale = 1;
    Engine engine;
    Settings settings;
    ScanSettings scan;
    Page page = Page::Play;
    PlayView play;
    ScanView scanView;
    std::vector<HWND> pageControls[2];
    driver::State port = driver::State::NotInstalled;
    std::string outputs;   // list shown in the combo, to notice changes
    HWND help = nullptr, scanText = nullptr, status = nullptr, midi = nullptr;
    // Mesh preview.
    float yaw = 30, pitch = 20, zoom = 0.95f;
    std::vector<uint32_t> meshPx;
    bool meshDirty = true, dragging = false;
    int meshW = 0, meshH = 0;
    uint32_t meshSeen = 0;
    POINT drag{};
    bool mouseDown = false;
    float wheel = 0;
    double nextShot = 0;
    bool timed = false;
    double every = 0;  // seconds between timed shots; 0 = as chosen in the list
    double quitAt = 0;
} g;

int S(double v) { return static_cast<int>(std::lround(v * g.scale)); }
RECT rc(double x, double y, double w, double h) { return {S(x), S(y), S(x + w), S(y + h)}; }

// ---- Files ----

std::string readFile(const std::wstring& path) {
    std::string s;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return s;
    s.resize(std::min<DWORD>(GetFileSize(f, nullptr), 1 << 20));
    DWORD got = 0;
    if (!s.empty()) ReadFile(f, &s[0], static_cast<DWORD>(s.size()), &got, nullptr);
    s.resize(got);
    CloseHandle(f);
    return s;
}

bool writeFile(const std::wstring& path, const std::string& s) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    const bool ok = WriteFile(f, s.data(), static_cast<DWORD>(s.size()), &wrote, nullptr) && wrote == s.size();
    CloseHandle(f);
    return ok;
}

std::wstring settingsPath() { return dataDir() + L"\\settings.ini"; }

void applySettings() {
    g.engine.setSettings(g.settings);
    g.engine.setScanSettings(g.scan);
}

std::string report() {
    std::string s = "LeapMIDI " LEAPMIDI_VERSION " report\r\n\r\n";
    OSVERSIONINFOW v{};
    v.dwOSVersionInfoSize = sizeof v;
    using RtlGetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    if (auto f = reinterpret_cast<RtlGetVersion>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")))) f(&v);
    s += "Windows " + std::to_string(v.dwMajorVersion) + "." + std::to_string(v.dwMinorVersion) + " build " + std::to_string(v.dwBuildNumber) + "\r\n";
    const UsbInfo usb = leapUsbInfo();
    s += std::string("Leap on USB: ") + (usb.present ? "yes" : "no") + "\r\n" + usb.text;
    s += "Cameras:\r\n" + cameraList();
    s += std::string("Camera access blocked in Windows settings: ") + (cameraAccessDenied() ? "yes" : "no") + "\r\n";
    s += std::string("Virtual MIDI port installed: ") + std::vector<const char*>{"no", "removed by Windows", "yes, other version", "yes"}[static_cast<size_t>(driver::state())] +
         "\r\nWindows MIDI driver slots:\r\n" + driver::slotList() + "MIDI outputs:\r\n";
    for (const auto& o : MidiOut::list()) s += "  " + o + "\r\n";
    s += "MIDI inputs:\r\n";
    for (UINT i = 0; i < midiInGetNumDevs(); i++) {
        MIDIINCAPSW c{};
        if (!midiInGetDevCapsW(i, &c, sizeof c)) s += "  " + utf8(c.szPname) + "\r\n";
    }
    s += "\r\nStatus: " + g.engine.status() + "\r\n" + g.engine.midiStatus() + "\r\n\r\nLog:\r\n" + applog::text();
    return s;
}

// A disc to print and put under the object: one tick per shot.
std::string dialSvg(int shots) {
    std::string s = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"180mm\" height=\"180mm\" viewBox=\"-90 -90 180 180\">\n"
                    "<circle r=\"85\" fill=\"none\" stroke=\"#000\" stroke-width=\".3\"/><circle r=\"1\"/>\n";
    char b[320];
    for (int i = 0; i < shots; i++) {
        const double a = 360.0 * i / shots;
        sprintf_s(b, "<g transform=\"rotate(%.3f)\"><line y1=\"-85\" y2=\"-%d\" stroke=\"#000\" stroke-width=\".5\"/>"
                     "<text y=\"-68\" font-size=\"6\" font-family=\"sans-serif\" text-anchor=\"middle\">%d</text></g>\n", a, i ? 76 : 40, i + 1);
        s += b;
    }
    return s + "<text y=\"14\" font-size=\"4.5\" font-family=\"sans-serif\" text-anchor=\"middle\">Turn one mark per shot, always the same way</text></svg>\n";
}

// ---- Controls ----

HWND add(const wchar_t* cls, const std::wstring& text, DWORD style, double x, double y, double w, double h, int id, int page, HFONT font = nullptr) {
    const RECT r = rc(kPanelX + x, y, w, h);
    HWND c = CreateWindowExW(0, cls, text.c_str(), WS_CHILD | WS_VISIBLE | style, r.left, r.top, r.right - r.left, r.bottom - r.top, g.wnd,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g.inst, nullptr);
    SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font ? font : g.font), TRUE);
    if (page >= 0) g.pageControls[page].push_back(c);
    return c;
}
HWND label(const std::wstring& t, double x, double y, double w, int page, HFONT font = nullptr, double h = 18) {
    return add(L"STATIC", t, SS_LEFT, x, y, w, h, kLabel, page, font);
}
HWND combo(double x, double y, double w, int id, int page) {
    return add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, x, y, w, 320, id, page);
}
HWND button(const std::wstring& t, double x, double y, double w, double h, int id, int page) {
    return add(L"BUTTON", t, BS_PUSHBUTTON | WS_TABSTOP, x, y, w, h, id, page);
}
HWND check(const std::wstring& t, double x, double y, double w, int id, int page) {
    return add(L"BUTTON", t, BS_AUTOCHECKBOX | WS_TABSTOP, x, y, w, 20, id, page);
}
HWND slider(double x, double y, double w, int id, int page, int lo, int hi) {
    HWND c = add(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, x, y, w, 24, id, page);
    SendMessageW(c, TBM_SETRANGE, TRUE, MAKELPARAM(lo, hi));
    return c;
}
HWND item(int id) { return GetDlgItem(g.wnd, id); }
void fill(int id, const std::vector<std::wstring>& items, int sel) {
    HWND c = item(id);
    SendMessageW(c, CB_RESETCONTENT, 0, 0);
    for (const auto& i : items) SendMessageW(c, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(i.c_str()));
    SendMessageW(c, CB_SETCURSEL, static_cast<WPARAM>(sel), 0);
}
int chosen(int id) { return static_cast<int>(SendMessageW(item(id), CB_GETCURSEL, 0, 0)); }
bool checked(int id) { return SendMessageW(item(id), BM_GETCHECK, 0, 0) == BST_CHECKED; }
void setCheck(int id, bool on) { SendMessageW(item(id), BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0); }
int pos(int id) { return static_cast<int>(SendMessageW(item(id), TBM_GETPOS, 0, 0)); }
void setPos(int id, int v) { SendMessageW(item(id), TBM_SETPOS, TRUE, v); }

std::vector<std::wstring> numbers(int lo, int hi) {
    std::vector<std::wstring> v;
    for (int i = lo; i <= hi; i++) v.push_back(std::to_wstring(i));
    return v;
}

const std::vector<std::wstring>& ccNames() {
    static const std::vector<std::wstring> names = [] {
        std::vector<std::wstring> v = {L"Off", L"Pitch bend"};
        for (int i = 0; i < 128; i++) {
            const wchar_t* n = L"";
            switch (i) {
                case 1: n = L" Modulation"; break;
                case 2: n = L" Breath"; break;
                case 5: n = L" Glide time"; break;
                case 7: n = L" Volume"; break;
                case 10: n = L" Pan"; break;
                case 11: n = L" Expression"; break;
                case 64: n = L" Sustain"; break;
                case 71: n = L" Resonance"; break;
                case 72: n = L" Release"; break;
                case 73: n = L" Attack"; break;
                case 74: n = L" Cutoff"; break;
                case 91: n = L" Reverb"; break;
                case 93: n = L" Chorus"; break;
            }
            v.push_back(L"CC " + std::to_wstring(i) + n);
        }
        return v;
    }();
    return names;
}
int ccToIndex(int cc) { return cc == kOff ? 0 : cc == kPitchBend ? 1 : cc + 2; }
int indexToCc(int i) { return i <= 0 ? kOff : i == 1 ? kPitchBend : i - 2; }

constexpr double kCcTop = 354, kCcStep = 21;
double ccRowY(int role, int axis) { return kCcTop + (role ? 8 : 0) + (role * kAxes + axis) * kCcStep + (role ? 18 : 0); }

void refreshOutputs() {
    std::string all;
    const auto list = MidiOut::list();
    for (const auto& o : list) all += o + "\n";
    if (all == g.outputs) return;
    g.outputs = all;
    std::vector<std::wstring> names;
    int sel = 0;
    for (size_t i = 0; i < list.size(); i++) {
        names.push_back(i == 0 ? L"LeapMIDI (virtual port for your DAW)" : wide(list[i]));
        if (list[i] == g.settings.output) sel = static_cast<int>(i);
    }
    fill(kOutput, names, sel);
}

void refreshInstallButton() {
    g.port = driver::state();
    const wchar_t* t[] = {L"Install port", L"Repair port", L"Update port", L"Remove port"};
    SetWindowTextW(item(kInstall), t[static_cast<int>(g.port)]);
}

void refreshModeHelp() {
    SetWindowTextW(g.help, wide(kModeHelp[static_cast<int>(g.settings.mode)]).c_str());
    const bool notes = g.settings.mode != Mode::Controllers && g.settings.mode != Mode::Drums;
    for (int id : {kKey, kScale, kOctave}) EnableWindow(item(id), notes);
    EnableWindow(item(kOctaves), g.settings.mode == Mode::Synth);
    EnableWindow(item(kBpm), g.settings.mode == Mode::Arp);
}

void createControls() {
    add(L"BUTTON", L"Play music", BS_AUTORADIOBUTTON | BS_PUSHLIKE | WS_GROUP | WS_TABSTOP, 0, 10, 196, 30, kPagePlay, -1, g.bold);
    add(L"BUTTON", L"3D scanner", BS_AUTORADIOBUTTON | BS_PUSHLIKE, 204, 10, 196, 30, kPageScan, -1, g.bold);

    const int P = 0, C = 1;
    label(L"Send MIDI to", 0, 54, 80, P);
    combo(84, 50, 216, kOutput, P);
    button(L"Install port", 306, 49, 94, 25, kInstall, P);
    label(L"Instrument", 0, 84, 80, P);
    combo(84, 80, 216, kMode, P);
    check(L"Two hands", 310, 82, 90, kTwoHands, P);
    g.help = label(L"", 84, 108, 316, P, g.fine, 32);
    label(L"Key", 0, 146, 80, P);
    combo(84, 142, 60, kKey, P);
    combo(150, 142, 150, kScale, P);
    label(L"Lowest octave", 0, 174, 84, P);
    combo(84, 170, 60, kOctave, P);
    label(L"Octaves", 154, 174, 50, P);
    combo(206, 170, 50, kOctaves, P);
    label(L"MIDI channel", 268, 174, 76, P);
    combo(348, 170, 52, kChannel, P);
    label(L"Tempo", 0, 202, 80, P);
    slider(78, 199, 130, kBpm, P, 50, 200);
    label(L"Hand opening", 212, 202, 80, P);
    slider(292, 199, 112, kGrip, P, 15, 85);
    label(L"Smoothing", 0, 228, 80, P);
    slider(78, 225, 130, kSmooth, P, 0, 100);
    label(L"Brightness", 212, 228, 80, P);
    slider(292, 225, 112, kExposure, P, 100, 2000);
    check(L"Auto brightness", 0, 254, 118, kAutoExposure, P);
    check(L"Sunny room", 122, 254, 92, kBright, P);
    check(L"Flip left-right", 214, 254, 96, kFlipX, P);
    check(L"Flip depth", 316, 254, 86, kFlipZ, P);
    button(L"Learn the empty background again (hands away)", 0, 280, 400, 25, kRelearn, P);

    label(L"Playing hand", 0, 326, 120, P, g.bold);
    label(L"Sends", 212, 330, 60, P, g.fine);
    label(L"Other hand", 0, ccRowY(1, 0) - 20, 200, P, g.bold);
    for (int r = 0; r < 2; r++)
        for (int a = 0; a < kAxes; a++) {
            const double y = ccRowY(r, a);
            label(wide(kAxisNames[a]), 0, y + 3, 84, P, g.fine);
            combo(210, y - 1, 128, kCc + r * kAxes + a, P);
            button(L"Learn", 344, y - 1, 56, 21, kLearn + r * kAxes + a, P);
        }

    label(L"Stand the Leap on its long edge, facing a turntable about 15 cm away in front of a plain, distant background. "
          L"Objects of 3 to 12 cm with a matt, patterned surface work best; dust shiny or plain ones with flour or chalk.",
          0, 50, 400, C, g.fine, 48);
    label(L"1", 0, 110, 14, C, g.bold);
    button(L"Store the empty scene", 18, 104, 218, 28, kScanEmpty, C);
    button(L"Print a turning dial", 244, 104, 156, 28, kScanDial, C);
    label(L"2", 0, 148, 14, C, g.bold);
    button(L"Take a shot, then turn", 18, 142, 218, 28, kScanShot, C);
    label(L"Shots per turn", 248, 148, 90, C);
    combo(344, 144, 56, kScanShots, C);
    add(L"BUTTON", L"Shoot automatically every", BS_AUTOCHECKBOX | BS_PUSHLIKE | WS_TABSTOP, 18, 176, 218, 28, kScanTimer, C);
    combo(244, 178, 156, kScanEvery, C);
    label(L"3", 0, 216, 14, C, g.bold);
    button(L"Build model", 18, 210, 218, 28, kScanBuild, C);
    button(L"Start over", 244, 210, 156, 28, kScanReset, C);
    label(L"4", 0, 250, 14, C, g.bold);
    button(L"Save STL (3D printing)...", 18, 244, 218, 28, kScanStl, C);
    button(L"Save PLY...", 244, 244, 156, 28, kScanPly, C);
    g.scanText = label(L"", 0, 286, 400, C, g.bold, 58);
    label(L"Quick test without a turntable:", 0, 356, 190, C);
    button(L"Scan one side", 244, 350, 156, 28, kScanRelief, C);

    label(L"Nearest distance", 0, 398, 116, C);
    slider(118, 395, 230, kScanNear, C, 60, 200);
    label(L"Furthest distance", 0, 424, 116, C);
    slider(118, 421, 230, kScanFar, C, 120, 400);
    label(L"Ignore top", 0, 450, 116, C);
    slider(118, 447, 230, kScanTop, C, 0, 60);
    label(L"Ignore bottom", 0, 476, 116, C);
    slider(118, 473, 230, kScanBottom, C, 0, 60);
    label(L"Brightness", 0, 502, 116, C);
    slider(118, 499, 230, kScanExposure, C, 100, 6000);
    check(L"The Leap stands upside down (turn the picture upright)", 0, 530, 380, kScanFlip, C);
    for (int i = 0; i < 5; i++) add(L"STATIC", L"", SS_RIGHT, 348, 398 + 26 * i, 52, 18, kLabel + 1 + i, C, g.fine);

    label(L"Input", 0, 614, 40, -1);
    add(L"BUTTON", L"Leap", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, 44, 612, 56, 20, kSrcLeap, -1);
    add(L"BUTTON", L"Demo", BS_AUTORADIOBUTTON, 104, 612, 60, 20, kSrcDemo, -1);
    add(L"BUTTON", L"Mouse", BS_AUTORADIOBUTTON, 168, 612, 64, 20, kSrcMouse, -1);
    button(L"Problem? Make a report", 244, 608, 156, 26, kReport, -1);
    g.status = label(L"", 0, 642, 400, -1, nullptr, 66);
    g.midi = label(L"", 0, 712, 400, -1, g.fine, 18);

    std::vector<std::wstring> v;
    for (int i = 0; i < static_cast<int>(Mode::Count); i++) v.push_back(wide(kModeNames[i]));
    fill(kMode, v, static_cast<int>(g.settings.mode));
    v.clear();
    for (int i = 0; i < 12; i++) v.push_back(wide(kNoteNames[i]));
    fill(kKey, v, g.settings.key);
    v.clear();
    for (const auto& s : kScales) v.push_back(wide(s.name));
    fill(kScale, v, g.settings.scale);
    fill(kOctave, numbers(0, 7), g.settings.octave);
    fill(kOctaves, numbers(1, 4), g.settings.octaves - 1);
    fill(kChannel, numbers(1, 16), g.settings.channel - 1);
    setPos(kBpm, g.settings.bpm);
    setPos(kGrip, g.settings.grip);
    setPos(kSmooth, static_cast<int>(std::lround(g.settings.tracker.smoothing * 100)));
    setPos(kExposure, g.settings.exposure);
    setCheck(kTwoHands, g.settings.twoHands);
    setCheck(kAutoExposure, g.settings.autoExposure);
    setCheck(kBright, g.settings.tracker.alternateLeds);
    setCheck(kFlipX, g.settings.tracker.flipX);
    setCheck(kFlipZ, g.settings.tracker.flipZ);
    for (int r = 0; r < 2; r++)
        for (int a = 0; a < kAxes; a++) fill(kCc + r * kAxes + a, ccNames(), ccToIndex(g.settings.cc[r][a]));
    fill(kScanShots, {L"12", L"18", L"24", L"36"}, 2);
    fill(kScanEvery, {L"3 seconds", L"5 seconds", L"8 seconds", L"12 seconds"}, 1);
    setPos(kScanNear, static_cast<int>(g.scan.range.nearMm));
    setPos(kScanFar, static_cast<int>(g.scan.range.farMm));
    setPos(kScanExposure, g.scan.exposure);
    refreshOutputs();
    refreshInstallButton();
    refreshModeHelp();
}

void showScanValues() {
    const std::wstring t[5] = {std::to_wstring(pos(kScanNear)) + L" mm", std::to_wstring(pos(kScanFar)) + L" mm", std::to_wstring(pos(kScanTop)) + L" %",
                               std::to_wstring(pos(kScanBottom)) + L" %", std::to_wstring(pos(kScanExposure)) + L" \x00B5s"};
    for (int i = 0; i < 5; i++) SetWindowTextW(item(kLabel + 1 + i), t[i].c_str());
}

void setPage(Page p) {
    g.page = p;
    for (int i = 0; i < 2; i++)
        for (HWND c : g.pageControls[i]) ShowWindow(c, i == static_cast<int>(p) ? SW_SHOW : SW_HIDE);
    SendMessageW(item(kPagePlay), BM_SETCHECK, p == Page::Play, 0);
    SendMessageW(item(kPageScan), BM_SETCHECK, p == Page::Scan, 0);
    EnableWindow(item(kSrcMouse), p == Page::Play);
    g.timed = false;
    setCheck(kScanTimer, false);
    g.engine.setPage(p);
    InvalidateRect(g.wnd, nullptr, TRUE);
}

void setSource(Source s) {
    g.engine.setSource(s);
    for (int i = 0; i < 3; i++) setCheck(kSrcLeap + i, i == static_cast<int>(s));
}

// ---- Drawing ----

void text(HDC dc, const std::wstring& s, RECT r, COLORREF c, UINT format, HFONT f = nullptr) {
    SelectObject(dc, f ? f : g.font);
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, s.c_str(), -1, &r, format | DT_NOPREFIX);
}
void box(HDC dc, const RECT& r, COLORREF c) {
    SetDCBrushColor(dc, c);
    FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}
void blit(HDC dc, const std::vector<uint32_t>& px, int w, int h, const RECT& r, bool flipVertical) {
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = flipVertical ? h : -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, nullptr);
    StretchDIBits(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, 0, 0, w, h, px.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
}

const RECT playImage() { return rc(30, 14, 640, 480); }

void drawPlay(HDC dc) {
    const PlayView& v = g.play;
    const RECT im = playImage();
    const double iw = im.right - im.left, ih = im.bottom - im.top;
    const bool mouse = g.engine.source() == Source::Mouse;
    if (v.image.size() == kW * kH && v.mask.size() == kW * kH) {
        std::vector<uint32_t> px(kW * kH);
        for (size_t i = 0; i < px.size(); i++) {
            const uint32_t b = v.image[i];
            uint32_t red = b * 7 / 10, green = b * 8 / 10, blue = b * 9 / 10;
            const int slot = v.mask[i] ? v.mask[i] - 1 : -1;
            if (slot >= 0) red = std::min(255u, 15 + b * 5 / 10), green = std::min(255u, 40 + b * 9 / 10), blue = std::min(255u, 55 + b * 9 / 10);
            px[i] = red << 16 | green << 8 | blue;
        }
        // The camera looks up, so its picture has "away from you" at the bottom: flip it.
        blit(dc, px, kW, kH, im, true);
    } else {
        box(dc, im, RGB(14, 17, 22));
    }

    SelectObject(dc, GetStockObject(NULL_BRUSH));
    for (int i = 0; i < 2; i++) {
        const Hand& h = v.hands[i];
        if (!h.present) continue;
        const COLORREF c = v.role[i] == 1 ? kOrange : kCyan;
        HPEN pen = CreatePen(PS_SOLID, S(2.5), c);
        HGDIOBJ old = SelectObject(dc, pen);
        int cx, cy, r;
        if (mouse) {
            cx = im.left + static_cast<int>((h.x / kReachX + 1) / 2 * iw);
            cy = im.top + static_cast<int>((kHigh - h.y) / (kHigh - kLow) * ih);
            r = S(h.open > 0.5f ? 34 : 18);
        } else {
            cx = im.left + static_cast<int>(h.px * iw / kW);
            cy = im.bottom - static_cast<int>(h.py * ih / kH);
            r = static_cast<int>(h.pr * iw / kW);
            for (size_t k = 0; k + 1 < h.tips.size(); k += 2) {
                const int tx = im.left + static_cast<int>(h.tips[k] * iw / kW), ty = im.bottom - static_cast<int>(h.tips[k + 1] * ih / kH);
                MoveToEx(dc, cx, cy, nullptr);
                LineTo(dc, tx, ty);
                Ellipse(dc, tx - S(5), ty - S(5), tx + S(5), ty + S(5));
            }
        }
        Ellipse(dc, cx - r, cy - r, cx + r, cy + r);
        SelectObject(dc, old);
        DeleteObject(pen);
        wchar_t b[96];
        swprintf_s(b, L"%.0f mm up, %s", static_cast<double>(h.y), h.open * 100 > static_cast<float>(g.settings.grip) ? L"open" : L"closed");
        const RECT tag = {cx - S(62), cy + r + S(5), cx + S(62), cy + r + S(24)};
        box(dc, tag, kBack);
        text(dc, b, tag, c, DT_CENTER | DT_VCENTER | DT_SINGLELINE, g.fine);
    }

    if (g.engine.source() == Source::Leap && !g.engine.leapStreaming()) {
        RECT r = {im.left + S(60), im.top + S(170), im.right - S(60), im.bottom - S(60)};
        text(dc, wide(g.engine.status()) + L"\n\nNo Leap at hand? Choose Demo or Mouse at the lower right to try the instruments.", r, kInk, DT_CENTER | DT_WORDBREAK, g.bold);
    } else if (v.learningBackground) {
            text(dc, L"Learning the background: keep your hands away", {im.left, im.top + S(12), im.right, im.top + S(40)}, kInk, DT_CENTER | DT_SINGLELINE, g.bold);
    }
    if (v.learningCc)
        text(dc, L"Sending only this controller: click Learn / MIDI map in your music program now",
             {im.left, im.bottom - S(34), im.right, im.bottom - S(8)}, kOrange, DT_CENTER | DT_SINGLELINE, g.bold);

    // The notes under the hand.
    const int n = Instrument::zones(g.settings);
    const RECT strip = rc(30, 508, 640, 84);
    if (n == 0) {
        text(dc, L"Controllers only: no notes are played in this mode.", strip, kDim, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        const double w = static_cast<double>(strip.right - strip.left) / n;
        for (int i = 0; i < n; i++) {
            const int x0 = strip.left + static_cast<int>(i * w);
            const RECT c = {x0, strip.top, std::max<LONG>(x0 + 1, strip.left + static_cast<LONG>((i + 1) * w) - S(2)), strip.bottom};
            const bool here = v.active[0] && i == v.zone;
            const bool loud = here && (g.settings.mode == Mode::Drums ? v.sinceHit < 0.12 : !v.sounding.empty());
            box(dc, c, loud ? kCyan : here ? RGB(58, 84, 98) : kCell);
            if (w >= S(24) || Instrument::zoneNote(g.settings, i) % 12 == g.settings.key % 12)
                text(dc, wide(Instrument::zoneName(g.settings, i)), {c.left - S(6), c.top, c.right + S(6), c.bottom}, loud ? kBack : kInk, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP, g.fine);
        }
        if (v.active[0]) {
            const int x = strip.left + static_cast<int>(v.axis[0][kAxisX] * (strip.right - strip.left));
            box(dc, {x - S(1.5), strip.top - S(6), x + S(1.5), strip.bottom + S(6)}, kInk);
        }
    }
    std::wstring now;
    for (int note : v.sounding) now += (now.empty() ? L"Playing " : L"  ") + wide(kNoteNames[note % 12]) + std::to_wstring(note / 12 - 1);
    text(dc, now, rc(30, 604, 640, 30), kCyan, DT_CENTER | DT_VCENTER | DT_SINGLELINE, g.bold);
    text(dc, L"Play 10 to 40 cm above the Leap. If moving right goes left here, tick Flip left-right.",
         rc(30, 640, 640, 40), kDim, DT_CENTER | DT_WORDBREAK, g.fine);
}

void drawMeters(HDC dc) {
    for (int r = 0; r < 2; r++)
        for (int a = 0; a < kAxes; a++) {
            const RECT b = rc(kPanelX + 86, ccRowY(r, a) + 5, 116, 10);
            RECT f = b;
            f.right = f.left + static_cast<int>((b.right - b.left) * g.play.axis[r][a]);
            box(dc, b, RGB(222, 226, 230));
            box(dc, f, !g.play.active[r] ? RGB(185, 192, 199) : r ? RGB(240, 140, 60) : RGB(0, 160, 185));
        }
}

void drawScan(HDC dc) {
    const ScanView& v = g.scanView;
    const RECT im = rc(30, 14, 640, 480);
    if (v.mesh) {
        const int w = im.right - im.left, h = im.bottom - im.top;
        if (g.meshDirty || g.meshSeen != v.meshVersion || g.meshW != w || g.meshH != h) {
            renderMesh(*v.mesh, g.yaw, g.pitch, g.zoom, w, h, g.meshPx);
            g.meshDirty = false, g.meshSeen = v.meshVersion, g.meshW = w, g.meshH = h;
        }
        blit(dc, g.meshPx, w, h, im, false);
        text(dc, L"Drag to turn, wheel to zoom", rc(30, 470, 640, 20), kDim, DT_CENTER | DT_SINGLELINE, g.fine);
    } else if (v.image.size() == static_cast<size_t>(kScanW) * kScanH) {
        std::vector<uint32_t> px(v.image.size());
        for (size_t i = 0; i < px.size(); i++) px[i] = v.image[i] * 0x010101u;
        const int y0 = pos(kScanTop) * kScanH / 100, y1 = kScanH - pos(kScanBottom) * kScanH / 100;
        for (int y = 0; y < kScanH; y++)
            if (y < y0 || y >= y1)
                for (int x = 0; x < kScanW; x++) px[static_cast<size_t>(y) * kScanW + x] = (px[static_cast<size_t>(y) * kScanW + x] >> 2 & 0x3F3F3F) + 0x300808;
        blit(dc, px, kScanW, kScanH, im, false);
        if (v.capturing) text(dc, L"Hold still...", rc(30, 24, 640, 24), kOrange, DT_CENTER | DT_SINGLELINE, g.bold);
    } else {
        box(dc, im, RGB(14, 17, 22));
        RECT r = {im.left + S(60), im.top + S(170), im.right - S(60), im.bottom - S(60)};
        text(dc, wide(g.engine.status()) + L"\n\nNo Leap at hand? Choose Demo at the lower right to try the scanner.", r, kInk, DT_CENTER | DT_WORDBREAK, g.bold);
    }

    // Depth of the last shot, near = warm.
    const RECT dm = rc(30, 506, 200, 150);
    box(dc, dm, RGB(14, 17, 22));
    if (v.depth.size() == static_cast<size_t>(kScanW) * kScanH) {
        int x0 = kScanW, x1 = 0, y0 = kScanH, y1 = 0;  // zoom in on the object
        for (int y = 0; y < kScanH; y++)
            for (int x = 0; x < kScanW; x++)
                if (v.mask[static_cast<size_t>(y) * kScanW + x]) x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
        constexpr int w = 200, h = 150;
        const float step = std::max({0.25f, static_cast<float>(x1 - x0 + 12) / w, static_cast<float>(y1 - y0 + 12) / h});
        std::vector<uint32_t> px(w * h);
        const float lo = g.scan.range.nearMm, hi = g.scan.range.farMm;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                uint32_t c = 0x0E1116;
                const int sx = static_cast<int>(static_cast<float>(x0 + x1) / 2 + static_cast<float>(x - w / 2) * step), sy = static_cast<int>(static_cast<float>(y0 + y1) / 2 + static_cast<float>(y - h / 2) * step);
                if (x1 > x0 && sx >= 0 && sy >= 0 && sx < kScanW && sy < kScanH) {
                    const size_t i = static_cast<size_t>(sy) * kScanW + sx;
                    const float d = v.depth[i];
                    if (d > 0) {
                        const float t = std::min(1.0f, std::max(0.0f, (d - lo) / (hi - lo)));
                        c = static_cast<uint32_t>(255 * (1 - t)) << 16 | static_cast<uint32_t>(90 + 130 * (1 - std::fabs(2 * t - 1))) << 8 | static_cast<uint32_t>(255 * t);
                    } else if (v.mask[i]) {
                        c = 0x5A2030;
                    }
                }
                px[static_cast<size_t>(y) * w + x] = c;
            }
        blit(dc, px, w, h, dm, false);
    }
    text(dc, L"Depth of the last shot (red = near, dark = not found)", rc(30, 660, 210, 40), kDim, DT_WORDBREAK, g.fine);

    // Shots taken around the turn.
    const int cx = S(330), cy = S(581), r = S(58);
    for (int i = 0; i < g.scan.shots; i++) {
        const double a = 2 * 3.14159265 * i / g.scan.shots - 1.5708;
        const int x = cx + static_cast<int>(r * std::cos(a)), y = cy + static_cast<int>(r * std::sin(a));
        box(dc, {x - S(4), y - S(4), x + S(4), y + S(4)}, i < static_cast<int>(v.shotAngles.size()) ? kCyan : RGB(58, 66, 78));
    }
    text(dc, std::to_wstring(v.shotAngles.size()) + L" / " + std::to_wstring(g.scan.shots), {cx - r, cy - S(12), cx + r, cy + S(12)}, kInk, DT_CENTER | DT_VCENTER | DT_SINGLELINE, g.bold);
    text(dc, v.haveBackground ? L"Empty scene stored" : L"Empty scene not stored yet", rc(420, 516, 250, 20), v.haveBackground ? kCyan : kOrange, DT_SINGLELINE);
    if (g.timed) {
        wchar_t b[64];
        swprintf_s(b, L"Next shot in %.0f s", std::max(0.0, std::ceil(g.nextShot - now())));
        text(dc, b, rc(420, 542, 250, 24), kInk, DT_SINGLELINE, g.bold);
    }
    if (v.progress >= 0) {
        text(dc, L"Building the model...", rc(420, 580, 250, 20), kInk, DT_SINGLELINE);
        const RECT b = rc(420, 604, 250, 10);
        RECT f = b;
        f.right = f.left + static_cast<int>((b.right - b.left) * v.progress);
        box(dc, b, kCell);
        box(dc, f, kCyan);
    }
}

void paint() {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(g.wnd, &ps);
    const RECT canvas = rc(0, 0, kCanvasW, kClientH);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, canvas.right, canvas.bottom);
    HGDIOBJ oldBmp = SelectObject(mem, bmp), oldFont = GetCurrentObject(mem, OBJ_FONT);
    box(mem, canvas, kBack);
    if (g.page == Page::Play) drawPlay(mem);
    else drawScan(mem);
    BitBlt(dc, 0, 0, canvas.right, canvas.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldFont);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    if (g.page == Page::Play) drawMeters(dc);
    EndPaint(g.wnd, &ps);
}

// ---- Behaviour ----

void setText(HWND w, const std::wstring& s) {  // only when changed, to avoid flicker
    wchar_t old[512] = L"";
    GetWindowTextW(w, old, 512);
    if (s != old) SetWindowTextW(w, s.c_str());
}

void tick() {
    if (g.quitAt > 0 && now() > g.quitAt) {
        PostMessageW(g.wnd, WM_CLOSE, 0, 0);
        return;
    }
    if (g.page == Page::Play) {
        g.engine.view(g.play);
        POINT p;
        GetCursorPos(&p);
        ScreenToClient(g.wnd, &p);
        const RECT im = playImage();
        const float x = static_cast<float>(p.x - im.left) / static_cast<float>(im.right - im.left), y = static_cast<float>(p.y - im.top) / static_cast<float>(im.bottom - im.top);
        g.engine.setMouse(x, y, g.wheel, g.mouseDown, GetForegroundWindow() == g.wnd && x >= 0 && x <= 1 && y >= 0 && y <= 1);
        const RECT meters = rc(kPanelX + 86, kCcTop, 116, ccRowY(1, kAxes - 1) + kCcStep - kCcTop);
        InvalidateRect(g.wnd, &meters, FALSE);
    } else {
        g.engine.view(g.scanView);
        const bool busy = g.scanView.progress >= 0;
        setText(g.scanText, wide(g.scanView.message.empty() ? "Start with step 1." : g.scanView.message));
        const int have = static_cast<int>(g.scanView.shotAngles.size());
        const auto enable = [](int id, bool on) { if (IsWindowEnabled(item(id)) != static_cast<BOOL>(on)) EnableWindow(item(id), on); };
        enable(kScanBuild, !busy && have >= 6);
        enable(kScanShot, !busy && have < g.scan.shots);
        enable(kScanRelief, !busy);
        enable(kScanShots, !busy && !have);
        enable(kScanStl, !busy && g.scanView.mesh);
        enable(kScanPly, !busy && g.scanView.mesh);
        if (g.timed && have >= g.scan.shots) {
            g.timed = false;
            setCheck(kScanTimer, false);
            g.engine.scan(Engine::ScanCommand::Build);
        }
        if (g.timed && now() >= g.nextShot && !g.scanView.capturing) {
            static const int seconds[] = {3, 5, 8, 12};
            g.engine.scan(Engine::ScanCommand::Shot);
            g.nextShot = now() + (g.every > 0 ? g.every : seconds[std::max(0, chosen(kScanEvery))]);
        }
    }
    setText(g.status, wide(g.engine.status()));
    std::wstring midi = wide(g.engine.midiStatus());
    if (g.settings.output == kVirtualPort && g.port == driver::State::NotInstalled) midi = L"Press Install port so that music programs can see LeapMIDI.";
    if (g.settings.output == kVirtualPort && g.port == driver::State::Removed) midi = L"Windows dropped the LeapMIDI port from its list. Press Repair port.";
    setText(g.midi, g.page == Page::Play ? midi : L"");
    const RECT canvas = rc(0, 0, kCanvasW, kClientH);
    InvalidateRect(g.wnd, &canvas, FALSE);
}

void saveMesh(bool stl) {
    const auto mesh = g.scanView.mesh;
    if (!mesh) return;
    wchar_t path[MAX_PATH] = L"scan";
    OPENFILENAMEW o{};
    o.lStructSize = sizeof o;
    o.hwndOwner = g.wnd;
    o.lpstrFilter = stl ? L"STL model\0*.stl\0" : L"PLY model\0*.ply\0";
    o.lpstrDefExt = stl ? L"stl" : L"ply";
    o.lpstrFile = path;
    o.nMaxFile = MAX_PATH;
    o.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&o)) return;
    if (!writeFile(path, stl ? toStl(*mesh) : toPly(*mesh))) MessageBoxW(g.wnd, L"The file could not be written.", L"LeapMIDI", MB_ICONERROR);
}

void installClicked() {
    const bool remove = driver::state() == driver::State::Ready;
    if (remove && MessageBoxW(g.wnd, L"Remove the LeapMIDI virtual port from Windows?", L"LeapMIDI", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    const bool ok = driver::runElevated(!remove, g.wnd);
    refreshInstallButton();
    if (ok && !remove)
        MessageBoxW(g.wnd, L"The virtual port is installed.\n\nRestart your music program, then choose \"LeapMIDI\" as a MIDI input there.", L"LeapMIDI", MB_ICONINFORMATION);
}

void command(int id, int code) {
    Settings& s = g.settings;
    if (id == kPagePlay || id == kPageScan) return setPage(id == kPagePlay ? Page::Play : Page::Scan);
    if (id >= kSrcLeap && id <= kSrcMouse) return setSource(static_cast<Source>(id - kSrcLeap));
    if (id >= kLearn && id < kLearn + 2 * kAxes) {
        const int k = id - kLearn;
        if (s.cc[k / kAxes][k % kAxes] == kOff) MessageBoxW(g.wnd, L"Choose what this movement should send first.", L"LeapMIDI", MB_ICONINFORMATION);
        else g.engine.learnController(k / kAxes, k % kAxes);
        return;
    }
    using C = Engine::ScanCommand;
    switch (id) {
        case kReport: {
            const std::wstring path = dataDir() + L"\\report.txt";
            if (writeFile(path, report())) ShellExecuteW(g.wnd, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return;
        }
        case kInstall: return installClicked();
        case kRelearn: return g.engine.relearnBackground();
        case kScanEmpty: return g.engine.scan(C::Background);
        case kScanShot: return g.engine.scan(C::Shot);
        case kScanBuild: return g.engine.scan(C::Build);
        case kScanRelief: return g.engine.scan(C::Relief);
        case kScanReset: return g.engine.scan(C::Reset);
        case kScanStl: return saveMesh(true);
        case kScanPly: return saveMesh(false);
        case kScanTimer:
            g.timed = checked(kScanTimer);
            g.nextShot = now() + 3;
            return;
        case kScanDial: {
            const std::wstring path = dataDir() + L"\\turning-dial.svg";
            if (writeFile(path, dialSvg(g.scan.shots))) ShellExecuteW(g.wnd, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return;
        }
        default: break;
    }
    if (code != CBN_SELCHANGE && code != BN_CLICKED) return;
    if (id >= kCc && id < kCc + 2 * kAxes) s.cc[(id - kCc) / kAxes][(id - kCc) % kAxes] = indexToCc(chosen(id));
    switch (id) {
        case kOutput: {
            const auto list = MidiOut::list();
            const size_t i = static_cast<size_t>(std::max(0, chosen(kOutput)));
            if (i < list.size()) s.output = list[i];
            break;
        }
        case kMode: s.mode = static_cast<Mode>(chosen(id)); refreshModeHelp(); break;
        case kKey: s.key = chosen(id); break;
        case kScale: s.scale = chosen(id); break;
        case kOctave: s.octave = chosen(id); break;
        case kOctaves: s.octaves = chosen(id) + 1; break;
        case kChannel: s.channel = chosen(id) + 1; break;
        case kTwoHands: s.twoHands = checked(id); break;
        case kAutoExposure: s.autoExposure = checked(id); break;
        case kBright: s.tracker.alternateLeds = checked(id); g.engine.relearnBackground(); break;
        case kFlipX: s.tracker.flipX = checked(id); break;
        case kFlipZ: s.tracker.flipZ = checked(id); break;
        case kScanShots: { static const int n[] = {12, 18, 24, 36}; g.scan.shots = n[std::max(0, chosen(id))]; break; }
        case kScanFlip: g.scan.upsideDown = checked(id); g.engine.scan(C::Reset); break;
        default: break;
    }
    applySettings();
}

void sliders() {
    Settings& s = g.settings;
    s.bpm = pos(kBpm);
    s.grip = pos(kGrip);
    s.tracker.smoothing = static_cast<float>(pos(kSmooth)) / 100;
    s.exposure = pos(kExposure);
    g.scan.range.nearMm = static_cast<float>(pos(kScanNear));
    g.scan.range.farMm = static_cast<float>(std::max(pos(kScanFar), pos(kScanNear) + 40));
    g.scan.range.cropTop = static_cast<float>(pos(kScanTop)) / 100;
    g.scan.range.cropBottom = static_cast<float>(pos(kScanBottom)) / 100;
    g.scan.exposure = pos(kScanExposure);
    showScanValues();
    applySettings();
}

LRESULT CALLBACK wndProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_COMMAND: command(LOWORD(wp), HIWORD(wp)); return 0;
        case WM_HSCROLL: sliders(); return 0;
        case WM_TIMER:
            tick();
            return 0;
        case WM_ERASEBKGND: {
            RECT r;
            GetClientRect(w, &r);
            r.left = S(kCanvasW);
            FillRect(reinterpret_cast<HDC>(wp), &r, GetSysColorBrush(COLOR_WINDOW));
            return 1;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
            SetBkColor(reinterpret_cast<HDC>(wp), GetSysColor(COLOR_WINDOW));
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
        case WM_PAINT: paint(); return 0;
        case WM_LBUTTONDOWN:
            if (GET_X_LPARAM(lp) < S(kCanvasW)) {
                SetFocus(w);
                SetCapture(w);
                g.mouseDown = g.dragging = true;
                g.drag = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            }
            return 0;
        case WM_MOUSEMOVE:
            if (g.dragging && g.page == Page::Scan) {
                g.yaw += static_cast<float>(GET_X_LPARAM(lp) - g.drag.x) * 0.5f;
                g.pitch = std::max(-90.0f, std::min(90.0f, g.pitch + static_cast<float>(GET_Y_LPARAM(lp) - g.drag.y) * 0.5f));
                g.drag = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                g.meshDirty = true;
            }
            return 0;
        case WM_LBUTTONUP: ReleaseCapture(); return 0;
        case WM_CAPTURECHANGED: g.mouseDown = g.dragging = false; return 0;
        case WM_MOUSEWHEEL: {
            const float d = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA;
            g.wheel = std::max(-kReachZ, std::min(kReachZ, g.wheel + 12 * d));
            g.zoom = std::max(0.3f, std::min(6.0f, g.zoom * std::pow(1.12f, d)));
            g.meshDirty = true;
            return 0;
        }
        case WM_DEVICECHANGE:
            if (g.help) refreshOutputs();
            return TRUE;
        case WM_CLOSE:
            KillTimer(w, 1);
            writeFile(settingsPath(), g.settings.toIni());
            g.engine.stop();
            DestroyWindow(w);
            return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
        default: return DefWindowProcW(w, m, wp, lp);
    }
}

int driverCommand(bool install, bool quiet) {
    const std::wstring e = install ? driver::installElevated() : driver::uninstallElevated();
    if (!e.empty() && !quiet) MessageBoxW(nullptr, e.c_str(), L"LeapMIDI", MB_ICONERROR);
    return e.empty() ? 0 : 1;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> args(argv + 1, argv + argc);
    LocalFree(argv);
    const auto has = [&](const wchar_t* a) { return std::find(args.begin(), args.end(), a) != args.end(); };
    const auto value = [&](const wchar_t* a, int def) {
        const auto i = std::find(args.begin(), args.end(), a);
        return i != args.end() && i + 1 != args.end() ? _wtoi((i + 1)->c_str()) : def;
    };
    if (has(L"--install-driver")) return driverCommand(true, has(L"--quiet"));
    if (has(L"--uninstall-driver")) return driverCommand(false, has(L"--quiet"));

    HANDLE single = CreateMutexW(nullptr, FALSE, L"Local\\LeapMIDI.App");
    if (single && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = FindWindowW(L"LeapMidiWindow", nullptr)) {
            ShowWindow(other, SW_RESTORE);
            SetForegroundWindow(other);
        }
        return 0;
    }

    g.inst = inst;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX ic{sizeof ic, ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&ic);
    applog::add("LeapMIDI " LEAPMIDI_VERSION " started");
    g.settings.fromIni(readFile(settingsPath()));
    const int mode = value(L"--mode", -1);
    if (mode >= 0 && mode < static_cast<int>(Mode::Count)) g.settings.mode = static_cast<Mode>(mode);

    // Follow the display's scaling, but always fit the screen.
    HDC screen = GetDC(nullptr);
    g.scale = GetDeviceCaps(screen, LOGPIXELSX) / 96.0;
    ReleaseDC(nullptr, screen);
    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    g.scale = std::max(0.7, std::min({g.scale, (work.right - work.left) / (kClientW + 20.0), (work.bottom - work.top) / (kClientH + 42.0)}));
    const auto font = [](double px, int weight) {
        return CreateFontW(-S(px), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    };
    g.font = font(12, FW_NORMAL);
    g.bold = font(13, FW_SEMIBOLD);
    g.fine = font(11, FW_NORMAL);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"LeapMidiWindow";
    RegisterClassExW(&wc);
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT r = {0, 0, S(kClientW), S(kClientH)};
    AdjustWindowRect(&r, style, FALSE);
    const int w = r.right - r.left, h = r.bottom - r.top;
    g.wnd = CreateWindowExW(0, wc.lpszClassName, L"LeapMIDI", style, std::max(work.left, (work.left + work.right - w) / 2), std::max(work.top, (work.top + work.bottom - h) / 2), w, h,
                            nullptr, nullptr, inst, nullptr);
    if (!g.wnd) return 1;
    createControls();
    showScanValues();
    applySettings();
    setPage(has(L"--scan") ? Page::Scan : Page::Play);
    setSource(has(L"--demo") ? Source::Demo : has(L"--mouse") ? Source::Mouse : Source::Leap);
    const int seconds = value(L"--seconds", 0);
    if (seconds > 0) g.quitAt = now() + seconds;
    if (has(L"--auto-scan")) {  // for unattended testing: background, a full turn, build
        g.engine.scan(Engine::ScanCommand::Background);
        g.timed = true;
        g.nextShot = now() + 3;
        g.every = 0.1;
    }
    g.engine.start();
    ShowWindow(g.wnd, show);
    SetTimer(g.wnd, 1, 30, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (IsDialogMessageW(g.wnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    return 0;
}
