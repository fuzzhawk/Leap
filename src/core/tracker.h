// Finds up to two hands in the controller's stereo infrared images with plain image
// processing: hands are the brightest thing near the controller, because it lights
// the scene with its own LEDs and that light fades quickly with distance.
#pragma once
#include <cstdint>
#include <vector>

#include "leap_protocol.h"

namespace leap {

constexpr int kW = 320, kH = 240;  // working image: square pixels

// Millimetres above the controller. x: right, y: up, z: away from the user.
struct Hand {
    bool present = false;
    int id = 0;
    float x = 0, y = 0, z = 0;
    float vy = 0;       // mm/s, lightly filtered
    float open = 0;     // 0 = fist, 1 = open hand
    float roll = 0;     // degrees, right side up is positive
    int fingers = 0;
    // For drawing, in working-image pixels of the left camera.
    float px = 0, py = 0, pr = 0;
    std::vector<float> tips;  // x0, y0, x1, y1, ...
};

struct TrackerOptions {
    bool flipX = false, flipZ = false;
    float smoothing = 0.5f;      // 0 = none, 1 = heavy
    bool alternateLeds = false;  // every other frame is unlit: subtract it
};

// 1-euro filter: steady when still, quick when moving.
class Euro {
public:
    float operator()(float v, float dt, float minCutoff, float beta, float dCutoff = 4.0f);
    void reset() { init_ = false; }
    float rate() const { return dx_; }
private:
    bool init_ = false;
    float x_ = 0, dx_ = 0;
};

class Tracker {
public:
    Tracker();
    void setCalibration(const Calibration& c) { cal_ = c; }
    // frame: left/right pixels interleaved, 640 x height (240, or 480 which is binned).
    // Returns false if this frame produced no new result (first frame of a lit/unlit pair).
    bool process(const uint8_t* frame, int height, double timeSec, const TrackerOptions& opt);
    const Hand& hand(int slot) const { return hands_[slot]; }
    void relearnBackground();
    bool learning() const { return learn_ > 0; }
    const std::vector<uint8_t>& image() const { return img_[0]; }     // left eye, 320x240
    const std::vector<uint8_t>& mask() const { return label_; }       // 0, or blob number
    float handBrightness() const { return handLevel_; }               // 0 when no hand
    float meanBrightness() const { return mean_; }
    void scaleBackground(float k);  // after an exposure change

private:
    struct Blob {
        int area = 0;
        float px = 0, py = 0, pr = 0;
        float x = 0, y = 0, z = 0, open = 0, roll = 0, level = 0;
        int fingers = 0;
        std::vector<float> tips;
    };
    struct Track {
        bool active = false;
        double lastSeen = 0, born = 0;
        float lastY = 0;
        Euro fx, fy, fz, fo, fr, fv;
        Hand hand;
    };
    void findBlobs(std::vector<Blob>& out);
    bool measure(Blob& b, int label);
    float disparity(float px, float py, float half, float lo, float hi, float& score) const;
    void updateBackground(double dt);

    Calibration cal_;
    std::vector<uint8_t> raw_[2], prev_[2], img_[2], fg_[2], label_;
    std::vector<float> bg_[2];
    std::vector<uint8_t> dist_;
    std::vector<int> stack_;
    float prevMean_ = 0;
    bool havePrev_ = false;
    int learn_ = 0;
    double lastTime_ = -1;
    float handLevel_ = 0, mean_ = 0;
    int nextId_ = 1;
    Track track_[2];
    Hand hands_[2];
};

}  // namespace leap
