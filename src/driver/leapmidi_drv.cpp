// leapmidi.dll: a user-mode Windows MIDI input driver.
//
// winmm loads DLLs named by the midi1..midi9 values of
//   HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Drivers32
// into each program that uses MIDI, and talks to them through DriverProc and
// midMessage. No kernel driver, and so no driver signing, is involved. The
// messages come from LeapMIDI.exe through shared memory (see midi_ipc.h).
#include <windows.h>
#include <mmsystem.h>
#include <mmreg.h>
#include <stdlib.h>
#include <string.h>

#include "../shared/midi_ipc.h"

// Driver-side messages, from the DDK header mmddk.h.
enum : UINT {
    kDrvmInit = 100,
    kDrvmExit = 101,
    kMidmGetNumDevs = 53,
    kMidmGetDevCaps = 54,
    kMidmOpen = 55,
    kMidmClose = 56,
    kMidmPrepare = 57,
    kMidmUnprepare = 58,
    kMidmAddBuffer = 59,
    kMidmStart = 60,
    kMidmStop = 61,
    kMidmReset = 62,
    kModmGetNumDevs = 1,
};

namespace {

// What winmm passes (by pointer) in dwParam1 of MIDM_OPEN.
struct OpenDesc {
    HMIDI hMidi;
    DWORD_PTR dwCallback;
    DWORD_PTR dwInstance;
    DWORD_PTR dnDevNode;
    DWORD cIds;
};

struct Port {
    CRITICAL_SECTION cs;
    leapipc::Channel channel;
    HMIDI hMidi = nullptr;
    DWORD_PTR callback = 0;
    DWORD_PTR instance = 0;
    DWORD flags = 0;
    HANDLE thread = nullptr;
    HANDLE stop = nullptr;
    DWORD threadId = 0;
    LARGE_INTEGER t0{};
    MIDIHDR* buffers = nullptr;  // queued sysex buffers; we never fill them

    Port() { InitializeCriticalSection(&cs); }
    ~Port() { DeleteCriticalSection(&cs); }

    void notify(UINT msg, DWORD_PTR p1, DWORD_PTR p2) {
        DriverCallback(callback, HIWORD(flags), reinterpret_cast<HDRVR>(hMidi), msg, instance, p1, p2);
    }

    DWORD elapsedMs() const {
        LARGE_INTEGER now, freq;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&freq);
        return static_cast<DWORD>((now.QuadPart - t0.QuadPart) * 1000 / freq.QuadPart);
    }

    void run() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        leapipc::Ring* ring = channel.ring();
        InterlockedIncrement(&ring->listeners);
        uint32_t tail = static_cast<uint32_t>(ring->head);
        while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
            const uint32_t batch = static_cast<uint32_t>(InterlockedCompareExchange(&ring->batch, 0, 0));
            const uint32_t head = static_cast<uint32_t>(InterlockedCompareExchange(&ring->head, 0, 0));
            if (head - tail > leapipc::kRingSize) tail = head;  // fell too far behind: resync
            while (tail != head) {
                const DWORD m = static_cast<DWORD>(ring->msgs[tail % leapipc::kRingSize]);
                tail++;
                notify(MIM_DATA, m, elapsedMs());
            }
            channel.wait(batch, stop, 10);
        }
        InterlockedDecrement(&ring->listeners);
    }

    static DWORD WINAPI threadMain(void* self) {
        static_cast<Port*>(self)->run();
        return 0;
    }

    void stopThread() {
        if (!thread) return;
        SetEvent(stop);
        // A program may call midiInStop from inside its own MIDI callback.
        if (GetCurrentThreadId() != threadId) WaitForSingleObject(thread, 2000);
        CloseHandle(thread);
        CloseHandle(stop);
        thread = stop = nullptr;
    }

    MMRESULT start() {
        if (thread) return MMSYSERR_NOERROR;
        if (!channel.open()) return MMSYSERR_ERROR;
        QueryPerformanceCounter(&t0);
        stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        thread = CreateThread(nullptr, 0, threadMain, this, 0, &threadId);
        return thread ? MMSYSERR_NOERROR : MMSYSERR_NOMEM;
    }

    MMRESULT addBuffer(MIDIHDR* h) {
        if (!(h->dwFlags & MHDR_PREPARED)) return MIDIERR_UNPREPARED;
        EnterCriticalSection(&cs);
        h->dwFlags = (h->dwFlags & ~static_cast<DWORD>(MHDR_DONE)) | MHDR_INQUEUE;
        h->dwBytesRecorded = 0;
        h->lpNext = nullptr;
        if (!buffers) {
            buffers = h;
        } else {
            MIDIHDR* last = buffers;
            while (last->lpNext) last = last->lpNext;
            last->lpNext = h;
        }
        LeaveCriticalSection(&cs);
        return MMSYSERR_NOERROR;
    }

    void reset() {
        stopThread();
        EnterCriticalSection(&cs);
        MIDIHDR* h = buffers;
        buffers = nullptr;
        LeaveCriticalSection(&cs);
        while (h) {
            MIDIHDR* next = h->lpNext;
            h->lpNext = nullptr;
            h->dwFlags = (h->dwFlags & ~static_cast<DWORD>(MHDR_INQUEUE)) | MHDR_DONE;
            notify(MIM_LONGDATA, reinterpret_cast<DWORD_PTR>(h), elapsedMs());
            h = next;
        }
    }
};

