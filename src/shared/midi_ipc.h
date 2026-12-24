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
constexpr wchar_t kEventName[2][32] = {L"Local\\LeapMIDI.Even.v1", L"Local\\LeapMIDI.Odd.v1"};

struct Ring {
    volatile LONG magic;
    volatile LONG version;
    volatile LONG head;       // total messages published (wraps)
    volatile LONG batch;      // total batches published; its parity selects the event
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
        for (int i = 0; i < 2; i++) ev_[i] = CreateEventW(sec.get(), TRUE, FALSE, kEventName[i]);
        if (!ring_ || !ev_[0] || !ev_[1]) {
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
        ResetEvent(ev_[(batch + 1) & 1]);
        SetEvent(ev_[batch & 1]);
    }

    // Reader. Waits until a batch after `batch` is published. The timeout covers the
    // rare case of two batches landing between the caller's check and this wait.
    void wait(uint32_t batch, HANDLE stop, DWORD timeoutMs) {
        HANDLE h[2] = {stop, ev_[(batch + 1) & 1]};
        WaitForMultipleObjects(2, h, FALSE, timeoutMs);
    }

private:
    HANDLE map_ = nullptr;
    HANDLE ev_[2] = {nullptr, nullptr};
    Ring* ring_ = nullptr;
};

}  // namespace leapipc
