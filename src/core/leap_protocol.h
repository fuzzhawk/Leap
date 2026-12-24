// How to talk to the original Leap Motion Controller (USB f182:0003) using nothing
// but the standard USB camera controls, several of which its firmware repurposes.
//
// Sources: Leap Motion's LeapUVC manual (control meanings, frame layout), and the
// MIT-licensed leap-fw project by Martin Dimitrov (register window and the start-up
// handshake that firmware 1.7.0 and older need). This is an independent implementation.
#pragma once
#include <cstdint>
#include <string>

namespace leap {

enum class Ctl {
    Exposure,     // camera "zoom": exposure in microseconds
    Gain,         // analog gain, 16..63
    Contrast,     // selector | value << 6; see Selector
    Gamma,        // 1 = square-root-like response
    LedPattern,   // "white balance": 0 = LEDs always on, 2 = off on every other frame
    RegAddress,   // "sharpness": register number
    RegValue,     // "saturation": register contents
};

enum Selector { kHdr = 0, kRotate = 1, kLedLeft = 2, kLedCentre = 3, kLedRight = 4 };

// Implemented by the Windows camera code, and by a fake device in the tests.
struct Controls {
    virtual ~Controls() = default;
    virtual bool set(Ctl c, int value) = 0;
    virtual bool get(Ctl c, int& value) = 0;
    virtual void sleepMs(int ms) = 0;
};

struct Handshake {
    bool registersReadable = false;
    bool verified = false;  // the device answered with the expected digest
    int version[2] = {0, 0};
    int serialLength = 0;
    std::string describe() const;
};

// Unlocks streaming on firmware 1.7.0 and older. Harmless on 1.7.1, which needs no unlocking.
Handshake unlock(Controls& c, uint32_t random);

struct Eye {
    float focal = 134.0f;          // pixels, for a 640-wide image
    float cx = 0.0f, cy = 0.0f;    // optical centre relative to the image centre, 640x480 pixels
};
struct Calibration {
    bool fromDevice = false;
    float baselineMm = 40.0f;
    Eye eye[2];                    // left, right
};
constexpr int kCalibrationBytes = 156;
constexpr int kCalibrationAddress = 100;
bool parseCalibration(const uint8_t* bytes, Calibration& out);
Calibration readCalibration(Controls& c);

// Exposure, gain, response curve and LEDs, as used for hand tracking.
bool configure(Controls& c, int exposureUs, int gain, bool alternateLeds);

void sha1(const uint8_t* data, size_t len, uint8_t out[20]);

}  // namespace leap
