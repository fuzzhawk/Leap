#include "leap_protocol.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace leap {

void sha1(const uint8_t* data, size_t len, uint8_t out[20]) {
    uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    const auto rol = [](uint32_t v, int n) { return (v << n) | (v >> (32 - n)); };
    const size_t total = ((len + 8) / 64 + 1) * 64;  // with padding
    const uint64_t bits = static_cast<uint64_t>(len) * 8;
    const auto byteAt = [&](size_t i) -> uint32_t {
        if (i < len) return data[i];
        if (i == len) return 0x80;
        if (i >= total - 8) return static_cast<uint32_t>(bits >> (8 * (total - 1 - i))) & 0xFF;
        return 0;
    };
    for (size_t block = 0; block < total; block += 64) {
        uint32_t w[80];
        for (int t = 0; t < 16; t++) {
            const size_t i = block + static_cast<size_t>(t) * 4;
            w[t] = byteAt(i) << 24 | byteAt(i + 1) << 16 | byteAt(i + 2) << 8 | byteAt(i + 3);
        }
        for (int t = 16; t < 80; t++) w[t] = rol(w[t - 3] ^ w[t - 8] ^ w[t - 14] ^ w[t - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int t = 0; t < 80; t++) {
            uint32_t f, k;
            if (t < 20) f = (b & c) | (~b & d), k = 0x5A827999u;
            else if (t < 40) f = b ^ c ^ d, k = 0x6ED9EBA1u;
            else if (t < 60) f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDCu;
            else f = b ^ c ^ d, k = 0xCA62C1D6u;
            const uint32_t tmp = rol(a, 5) + f + e + k + w[t];
            e = d; d = c; c = rol(b, 30); b = a; a = tmp;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    for (int i = 0; i < 20; i++) out[i] = static_cast<uint8_t>(h[i / 4] >> (24 - 8 * (i % 4)));
}

namespace {

int readReg(Controls& c, int addr) {
    int v = 0;
    if (!c.set(Ctl::RegAddress, addr)) return -1;
    c.sleepMs(2);
    if (!c.get(Ctl::RegValue, v)) return -1;
    return v & 0xFF;
}

bool writeReg(Controls& c, int addr, int value) {
    if (!c.set(Ctl::RegAddress, addr)) return false;
    c.sleepMs(2);
    return c.set(Ctl::RegValue, value & 0xFF);
}

float f32(const uint8_t* p) {
    const uint32_t u = p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24;
    float f;
    std::memcpy(&f, &u, sizeof f);
    return f;
}

}  // namespace

Handshake unlock(Controls& c, uint32_t random) {
    Handshake r;
    r.version[0] = readReg(c, 0x62);
    r.version[1] = readReg(c, 0x63);

    // Digest of: serial number padded to 14 bytes, "ps", and four bytes we choose.
    uint8_t msg[20] = {};
    for (int i = 0; i < 14; i++) {
        const int b = readReg(c, i);
        if (b < 0) return r;
        if (b == 0) break;
        msg[i] = static_cast<uint8_t>(b);
        r.serialLength++;
    }
    r.registersReadable = true;
    msg[14] = 'p';
    msg[15] = 's';
    random |= 0x8000u;
    for (int i = 0; i < 4; i++) msg[16 + i] = static_cast<uint8_t>(random >> (8 * i));
    uint8_t h[20];
    sha1(msg, sizeof msg, h);

    static const uint8_t mask[4] = {0x30, 0x34, 0x42, 0x08};
    for (int i = 0; i < 4; i++) writeReg(c, 0x10 + i, msg[16 + i]);
    for (int i = 0; i < 4; i++) writeReg(c, 0x2C + i, h[i] ^ mask[i]);
    r.verified = true;
    for (int i = 0; i < 12; i++)
        if (readReg(c, 0x14 + i) != h[i]) r.verified = false;
    for (int i = 0; i < 8; i++) writeReg(c, 0x20 + i, h[12 + i]);
    return r;
}

std::string Handshake::describe() const {
    if (!registersReadable) return "the controller's registers could not be read";
    char b[160];
    std::snprintf(b, sizeof b, "firmware registers %02x %02x, serial %d characters, handshake %s", version[0] & 0xFF,
                  version[1] & 0xFF, serialLength, verified ? "accepted" : "not confirmed (normal on firmware 1.7.1)");
    return b;
}

bool parseCalibration(const uint8_t* b, Calibration& out) {
    uint32_t sum = 0;
    for (int i = 0; i < kCalibrationBytes - 4; i += 4)
        sum += b[i] | b[i + 1] << 8 | b[i + 2] << 16 | static_cast<uint32_t>(b[i + 3]) << 24;
    const uint8_t* s = b + kCalibrationBytes - 4;
    const uint32_t stored = s[0] | s[1] << 8 | s[2] << 16 | static_cast<uint32_t>(s[3]) << 24;
    if (b[0] != 'C' || b[1] != 'A' || sum != stored) return false;
    Calibration c;
    c.baselineMm = f32(b + 0x08);
    for (int e = 0; e < 2; e++) {
        const uint8_t* p = b + 0x10 + e * 0x44;
        c.eye[e].focal = f32(p);
        c.eye[e].cx = f32(p + 4);
        c.eye[e].cy = f32(p + 8);
        // Reject anything this lens could not have, NaN included.
        if (!(c.eye[e].focal > 80 && c.eye[e].focal < 250) || !(std::fabs(c.eye[e].cx) < 80) ||
            !(std::fabs(c.eye[e].cy) < 80))
            return false;
    }
    if (!(c.baselineMm > 30 && c.baselineMm < 50)) return false;
    c.fromDevice = true;
    out = c;
    return true;
}

Calibration readCalibration(Controls& c) {
    Calibration cal;
    uint8_t b[kCalibrationBytes];
    for (int i = 0; i < kCalibrationBytes; i++) {
        const int v = readReg(c, kCalibrationAddress + i);
        if (v < 0) return cal;
        b[i] = static_cast<uint8_t>(v);
        if (i == 1 && (b[0] != 'C' || b[1] != 'A')) return cal;  // not there: skip the rest
    }
    parseCalibration(b, cal);
    return cal;
}

bool configure(Controls& c, int exposureUs, int gain, bool alternateLeds) {
    bool ok = c.set(Ctl::Exposure, exposureUs);
    ok = c.set(Ctl::Gain, gain) && ok;
    c.set(Ctl::Gamma, 1);
    c.set(Ctl::LedPattern, alternateLeds ? 2 : 0);
    c.set(Ctl::Contrast, kHdr);
    c.set(Ctl::Contrast, kRotate);
    for (int led : {kLedLeft, kLedCentre, kLedRight}) ok = c.set(Ctl::Contrast, led | 1 << 6) && ok;
    return ok;
}

}  // namespace leap
