// Draws the stereo pictures the controller would send for given hand positions, in its
// own raw frame format. Used by the tests and by the app's demo mode.
#pragma once
#include <cstdint>
#include <vector>

namespace leap {

struct SimHand {
    float x = 0, y = 200, z = 0;  // mm, as in Hand
    float open = 1, roll = 0;
};
constexpr int kSimW = 640, kSimH = 240;
// frame becomes kSimW * kSimH * 2 bytes. ambient: brightness of unlit clutter. lit: LEDs on.
void renderSim(const std::vector<SimHand>& hands, std::vector<uint8_t>& frame, uint32_t seed, int ambient = 0,
               bool lit = true);
// A little performance for the demo mode.
std::vector<SimHand> demoHands(double t);

}  // namespace leap
