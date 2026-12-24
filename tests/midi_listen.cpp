// Uses the LeapMIDI port the way a music program does: through midiIn* in winmm.
//   midi_listen --selftest       publish messages ourselves, check order and latency
//   midi_listen --expect SECS    listen to LeapMIDI.exe, require real notes and CCs
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <vector>

#include "../src/shared/midi_ipc.h"

static CRITICAL_SECTION g_cs;
struct Rx {
    DWORD msg;
    LONGLONG qpc;
};
static std::vector<Rx> g_rx;
static int g_long = 0;

static void CALLBACK onMidi(HMIDIIN, UINT msg, DWORD_PTR, DWORD_PTR p1, DWORD_PTR) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    EnterCriticalSection(&g_cs);
    if (msg == MIM_DATA) g_rx.push_back({static_cast<DWORD>(p1), t.QuadPart});
    if (msg == MIM_LONGDATA) g_long++;
    LeaveCriticalSection(&g_cs);
}

static size_t count() {
    EnterCriticalSection(&g_cs);
    const size_t n = g_rx.size();
    LeaveCriticalSection(&g_cs);
    return n;
}

#define CHECK(c)                                          \
    do {                                                  \
        if (!(c)) {                                       \
            printf("FAILED line %d: %s\n", __LINE__, #c); \
            return 1;                                     \
        }                                                 \
    } while (0)

static int selftest() {
    leapipc::Channel ch;
    CHECK(ch.open());
    Sleep(100);
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    std::vector<LONGLONG> sent;
    const int kBatches = 1000, kPer = 5;
    for (int b = 0; b < kBatches; b++) {
        uint32_t m[kPer];
        for (int i = 0; i < kPer; i++) {
            const int n = b * kPer + i;
            m[i] = 0xB0u | static_cast<uint32_t>((n & 0x7F) << 8) | static_cast<uint32_t>(((n >> 7) & 0x7F) << 16);
        }
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        for (int i = 0; i < kPer; i++) sent.push_back(t.QuadPart);
        ch.publish(m, kPer);
        if (b % 4 == 0) Sleep(1);
    }
    for (int i = 0; i < 200 && count() < sent.size(); i++) Sleep(10);
    Sleep(50);
    printf("sent %zu, received %zu\n", sent.size(), count());
    CHECK(count() == sent.size());
    std::vector<double> ms;
    for (size_t n = 0; n < sent.size(); n++) {
        CHECK(g_rx[n].msg == (0xB0u | ((n & 0x7F) << 8) | (((n >> 7) & 0x7F) << 16)));
        ms.push_back(1000.0 * static_cast<double>(g_rx[n].qpc - sent[n]) / static_cast<double>(freq.QuadPart));
    }
    std::sort(ms.begin(), ms.end());
    printf("latency ms: median %.3f  99%% %.3f  max %.3f\n", ms[ms.size() / 2], ms[ms.size() * 99 / 100], ms.back());
    return 0;
}

static int expect(int secs) {
    Sleep(static_cast<DWORD>(secs) * 1000);
    int on = 0, off = 0, cc = 0, other = 0, bad = 0;
    int held[16][128] = {};
    EnterCriticalSection(&g_cs);
    for (const Rx& r : g_rx) {
        const int st = r.msg & 0xF0, c = r.msg & 0x0F, d1 = (r.msg >> 8) & 0xFF, d2 = (r.msg >> 16) & 0xFF;
        if (d1 > 127 || d2 > 127) { bad++; continue; }
        if (st == 0x90 && d2) { on++; held[c][d1]++; }
        else if (st == 0x80 || st == 0x90) { off++; held[c][d1] = 0; }
        else if (st == 0xB0) cc++;
        else other++;
    }
    LeaveCriticalSection(&g_cs);
    printf("note-on %d, note-off %d, CC %d, other %d, malformed %d\n", on, off, cc, other, bad);
    CHECK(on >= 3);
    CHECK(off >= 2);
    CHECK(cc >= 50);
    CHECK(bad == 0);
    return 0;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    InitializeCriticalSection(&g_cs);
    const UINT n = midiInGetNumDevs();
    printf("%d-bit client, %u MIDI input(s):\n", static_cast<int>(sizeof(void*) * 8), n);
    UINT dev = UINT_MAX;
    for (UINT i = 0; i < n; i++) {
        MIDIINCAPSW w{};
        MIDIINCAPSA a{};
        midiInGetDevCapsW(i, &w, sizeof w);
        midiInGetDevCapsA(i, &a, sizeof a);
        printf("  [%u] \"%ls\" / \"%s\"\n", i, w.szPname, a.szPname);
        if (!lstrcmpW(w.szPname, L"LeapMIDI")) dev = i;
    }
    CHECK(dev != UINT_MAX);

    // Open and close twice, with a sysex buffer queued as most DAWs do.
    int result = 1;
    for (int round = 0; round < 2; round++) {
        HMIDIIN in = nullptr;
        CHECK(midiInOpen(&in, dev, reinterpret_cast<DWORD_PTR>(onMidi), 0, CALLBACK_FUNCTION) == MMSYSERR_NOERROR);
        char buf[256];
        MIDIHDR h{};
        h.lpData = buf;
        h.dwBufferLength = sizeof buf;
        CHECK(midiInPrepareHeader(in, &h, sizeof h) == MMSYSERR_NOERROR);
        CHECK(midiInAddBuffer(in, &h, sizeof h) == MMSYSERR_NOERROR);
        CHECK(midiInStart(in) == MMSYSERR_NOERROR);
        if (round == 1) result = argc > 2 ? expect(atoi(argv[2])) : selftest();
        CHECK(midiInStop(in) == MMSYSERR_NOERROR);
        CHECK(midiInReset(in) == MMSYSERR_NOERROR);
        CHECK(h.dwFlags & MHDR_DONE);
        CHECK(midiInUnprepareHeader(in, &h, sizeof h) == MMSYSERR_NOERROR);
        CHECK(midiInClose(in) == MMSYSERR_NOERROR);
    }
    CHECK(g_long == 2);
    printf(result ? "FAILED\n" : "PASSED\n");
    return result;
}
