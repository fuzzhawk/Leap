#include "simulator.h"

#include <algorithm>
#include <cmath>

namespace leap {

namespace {
struct Capsule { float x0, z0, x1, z1, r; };

float capsule(const Capsule& c, float x, float z) {
    const float dx = c.x1 - c.x0, dz = c.z1 - c.z0;
    const float t = std::min(1.0f, std::max(0.0f, ((x - c.x0) * dx + (z - c.z0) * dz) / (dx * dx + dz * dz + 1e-6f)));
    return std::hypot(x - c.x0 - t * dx, z - c.z0 - t * dz) - c.r;
}

// Signed distance (mm) to a hand's outline, palm centred at 0, fingers towards +z.
float handShape(float x, float z, float open) {
    float d = capsule({-12, -14, 12, -14, 28}, x, z);
    d = std::min(d, capsule({-14, 12, 14, 12, 26}, x, z));
    d = std::min(d, capsule({0, -40, 0, -260, 24}, x, z));
    const float len = 78 * open;
    for (int i = 0; i < 4; i++) {
        const float a = (-22.0f + 14.5f * static_cast<float>(i)) * 0.0174533f;
        const float bx = -30.0f + 20.0f * static_cast<float>(i), bz = 24;
        d = std::min(d, capsule({bx, bz, bx + std::sin(a) * len, bz + std::cos(a) * len, 8.5f}, x, z));
    }
    return std::min(d, capsule({34, -10, 34 + 42 * open, -10 + 34 * open, 10}, x, z));
}
}  // namespace

void renderSim(const std::vector<SimHand>& hands, std::vector<uint8_t>& frame, uint32_t seed, int ambient, bool lit) {
    frame.assign(static_cast<size_t>(kSimW) * kSimH * 2, 0);
    uint32_t rng = seed * 2654435761u + 1;
    for (int y = 0; y < kSimH; y++)
        for (int x = 0; x < kSimW; x++)
            for (int eye = 0; eye < 2; eye++) {
                const float u = (static_cast<float>(x) + 0.5f - kSimW / 2) / 134.0f;
                const float v = (static_cast<float>(y) + 0.5f - kSimH / 2) / 67.0f;
                const float ex = eye ? 20.0f : -20.0f;
                float level = 0;
                for (const SimHand& h : hands) {
                    if (!lit) break;
                    // Intersect the ray with the hand's plane, tilted by its roll.
                    const float k = std::tan(h.roll * 0.0174533f);
                    const float dist = (h.y + k * (ex - h.x)) / std::max(0.2f, 1 - k * u);
                    const float dx = ex + u * dist - h.x, dz = v * dist - h.z;
                    if (dx < -130 || dx > 130 || dz > 140 || dz < -300) continue;
                    const float sd = handShape(dx, dz, h.open);
                    if (sd > 0) continue;
                    // Square-root response, light falling off with distance and off axis, and
                    // some skin texture.
                    const float path = std::sqrt(dist * dist * (1 + 0.6f * (u * u + v * v)));
                    const float tex = 1 + 0.10f * std::sin(dx * 0.21f) * std::cos(dz * 0.17f) + 0.05f * std::sin(dx * 0.07f + dz * 0.11f);
                    const float edge = std::min(1.0f, 0.45f - sd * 0.08f);
                    level = std::max(level, 235.0f * (150.0f / path) * tex * edge);
                }
                if (ambient) {
                    // A lamp and a bright ceiling edge.
                    const float lamp = std::hypot(static_cast<float>(x) - 480 + (eye ? 3 : 0), 2 * (static_cast<float>(y) - 60));
                    if (lamp < 36) level += static_cast<float>(ambient);
                    if (y > 214) level += static_cast<float>(ambient) * 0.5f;
                }
                rng ^= rng << 13, rng ^= rng >> 17, rng ^= rng << 5;
                level += static_cast<float>(rng % 7);
                frame[static_cast<size_t>(y * kSimW + x) * 2 + eye] = static_cast<uint8_t>(std::min(255.0f, level));
            }
}

std::vector<SimHand> demoHands(double t) {
    const float s = static_cast<float>(t);
    SimHand a;
    a.x = 95 + 85 * std::sin(s * 0.8f);
    a.y = 210 + 70 * std::sin(s * 0.53f);
    a.z = 20 * std::sin(s * 0.7f);
    a.open = std::fmod(s, 1.6f) < 1.15f ? 1.0f : 0.05f;
    a.roll = 20 * std::sin(s * 0.9f);
    SimHand b;
    b.x = -130;
    b.y = 230 + 90 * std::sin(s * 0.4f + 1);
    b.z = 30 * std::sin(s * 0.6f);
    b.open = 0.5f + 0.5f * std::sin(s * 0.5f);
    return {a, b};
}

}  // namespace leap
