// A stand-in for the controller's firmware: a register window behind two camera
// controls, and (when locked, as on firmware 1.7.0) no video until the handshake.
#pragma once
#include <cstring>

#include "../src/core/leap_protocol.h"

struct FakeLeap : leap::Controls {
    uint8_t reg[256] = {};
    int addr = 0, exposure = -1, gain = -1, leds = 0, ledPattern = -1;
    bool locked = true;

    FakeLeap() {
        std::memcpy(reg, "LP123456789", 11);
        reg[0x62] = 1, reg[0x63] = 7;
        uint8_t* c = reg + leap::kCalibrationAddress;
        c[0] = 'C', c[1] = 'A', c[2] = 1;
        const auto put = [c](int at, float v) { std::memcpy(c + at, &v, 4); };
        put(0x08, 40.01f);
        put(0x10, 134.0f), put(0x14, 0.0f), put(0x18, 0.0f);
        put(0x54, 134.0f), put(0x58, 0.0f), put(0x5C, 0.0f);
        uint32_t sum = 0;
        for (int i = 0; i < 152; i += 4) sum += c[i] | c[i + 1] << 8 | c[i + 2] << 16 | static_cast<uint32_t>(c[i + 3]) << 24;
        for (int i = 0; i < 4; i++) c[152 + i] = static_cast<uint8_t>(sum >> (8 * i));
    }
    bool set(leap::Ctl c, int v) override {
        switch (c) {
            case leap::Ctl::RegAddress: addr = v & 255; break;
            case leap::Ctl::RegValue: write(static_cast<uint8_t>(v)); break;
            case leap::Ctl::Exposure: exposure = v; break;
            case leap::Ctl::Gain: gain = v; break;
            case leap::Ctl::LedPattern: ledPattern = v; break;
            case leap::Ctl::Contrast:
                if ((v & 63) >= 2 && (v & 63) <= 4) leds = (leds & ~(1 << ((v & 63) - 2))) | (v >> 6) << ((v & 63) - 2);
                break;
            default: break;
        }
        return true;
    }
    bool get(leap::Ctl c, int& v) override {
        if (c != leap::Ctl::RegValue) return false;
        v = reg[addr];
        return true;
    }
    void sleepMs(int) override {}

private:
    uint8_t expect_[20] = {};
    void write(uint8_t v) {
        reg[addr] = v;
        if (addr == 0x2F) {  // challenge and proof are complete: answer
            uint8_t m[20] = {};
            for (int i = 0; i < 14 && reg[i]; i++) m[i] = reg[i];
            m[14] = 'p', m[15] = 's';
            std::memcpy(m + 16, reg + 0x10, 4);
            leap::sha1(m, 20, expect_);
            const uint32_t proof = (expect_[0] | expect_[1] << 8 | expect_[2] << 16 | static_cast<uint32_t>(expect_[3]) << 24) ^ 0x08423430u;
            const uint32_t got = reg[0x2C] | reg[0x2D] << 8 | reg[0x2E] << 16 | static_cast<uint32_t>(reg[0x2F]) << 24;
            if (proof == got) std::memcpy(reg + 0x14, expect_, 12);
        }
        if (addr == 0x27 && !std::memcmp(reg + 0x20, expect_ + 12, 8)) locked = false;
    }
};