MMRESULT getCaps(void* dst, DWORD_PTR size) {
    MIDIINCAPSW caps{};
    caps.wMid = MM_UNMAPPED;
    caps.wPid = MM_PID_UNMAPPED;
    caps.vDriverVersion = 0x0100;
    lstrcpynW(caps.szPname, L"LeapMIDI", MAXPNAMELEN);
    memcpy(dst, &caps, size < sizeof caps ? size : sizeof caps);
    return MMSYSERR_NOERROR;
}

}  // namespace

extern "C" DWORD APIENTRY midMessage(UINT dev, UINT msg, DWORD_PTR user, DWORD_PTR p1, DWORD_PTR p2) {
    switch (msg) {
        case kDrvmInit:
        case kDrvmExit:
            return MMSYSERR_NOERROR;
        case kMidmGetNumDevs:
            return 1;
        case kMidmGetDevCaps:
            return dev == 0 ? getCaps(reinterpret_cast<void*>(p1), p2) : MMSYSERR_BADDEVICEID;
        case kMidmOpen: {
            if (dev != 0) return MMSYSERR_BADDEVICEID;
            const OpenDesc* d = reinterpret_cast<const OpenDesc*>(p1);
            Port* p = new Port;
            p->hMidi = d->hMidi;
            p->callback = d->dwCallback;
            p->instance = d->dwInstance;
            p->flags = static_cast<DWORD>(p2);
            *reinterpret_cast<DWORD_PTR*>(user) = reinterpret_cast<DWORD_PTR>(p);
            p->notify(MIM_OPEN, 0, 0);
            return MMSYSERR_NOERROR;
        }
        default:
            break;
    }
    Port* p = reinterpret_cast<Port*>(user);
    if (!p) return MMSYSERR_NOTSUPPORTED;
    switch (msg) {
        case kMidmClose:
            if (p->buffers) return MIDIERR_STILLPLAYING;
            p->stopThread();
            p->notify(MIM_CLOSE, 0, 0);
            delete p;
            return MMSYSERR_NOERROR;
        case kMidmStart:
            return p->start();
        case kMidmStop:
            p->stopThread();
            return MMSYSERR_NOERROR;
        case kMidmReset:
            p->reset();
            return MMSYSERR_NOERROR;
        case kMidmAddBuffer:
            return p->addBuffer(reinterpret_cast<MIDIHDR*>(p1));
        default:
            return MMSYSERR_NOTSUPPORTED;  // prepare/unprepare: winmm does the default
    }
}

// Some winmm versions expect the output entry point too; we have no output devices.
extern "C" DWORD APIENTRY modMessage(UINT, UINT msg, DWORD_PTR, DWORD_PTR, DWORD_PTR) {
    if (msg == kDrvmInit || msg == kDrvmExit) return MMSYSERR_NOERROR;
    return msg == kModmGetNumDevs ? 0 : MMSYSERR_NOTSUPPORTED;
}

extern "C" LRESULT APIENTRY DriverProc(DWORD_PTR id, HDRVR drv, UINT msg, LPARAM p1, LPARAM p2) {
    switch (msg) {
        case DRV_LOAD:
        case DRV_FREE:
        case DRV_OPEN:
        case DRV_CLOSE:
        case DRV_ENABLE:
        case DRV_DISABLE:
            return 1;
        case DRV_QUERYCONFIGURE:
            return 0;
        case DRV_INSTALL:
        case DRV_REMOVE:
            return DRVCNF_OK;
        default:
            return DefDriverProc(id, drv, msg, p1, p2);
    }
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(inst);
    return TRUE;
}
