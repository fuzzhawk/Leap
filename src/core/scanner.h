// 3D scanning with the controller's two cameras: depth from stereo, turntable shots
// fused into a solid mesh, and export to STL / PLY.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "leap_protocol.h"

namespace leap {

constexpr int kScanW = 640, kScanH = 480;

// Sum of several frames of one eye: averaging hides sensor noise and brings out faint
// surface detail that a single 8-bit frame cannot show.
struct ScanImage {
    std::vector<uint16_t> px;  // brightness x 16
};
// Collects frames (640x480, eyes interleaved) into an averaged stereo pair.
class Averager {
public:
    void reset() { n_ = 0; }
    void add(const uint8_t* frame);
    int count() const { return n_; }
    void get(ScanImage& left, ScanImage& right) const;
private:
    std::vector<uint32_t> sum_;
    int n_ = 0;
};

// For a controller standing the other way up: turns both pictures by 180 degrees. That
// also exchanges the eyes, so the lens data must be turned to match.
void turnUpright(ScanImage& left, ScanImage& right);
Calibration turnUpright(const Calibration& c);

// How the right picture is shifted vertically against the left, across the image.
// Measured from the pictures themselves, so it needs no factory data.
struct RowAlignment {
    float a = 0, bx = 0, by = 0;
    bool measured = false;
    float at(float x, float y) const { return a + bx * (x - kScanW / 2) + by * (y - kScanH / 2); }
};
RowAlignment measureRowAlignment(const ScanImage& l, const ScanImage& r);

struct ScanOptions {
    float nearMm = 90, farMm = 260;  // object must be inside this range
    float cropTop = 0, cropBottom = 0;  // part of the picture height to ignore, 0..1
};

struct DepthView {
    std::vector<float> depth;    // mm along the view axis, 0 = unknown; left camera
    std::vector<uint8_t> mask;   // 1 = object
    std::vector<uint8_t> gray;
    float angle = 0;             // turntable angle, degrees
    int valid = 0, object = 0;   // pixel counts
};
// background may be empty: then everything bright and near enough counts as object.
DepthView computeDepth(const ScanImage& l, const ScanImage& r, const ScanImage& background, const Calibration& cal,
                       const RowAlignment& rows, const ScanOptions& opt);

struct Mesh {
    std::vector<float> v;       // x y z, mm
    std::vector<uint8_t> shade; // one per vertex
    std::vector<uint32_t> tri;
    void bounds(float lo[3], float hi[3]) const;
};

// The relief seen from one position.
Mesh meshFromView(const DepthView& view, const Calibration& cal);

struct Axis3 { float x = 0, dist = 0, pitch = 0, roll = 0; int direction = 1; float cost = 1; };
// Where the turntable's axis is, found by making all views agree.
Axis3 findAxis(const std::vector<DepthView>& views, const Calibration& cal);

using Progress = std::function<void(float)>;
Mesh fuseTurntable(const std::vector<DepthView>& views, const Calibration& cal, const Axis3& axis, int resolution,
                   const Progress& progress = nullptr);

std::string toStl(const Mesh& m);  // binary
std::string toPly(const Mesh& m);  // binary, with brightness as colour

// Shaded picture of the mesh, BGRA, for the preview.
void renderMesh(const Mesh& m, float yawDeg, float pitchDeg, float zoom, int w, int h, std::vector<uint32_t>& out);

// Test object on a turntable, as the controller would see it. objectSdf is its true shape.
float demoObjectSdf(float x, float y, float z);
void renderDemoScan(float angleDeg, bool withObject, std::vector<uint8_t>& frame, uint32_t seed);

}  // namespace leap
