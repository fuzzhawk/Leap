// Shared memory transport between LeapMIDI.exe (one writer) and leapmidi.dll, the
// user-mode MIDI driver that Windows loads into every program that uses MIDI
// (many readers, 32-bit and 64-bit). Layout must stay identical on both.
#pragma once
#include <windows.h>
#include <sddl.h>
#include <stdint.h>

namespace leapipc {

constexpr uint32_t kMagic = 0x494D504Cu;  // "LPMI"
constexpr uint32_t kVersion = 1;
constexpr uint32_t kRingSize = 4096;      // power of two
constexpr wchar_t kMapName[] = L"Local\\LeapMIDI.Ring.v1";
constexpr wchar_t kEventName[] = L"Local\\LeapMIDI.Batch0.v1";  // the 0 is replaced by 0..7
constexpr uint32_t kEvents = 8;           // power of two

struct Ring {
    volatile LONG magic;
    volatile LONG version;
    volatile LONG head;       // total messages published (wraps)
    volatile LONG batch;      // total batches published; modulo kEvents it selects the event
    volatile LONG listeners;  // MIDI inputs currently started (informational)
    LONG reserved[11];
    volatile LONG msgs[kRingSize];  // short MIDI messages, packed as for midiOutShortMsg
};

// Lets normal and "run as administrator" programs in the same login session share it.
struct SharedSecurity {
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, FALSE};
    SharedSecurity() {
        ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;OW)(A;;GA;;;IU)S:(ML;;NW;;;LW)", SDDL_REVISION_1,
            &sa.lpSecurityDescriptor, nullptr);
    }
    ~SharedSecurity() {
        if (sa.lpSecurityDescriptor) LocalFree(sa.lpSecurityDescriptor);
    }
    SECURITY_ATTRIBUTES* get() { return sa.lpSecurityDescriptor ? &sa : nullptr; }
};

class Channel {
public:
    ~Channel() { close(); }

    bool open() {
        if (ring_) return true;
        SharedSecurity sec;
        map_ = CreateFileMappingW(INVALID_HANDLE_VALUE, sec.get(), PAGE_READWRITE, 0, sizeof(Ring), kMapName);
        if (!map_) return false;
        ring_ = static_cast<Ring*>(MapViewOfFile(map_, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(Ring)));
        bool ok = ring_ != nullptr;
        for (uint32_t i = 0; i < kEvents; i++) {
            wchar_t name[32];
            lstrcpynW(name, kEventName, 32);
            name[lstrlenW(name) - 4] = static_cast<wchar_t>(L'0' + i);
            ev_[i] = CreateEventW(sec.get(), TRUE, FALSE, name);
            ok = ok && ev_[i];
        }
        if (!ok) {
            close();
            return false;
        }
        // Fresh mappings are zeroed, which is already a valid empty ring.
        InterlockedCompareExchange(&ring_->version, static_cast<LONG>(kVersion), 0);
        InterlockedCompareExchange(&ring_->magic, static_cast<LONG>(kMagic), 0);
        return true;
    }

    void close() {
        if (ring_) UnmapViewOfFile(ring_);
        if (map_) CloseHandle(map_);
        for (HANDLE& e : ev_) {
            if (e) CloseHandle(e);
            e = nullptr;
        }
        ring_ = nullptr;
        map_ = nullptr;
    }

    Ring* ring() { return ring_; }

    // Writer. Publishes the messages and wakes every reader once.
    void publish(const uint32_t* msgs, uint32_t n) {
        if (!ring_ || !n) return;
        const uint32_t head = static_cast<uint32_t>(ring_->head);
        for (uint32_t i = 0; i < n; i++)
            InterlockedExchange(&ring_->msgs[(head + i) % kRingSize], static_cast<LONG>(msgs[i]));
        InterlockedExchange(&ring_->head, static_cast<LONG>(head + n));
        const uint32_t batch = static_cast<uint32_t>(InterlockedIncrement(&ring_->batch));
        // Each event stays signalled for the next few batches, so a reader that was
        // between its check and its wait still sees it.
        ResetEvent(ev_[(batch + kEvents / 2) % kEvents]);
        SetEvent(ev_[batch % kEvents]);
    }

    // Reader. Waits until a batch after `batch` is published. The timeout is
    // only a safety net for a reader that fell several batches behind.
    void wait(uint32_t batch, HANDLE stop, DWORD timeoutMs) {
        HANDLE h[2] = {stop, ev_[(batch + 1) % kEvents]};
        WaitForMultipleObjects(2, h, FALSE, timeoutMs);
    }

private:
    HANDLE map_ = nullptr;
    HANDLE ev_[kEvents] = {};
    Ring* ring_ = nullptr;
};

}  // namespace leapipc
