#include "scanner.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <thread>

namespace leap {

namespace {

constexpr int W = kScanW, H = kScanH;
constexpr float kRad = 0.01745329f;

template <class F>
void parallel(int n, F f) {  // f(begin, end)
    const int threads = std::max(1, std::min(8, static_cast<int>(std::thread::hardware_concurrency())));
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; t++) pool.emplace_back([=] { f(n * t / threads, n * (t + 1) / threads); });
    for (auto& t : pool) t.join();
}

float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

int popcount64(uint64_t v) {
    v -= (v >> 1) & 0x5555555555555555ull;
    v = (v & 0x3333333333333333ull) + ((v >> 2) & 0x3333333333333333ull);
    v = (v + (v >> 4)) & 0x0F0F0F0F0F0F0F0Full;
    return static_cast<int>((v * 0x0101010101010101ull) >> 56);
}

struct Lens { float f, cx, cy, offset, baseline; };  // offset: disparity at infinity
Lens lensOf(const Calibration& c) {
    return {c.eye[0].focal, W / 2 + c.eye[0].cx, H / 2 + c.eye[0].cy, c.eye[0].cx - c.eye[1].cx, c.baselineMm};
}

// 9x7 census: which neighbours are darker than the centre. Ignores brightness differences
// between the eyes, and works on very faint texture.
void census(const std::vector<uint16_t>& img, std::vector<uint64_t>& out) {
    out.assign(W * H, 0);
    parallel(H, [&](int y0, int y1) {
        for (int y = std::max(3, y0); y < std::min(H - 3, y1); y++)
            for (int x = 4; x < W - 4; x++) {
                const uint16_t* p = &img[static_cast<size_t>(y) * W + x];
                uint64_t bits = 0;
                for (int j = -3; j <= 3; j++)
                    for (int i = -4; i <= 4; i++)
                        if (i || j) bits = bits << 1 | static_cast<uint64_t>(p[j * W + i] < p[0]);
                out[static_cast<size_t>(y) * W + x] = bits;
            }
    });
}

// Distance of each pixel to the nearest pixel where (m != 0) == target, in pixels (chamfer).
void distanceTo(const std::vector<uint8_t>& m, bool target, std::vector<float>& d) {
    d.assign(W * H, 0);
    for (size_t i = 0; i < d.size(); i++) d[i] = (m[i] != 0) == target ? 0.0f : 1e4f;
    constexpr float A = 0.955f, B = 1.3693f;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            float& v = d[static_cast<size_t>(y) * W + x];
            const float* p = &v;
            if (x > 0) v = std::min(v, p[-1] + A);
            if (y > 0) {
                v = std::min(v, p[-W] + A);
                if (x > 0) v = std::min(v, p[-W - 1] + B);
                if (x < W - 1) v = std::min(v, p[-W + 1] + B);
            }
        }
    for (int y = H - 1; y >= 0; y--)
        for (int x = W - 1; x >= 0; x--) {
            float& v = d[static_cast<size_t>(y) * W + x];
            const float* p = &v;
            if (x < W - 1) v = std::min(v, p[1] + A);
            if (y < H - 1) {
                v = std::min(v, p[W] + A);
                if (x < W - 1) v = std::min(v, p[W + 1] + B);
                if (x > 0) v = std::min(v, p[W - 1] + B);
            }
        }
}

// Maps turntable coordinates (origin on the axis) to the left camera and back.
struct Pose {
    float r[9], t[3];
    Pose(const Axis3& a, float angleDeg) {
        const float th = angleDeg * kRad * static_cast<float>(a.direction), c = std::cos(th), s = std::sin(th);
        const float cp = std::cos(a.pitch), sp = std::sin(a.pitch), cr = std::cos(a.roll), sr = std::sin(a.roll);
        const float ry[9] = {c, 0, s, 0, 1, 0, -s, 0, c};       // turning about the axis (image y)
        const float rx[9] = {1, 0, 0, 0, cp, -sp, 0, sp, cp};   // camera looking up or down
        const float rz[9] = {cr, -sr, 0, sr, cr, 0, 0, 0, 1};   // camera leaning sideways
        float m[9];
        mul(rx, ry, m);
        mul(rz, m, r);
        t[0] = a.x, t[1] = 0, t[2] = a.dist;
    }
    static void mul(const float* a, const float* b, float* o) {
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) o[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
    }
    void toCamera(const float p[3], float o[3]) const {
        for (int i = 0; i < 3; i++) o[i] = r[i * 3] * p[0] + r[i * 3 + 1] * p[1] + r[i * 3 + 2] * p[2] + t[i];
    }
    void toTable(const float p[3], float o[3]) const {
        const float q[3] = {p[0] - t[0], p[1] - t[1], p[2] - t[2]};
        for (int i = 0; i < 3; i++) o[i] = r[i] * q[0] + r[3 + i] * q[1] + r[6 + i] * q[2];
    }
};

}  // namespace

void Averager::add(const uint8_t* frame) {
    if (!n_) sum_.assign(W * H * 2, 0);
    for (size_t i = 0; i < sum_.size(); i++) sum_[i] += frame[i];
    n_++;
}

void Averager::get(ScanImage& l, ScanImage& r) const {
    l.px.assign(W * H, 0);
    r.px.assign(W * H, 0);
    if (!n_) return;
    for (size_t i = 0; i < l.px.size() - W; i++) {  // the last row carries metadata
        l.px[i] = static_cast<uint16_t>(sum_[2 * i] * 16 / static_cast<uint32_t>(n_));
        r.px[i] = static_cast<uint16_t>(sum_[2 * i + 1] * 16 / static_cast<uint32_t>(n_));
    }
}

void turnUpright(ScanImage& l, ScanImage& r) {
    std::reverse(l.px.begin(), l.px.end());
    std::reverse(r.px.begin(), r.px.end());
    l.px.swap(r.px);
}

Calibration turnUpright(const Calibration& c) {
    Calibration o = c;
    for (int e = 0; e < 2; e++) o.eye[e] = {c.eye[1 - e].focal, -1 - c.eye[1 - e].cx, -1 - c.eye[1 - e].cy};
    return o;
}

RowAlignment measureRowAlignment(const ScanImage& l, const ScanImage& r) {
    struct Match { float x, y, dy; };
    std::vector<Match> ms;
    constexpr int R = 8;
    const auto score = [&](int x, int y, int d, int dy) {
        double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
        for (int j = -R; j <= R; j += 2)
            for (int i = -R; i <= R; i += 2) {
                const double a = l.px[static_cast<size_t>(y + j) * W + x + i], b = r.px[static_cast<size_t>(y + j + dy) * W + x + i - d];
                sa += a, sb += b, saa += a * a, sbb += b * b, sab += a * b;
            }
        constexpr double n = (R + 1) * (R + 1);
        const double va = saa - sa * sa / n, vb = sbb - sb * sb / n;
        return va < n * 900 || vb < n * 900 ? -1.0 : (sab - sa * sb / n) / std::sqrt(va * vb);
    };
    for (int y = 40; y < H - 40; y += 16)
        for (int x = 110; x < W - 40; x += 16) {
            double best = 0.9;
            int bd = 0, bdy = 0;
            for (int d = 10; d <= 80; d++)
                for (int dy = -6; dy <= 6; dy += 2) {
                    const double s = score(x, y, d, dy);
                    if (s > best) best = s, bd = d, bdy = dy;
                }
            if (!bd) continue;
            for (int dy = bdy - 1, c = bdy; dy <= c + 1; dy++)
                for (int d = bd - 1; d <= bd + 1; d++) {
                    const double s = score(x, y, d, dy);
                    if (s > best) best = s, bd = d, bdy = dy;
                }
            const double u = score(x, y, bd, bdy - 1), v = score(x, y, bd, bdy + 1), q = u - 2 * best + v;
            if (u < 0 || v < 0 || q > -1e-6) continue;
            ms.push_back({static_cast<float>(x), static_cast<float>(y), static_cast<float>(bdy + clampf(static_cast<float>(0.5 * (u - v) / q), -0.5f, 0.5f))});
        }
    RowAlignment out;
    if (ms.size() < 12) return out;
    // Straight plane fit, repeated with the outliers' influence reduced.
    std::vector<float> w(ms.size(), 1.0f);
    std::vector<float> sorted;
    for (const auto& m : ms) sorted.push_back(m.dy);
    std::nth_element(sorted.begin(), sorted.begin() + static_cast<long>(sorted.size() / 2), sorted.end());
    out.a = sorted[sorted.size() / 2];
    for (int it = 0; it < 10; it++) {
        for (size_t i = 0; i < ms.size(); i++) {
            const float e = ms[i].dy - out.at(ms[i].x, ms[i].y);
            w[i] = 1 / (1 + e * e * 16);
        }
        double m[3][4] = {};
        for (size_t i = 0; i < ms.size(); i++) {
            const double v[4] = {1, (ms[i].x - W / 2) / 100.0, (ms[i].y - H / 2) / 100.0, ms[i].dy};
            for (int a = 0; a < 3; a++)
                for (int b = 0; b < 4; b++) m[a][b] += w[i] * v[a] * v[b];
        }
        m[1][1] += 5, m[2][2] += 5;  // prefer no slope when the object covers little of the picture
        for (int a = 0; a < 3; a++)
            for (int b = 0; b < 3; b++)
                if (b != a) {
                    const double k = m[b][a] / m[a][a];
                    for (int c = 0; c < 4; c++) m[b][c] -= k * m[a][c];
                }
        out.a = static_cast<float>(m[0][3] / m[0][0]);
        out.bx = static_cast<float>(m[1][3] / m[1][1] / 100);
        out.by = static_cast<float>(m[2][3] / m[2][2] / 100);
    }
    out.measured = std::fabs(out.a) < 7 && std::fabs(out.bx) < 0.02f && std::fabs(out.by) < 0.02f;
    if (!out.measured) out = RowAlignment{};
    return out;
}

DepthView computeDepth(const ScanImage& l, const ScanImage& r, const ScanImage& bg, const Calibration& cal,
                       const RowAlignment& rows, const ScanOptions& opt) {
    DepthView out;
    out.depth.assign(W * H, 0);
    out.mask.assign(W * H, 0);
    out.gray.resize(W * H);
    for (size_t i = 0; i < out.gray.size(); i++) out.gray[i] = static_cast<uint8_t>(l.px[i] / 16);
    const Lens lens = lensOf(cal);

    // Object = clearly brighter than the empty scene.
    std::vector<uint16_t> sorted;
    std::vector<int> diff(W * H);
    for (size_t i = 0; i < diff.size(); i++) {
        diff[i] = std::abs(l.px[i] - (bg.px.empty() ? 0 : bg.px[i]));
        if (i % 7 == 0) sorted.push_back(static_cast<uint16_t>(std::min(diff[i], 4095)));
    }
    std::nth_element(sorted.begin(), sorted.begin() + static_cast<long>(sorted.size() * 98 / 100), sorted.end());
    const int threshold = std::max(9 * 16, sorted[sorted.size() * 98 / 100] * 16 / 100);
    const int top = 4 + static_cast<int>(opt.cropTop * H), bottom = H - 4 - static_cast<int>(opt.cropBottom * H);
    int x0 = W, x1 = 0, y0 = H, y1 = 0;
    std::vector<uint8_t> m(W * H, 0);
    for (int y = top; y < bottom; y++)
        for (int x = 5; x < W - 5; x++) m[static_cast<size_t>(y) * W + x] = diff[static_cast<size_t>(y) * W + x] > threshold;
    // 5x5 majority clears specks and pinholes; then keep the large regions, holes filled.
    std::vector<uint8_t> mm(W * H, 0);
    for (int y = std::max(2, top); y < std::min(H - 2, bottom); y++)
        for (int x = 2; x < W - 2; x++) {
            int n = 0;
            for (int j = -2; j <= 2; j++)
                for (int i = -2; i <= 2; i++) n += m[static_cast<size_t>(y + j) * W + x + i];
            mm[static_cast<size_t>(y) * W + x] = n > 12;
        }
    std::vector<int> label(W * H, 0), stack;
    const auto flood = [&](uint8_t value, int minArea, bool dropIfTouchingEdge) {
        std::fill(label.begin(), label.end(), 0);
        for (int s = 0; s < W * H; s++) {
            if (label[s] || mm[s] != value) continue;
            std::vector<int> region;
            bool edge = false;
            stack.assign(1, s);
            label[s] = 1;
            while (!stack.empty()) {
                const int i = stack.back(), x = i % W, y = i / W;
                stack.pop_back();
                region.push_back(i);
                if (x == 0 || y == 0 || x == W - 1 || y == H - 1) edge = true;
                const int nb[4] = {x > 0 ? i - 1 : -1, x < W - 1 ? i + 1 : -1, y > 0 ? i - W : -1, y < H - 1 ? i + W : -1};
                for (int j : nb)
                    if (j >= 0 && !label[j] && mm[j] == value) label[j] = 1, stack.push_back(j);
            }
            if (static_cast<int>(region.size()) < minArea && !(dropIfTouchingEdge && edge))
                for (int i : region) mm[i] = !value;
        }
    };
    flood(1, 700, false);
    flood(0, 60, true);  // small dark spots only: a mug's handle keeps its opening
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            if (mm[static_cast<size_t>(y) * W + x]) {
                x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
                out.object++;
            }
    if (!out.object) return out;

    // Bring the right picture's rows in line with the left's.
    std::vector<uint16_t> right(W * H, 0);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            const float ys = clampf(static_cast<float>(y) + rows.at(static_cast<float>(x), static_cast<float>(y)), 0, H - 2);
            const int yi = static_cast<int>(ys);
            const float k = ys - static_cast<float>(yi);
            right[static_cast<size_t>(y) * W + x] = static_cast<uint16_t>((1 - k) * r.px[static_cast<size_t>(yi) * W + x] + k * r.px[static_cast<size_t>(yi + 1) * W + x]);
        }

    // Semi-global matching over the object's rectangle.
    const int dLo = std::max(1, static_cast<int>(lens.f * lens.baseline / opt.farMm + lens.offset));
    const int dHi = std::min(200, static_cast<int>(lens.f * lens.baseline / opt.nearMm + lens.offset) + 2);
    const int D = dHi - dLo + 1;
    if (D < 3) return out;
    x0 = std::max(5, x0 - 8), x1 = std::min(W - 6, x1 + 8), y0 = std::max(4, y0 - 4), y1 = std::min(H - 5, y1 + 4);
    const int w = x1 - x0 + 1, h = y1 - y0 + 1;
    std::vector<uint64_t> cl, cr;
    census(l.px, cl);
    census(right, cr);
    std::vector<uint8_t> cost(static_cast<size_t>(w) * h * D);
    std::vector<uint16_t> total(cost.size(), 0);
    parallel(h, [&](int a, int b) {
        for (int y = a; y < b; y++)
            for (int x = 0; x < w; x++) {
                uint8_t* c = &cost[(static_cast<size_t>(y) * w + x) * D];
                const uint64_t* row = &cr[static_cast<size_t>(y + y0) * W];
                const uint64_t v = cl[static_cast<size_t>(y + y0) * W + x + x0];
                for (int d = 0; d < D; d++) {
                    const int xr = x + x0 - d - dLo;
                    c[d] = static_cast<uint8_t>(xr < 4 ? 40 : popcount64(v ^ row[xr]));
                }
            }
    });
    constexpr int P1 = 7, P2 = 60;
    const auto path = [&](std::vector<uint16_t>& prev, std::vector<uint16_t>& cur, size_t at, bool first) {
        const uint8_t* c = &cost[at * D];
        uint16_t* t = &total[at * D];
        if (first) {
            for (int d = 0; d < D; d++) cur[d] = c[d];
        } else {
            const int best = *std::min_element(prev.begin(), prev.end());
            for (int d = 0; d < D; d++) {
                int v = std::min<int>(prev[d], best + P2);
                if (d > 0) v = std::min(v, prev[d - 1] + P1);
                if (d < D - 1) v = std::min(v, prev[d + 1] + P1);
                cur[d] = static_cast<uint16_t>(c[d] + v - best);
            }
        }
        for (int d = 0; d < D; d++) t[d] = static_cast<uint16_t>(t[d] + cur[d]);
        prev.swap(cur);
    };
    parallel(h, [&](int a, int b) {
        std::vector<uint16_t> p(D), c(D);
        for (int y = a; y < b; y++) {
            for (int x = 0; x < w; x++) path(p, c, static_cast<size_t>(y) * w + x, x == 0);
            for (int x = w - 1; x >= 0; x--) path(p, c, static_cast<size_t>(y) * w + x, x == w - 1);
        }
    });
    parallel(w, [&](int a, int b) {
        std::vector<uint16_t> p(D), c(D);
        for (int x = a; x < b; x++) {
            for (int y = 0; y < h; y++) path(p, c, static_cast<size_t>(y) * w + x, y == 0);
            for (int y = h - 1; y >= 0; y--) path(p, c, static_cast<size_t>(y) * w + x, y == h - 1);
        }
    });

    std::vector<float> disp(static_cast<size_t>(w) * h, 0);
    parallel(h, [&](int a, int b) {
        std::vector<int> bestR(W), costR(W);
        for (int y = a; y < b; y++) {
            std::fill(costR.begin(), costR.end(), 1 << 20);
            for (int x = 0; x < w; x++) {  // best match seen from the right eye
                const uint16_t* t = &total[(static_cast<size_t>(y) * w + x) * D];
                for (int d = 0; d < D; d++) {
                    const int xr = x + x0 - d - dLo;
                    if (xr >= 0 && t[d] < costR[xr]) costR[xr] = t[d], bestR[xr] = d;
                }
            }
            for (int x = 0; x < w; x++) {
                if (!mm[static_cast<size_t>(y + y0) * W + x + x0]) continue;
                const uint16_t* t = &total[(static_cast<size_t>(y) * w + x) * D];
                const int d = static_cast<int>(std::min_element(t, t + D) - t);
                if (d == 0 || d == D - 1) continue;
                const int xr = x + x0 - d - dLo;
                if (xr < 4 || std::abs(bestR[xr] - d) > 1) continue;  // hidden from one eye
                int second = 1 << 20;
                for (int e = 0; e < D; e++)
                    if (std::abs(e - d) > 2) second = std::min<int>(second, t[e]);
                if (t[d] * 100 > second * 96) continue;  // ambiguous
                const float q = static_cast<float>(t[d - 1] - 2 * t[d] + t[d + 1]);
                const float sub = q > 0 ? 0.5f * static_cast<float>(t[d - 1] - t[d + 1]) / q : 0;
                disp[static_cast<size_t>(y) * w + x] = static_cast<float>(d + dLo) + clampf(sub, -0.5f, 0.5f);
            }
        }
    });

    // Local median, which also drops isolated points; then a gentle edge-keeping average.
    std::vector<float> med(disp.size(), 0);
    parallel(h, [&](int a, int b) {
        for (int y = std::max(2, a); y < std::min(h - 2, b); y++)
            for (int x = 2; x < w - 2; x++) {
                if (!mm[static_cast<size_t>(y + y0) * W + x + x0]) continue;
                float v[25];
                int n = 0;
                for (int j = -2; j <= 2; j++)
                    for (int i = -2; i <= 2; i++) {
                        const float q = disp[static_cast<size_t>(y + j) * w + x + i];
                        if (q > 0) v[n++] = q;
                    }
                if (n < 12) continue;
                std::nth_element(v, v + n / 2, v + n);
                med[static_cast<size_t>(y) * w + x] = v[n / 2];
            }
    });
    parallel(h, [&](int a, int b) {
        for (int y = std::max(3, a); y < std::min(h - 3, b); y++)
            for (int x = 3; x < w - 3; x++) {
                const float c = med[static_cast<size_t>(y) * w + x];
                if (c <= 0) continue;
                float s = 0, sw = 0;
                for (int j = -3; j <= 3; j++)
                    for (int i = -3; i <= 3; i++) {
                        const float q = med[static_cast<size_t>(y + j) * w + x + i];
                        if (q <= 0 || std::fabs(q - c) > 1) continue;
                        const float k = std::exp(-static_cast<float>(i * i + j * j) / 8) * (1 - std::fabs(q - c));
                        s += k * q, sw += k;
                    }
                const float d = s / sw - lens.offset;
                if (d > 1) out.depth[static_cast<size_t>(y + y0) * W + x + x0] = lens.f * lens.baseline / d;
            }
    });
    // Pixels confidently measured as too far or too near never got a depth; keep them as object.
    out.mask = std::move(mm);
    for (float d : out.depth) out.valid += d > 0;
    return out;
}

void Mesh::bounds(float lo[3], float hi[3]) const {
    for (int k = 0; k < 3; k++) lo[k] = 1e9f, hi[k] = -1e9f;
    for (size_t i = 0; i < v.size(); i++) lo[i % 3] = std::min(lo[i % 3], v[i]), hi[i % 3] = std::max(hi[i % 3], v[i]);
    if (v.empty()) for (int k = 0; k < 3; k++) lo[k] = hi[k] = 0;
}

Mesh meshFromView(const DepthView& view, const Calibration& cal) {
    const Lens lens = lensOf(cal);
    Mesh m;
    constexpr int S = 2;
    const int gw = W / S, gh = H / S;
    std::vector<uint32_t> id(static_cast<size_t>(gw) * gh, UINT32_MAX);
    std::vector<float> z(id.size(), 0);
    for (int y = 0; y < gh; y++)
        for (int x = 0; x < gw; x++) {
            const size_t i = static_cast<size_t>(y * S) * W + x * S;
            const float d = view.depth[i];
            if (d <= 0) continue;
            id[static_cast<size_t>(y) * gw + x] = static_cast<uint32_t>(m.v.size() / 3);
            z[static_cast<size_t>(y) * gw + x] = d;
            // y up, z towards the viewer.
            m.v.push_back((static_cast<float>(x * S) - lens.cx) * d / lens.f);
            m.v.push_back(-(static_cast<float>(y * S) - lens.cy) * d / lens.f);
            m.v.push_back(-d);
            m.shade.push_back(view.gray[i]);
        }
    const auto add = [&](size_t a, size_t b, size_t c) {
        if (id[a] == UINT32_MAX || id[b] == UINT32_MAX || id[c] == UINT32_MAX) return;
        const float lo = std::min({z[a], z[b], z[c]}), hi = std::max({z[a], z[b], z[c]});
        if (hi - lo > 0.03f * lo) return;  // a step between two surfaces, not a slope
        m.tri.insert(m.tri.end(), {id[a], id[b], id[c]});
    };
    for (int y = 0; y + 1 < gh; y++)
        for (int x = 0; x + 1 < gw; x++) {
            const size_t a = static_cast<size_t>(y) * gw + x, b = a + 1, c = a + gw, d = c + 1;
            add(a, c, b);
            add(b, c, d);
        }
    return m;
}

Axis3 findAxis(const std::vector<DepthView>& views, const Calibration& cal) {
    const Lens lens = lensOf(cal);
    const int n = static_cast<int>(views.size());
    struct Sample { float p[3]; };
    std::vector<std::vector<Sample>> samples(views.size());
    std::vector<std::vector<float>> outside(views.size());
    std::vector<float> depths;
    parallel(n, [&](int a, int b) {
        for (int i = a; i < b; i++) distanceTo(views[i].mask, true, outside[i]);
    });
    for (int i = 0; i < n; i++) {
        const int stride = std::max(1, views[i].valid / 220);
        int k = 0;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                const float d = views[i].depth[static_cast<size_t>(y) * W + x];
                if (d <= 0 || k++ % stride) continue;
                samples[i].push_back({{(static_cast<float>(x) - lens.cx) * d / lens.f, (static_cast<float>(y) - lens.cy) * d / lens.f, d}});
                depths.push_back(d);
            }
    }
    Axis3 best;
    if (n < 3 || depths.size() < 300) return best;
    std::nth_element(depths.begin(), depths.begin() + static_cast<long>(depths.size() / 2), depths.end());
    const float mid = depths[depths.size() / 2];

    const auto cost = [&](const Axis3& a) {
        std::vector<Pose> pose;
        for (const auto& v : views) pose.emplace_back(a, v.angle);
        double sum = 0, count = 0;
        for (int i = 0; i < n; i++)
            for (int step : {1, 2, 3, n / 4, n / 2}) {
                if (step == 0) continue;
                const int j = (i + step) % n;
                for (size_t s = static_cast<size_t>(step % 3); s < samples[i].size(); s += 3) {
                    float q[3], c[3];
                    pose[i].toTable(samples[i][s].p, q);
                    pose[j].toCamera(q, c);
                    if (c[2] < 20) { sum += 1, count += 1; continue; }
                    const int u = static_cast<int>(std::lround(c[0] * lens.f / c[2] + lens.cx)), v = static_cast<int>(std::lround(c[1] * lens.f / c[2] + lens.cy));
                    if (u < 0 || v < 0 || u >= W || v >= H) continue;
                    const size_t at = static_cast<size_t>(v) * W + u;
                    count += 1;
                    if (!views[j].mask[at]) { sum += std::min(1.0f, 0.15f + outside[j][at] / 20); continue; }
                    const float d = views[j].depth[at];
                    if (d <= 0) continue;
                    const float e = c[2] - d;                              // in front of the surface is impossible;
                    if (e < 0) sum += std::min(1.0f, -e / 12);            // behind it is normal, except
                    else if (step <= 2) sum += 0.5f * std::min(1.0f, e / 12);  // between neighbouring views
                }
            }
        return count > 0 ? static_cast<float>(sum / count) : 1.0f;
    };

    std::vector<Axis3> starts;
    for (int dir : {1, -1})
        for (float x = -60; x <= 60; x += 12)
            for (float d = mid - 12; d <= mid + 96; d += 12) {
                Axis3 a;
                a.x = x, a.dist = d, a.direction = dir;
                starts.push_back(a);
            }
    parallel(static_cast<int>(starts.size()), [&](int a, int b) {
        for (int i = a; i < b; i++) starts[i].cost = cost(starts[i]);
    });
    std::sort(starts.begin(), starts.end(), [](const Axis3& a, const Axis3& b) { return a.cost < b.cost; });
    starts.resize(8);
    parallel(8, [&](int a, int b) {
        for (int i = a; i < b; i++) {
            Axis3& c = starts[i];
            float step[4] = {6, 6, 0.06f, 0.04f};
            for (int it = 0; it < 26; it++) {
                bool better = false;
                for (int k = 0; k < 4; k++)
                    for (float s : {1.0f, -1.0f}) {
                        Axis3 t = c;
                        (k == 0 ? t.x : k == 1 ? t.dist : k == 2 ? t.pitch : t.roll) += s * step[k];
                        if (std::fabs(t.pitch) > 0.6f || std::fabs(t.roll) > 0.3f) continue;
                        t.cost = cost(t);
                        if (t.cost < c.cost) c = t, better = true;
                    }
                if (!better)
                    for (float& s : step) s *= 0.5f;
                if (step[0] < 0.05f) break;
            }
        }
    });
    return *std::min_element(starts.begin(), starts.end(), [](const Axis3& a, const Axis3& b) { return a.cost < b.cost; });
}

Mesh fuseTurntable(const std::vector<DepthView>& views, const Calibration& cal, const Axis3& axis, int resolution,
                   const Progress& progress) {
    const Lens lens = lensOf(cal);
    std::vector<Pose> pose;
    std::vector<std::vector<float>> edge(views.size());  // pixels to the outline, positive outside
    for (const auto& v : views) pose.emplace_back(axis, v.angle);
    parallel(static_cast<int>(views.size()), [&](int a, int b) {
        std::vector<float> in;
        for (int i = a; i < b; i++) {
            distanceTo(views[i].mask, false, in);
            distanceTo(views[i].mask, true, edge[i]);
            for (size_t k = 0; k < in.size(); k++) edge[i][k] += edge[i][k] > 0 ? -0.5f : 0.5f - in[k];
        }
    });

    // Box around everything seen, ignoring the outermost half percent.
    std::vector<float> pts[3];
    for (size_t i = 0; i < views.size(); i++)
        for (int y = 0; y < H; y += 3)
            for (int x = 0; x < W; x += 3) {
                const float d = views[i].depth[static_cast<size_t>(y) * W + x];
                if (d <= 0) continue;
                const float c[3] = {(static_cast<float>(x) - lens.cx) * d / lens.f, (static_cast<float>(y) - lens.cy) * d / lens.f, d};
                float q[3];
                pose[i].toTable(c, q);
                for (int k = 0; k < 3; k++) pts[k].push_back(q[k]);
            }
    Mesh m;
    if (pts[0].size() < 200) return m;
    float lo[3], hi[3], size = 0;
    for (int k = 0; k < 3; k++) {
        std::sort(pts[k].begin(), pts[k].end());
        lo[k] = pts[k][pts[k].size() / 200] - 6;
        hi[k] = pts[k][pts[k].size() - 1 - pts[k].size() / 200] + 6;
        size = std::max(size, hi[k] - lo[k]);
    }
    const float vox = std::max(0.4f, size / static_cast<float>(resolution));
    int g[3];
    for (int k = 0; k < 3; k++) g[k] = std::max(4, static_cast<int>((hi[k] - lo[k]) / vox) + 1);
    const float trunc = std::max(3.0f, 3 * vox);

    // Signed distance per voxel, negative inside. Silhouettes carve; depth adds the hollows
    // a silhouette cannot show.
    std::vector<float> f(static_cast<size_t>(g[0]) * g[1] * g[2], 1);
    std::vector<uint8_t> shade(f.size(), 128);
    std::atomic<int> done{0};
    const auto at = [&](int x, int y, int z) { return (static_cast<size_t>(z) * g[1] + y) * g[0] + x; };
    parallel(g[2], [&](int z0, int z1) {
        for (int z = z0; z < z1; z++) {
            for (int y = 0; y < g[1]; y++)
                for (int x = 0; x < g[0]; x++) {
                    const float p[3] = {lo[0] + vox * static_cast<float>(x), lo[1] + vox * static_cast<float>(y), lo[2] + vox * static_cast<float>(z)};
                    float carve = -trunc, sum = 0, weight = 0, tone = 0, toneW = 0;
                    for (size_t i = 0; i < views.size(); i++) {
                        float c[3];
                        pose[i].toCamera(p, c);
                        if (c[2] < 20) continue;
                        const float fu = c[0] * lens.f / c[2] + lens.cx, fv = c[1] * lens.f / c[2] + lens.cy;
                        if (fu < 0 || fv < 0 || fu >= W - 1 || fv >= H - 1) continue;
                        const int u = static_cast<int>(fu), v = static_cast<int>(fv);
                        const float ku = fu - static_cast<float>(u), kv = fv - static_cast<float>(v);
                        const float q[4] = {(1 - ku) * (1 - kv), ku * (1 - kv), (1 - ku) * kv, ku * kv};
                        const size_t k = static_cast<size_t>(v) * W + u;
                        const size_t near4[4] = {k, k + 1, k + W, k + W + 1};
                        float e = 0, d = 0, dw = 0, dMin = 1e9f, dMax = 0;
                        for (int n = 0; n < 4; n++) {
                            e += q[n] * edge[i][near4[n]];
                            const float dn = views[i].depth[near4[n]];
                            if (dn > 0) d += q[n] * dn, dw += q[n], dMin = std::min(dMin, dn), dMax = std::max(dMax, dn);
                        }
                        // Allow most of a pixel: the tightest of many slightly noisy outlines would
                        // otherwise shave the object.
                        carve = std::max(carve, (e - 0.8f) * c[2] / lens.f);
                        if (dw < 0.5f || dMax - dMin > 6) continue;  // no depth, or a jump between two surfaces
                        d /= dw;
                        const float s = d - c[2];
                        if (s < -trunc) continue;  // hidden behind the surface in this view
                        // Depth error grows with distance squared; closer views count more.
                        const float w = 1e4f / (d * d);
                        sum += w * std::min(s, trunc);
                        weight += w;
                        if (std::fabs(s) < trunc) tone += w * views[i].gray[k], toneW += w;
                    }
                    const float surface = weight > 0 ? sum / weight : -trunc;
                    f[at(x, y, z)] = std::max(std::min(carve, trunc), surface) / trunc;
                    if (toneW > 0) shade[at(x, y, z)] = static_cast<uint8_t>(tone / toneW);
                }
            if (progress) progress(static_cast<float>(++done) / static_cast<float>(g[2]));
        }
    });
    for (int z = 0; z < g[2]; z++)  // close the mesh at the box
        for (int y = 0; y < g[1]; y++)
            for (int x = 0; x < g[0]; x++)
                if (!x || !y || !z || x == g[0] - 1 || y == g[1] - 1 || z == g[2] - 1) f[at(x, y, z)] = std::max(f[at(x, y, z)], 0.2f);

    // Surface nets: one vertex per cell the surface passes through, one quad per crossed edge.
    std::vector<uint32_t> id(f.size(), UINT32_MAX);
    for (int z = 0; z + 1 < g[2]; z++)
        for (int y = 0; y + 1 < g[1]; y++)
            for (int x = 0; x + 1 < g[0]; x++) {
                float corner[8];
                int inside = 0;
                for (int k = 0; k < 8; k++) {
                    corner[k] = f[at(x + (k & 1), y + (k >> 1 & 1), z + (k >> 2))];
                    inside += corner[k] < 0;
                }
                if (inside == 0 || inside == 8) continue;
                float s[3] = {0, 0, 0};
                int n = 0;
                for (int a = 0; a < 8; a++)
                    for (int axisBit : {1, 2, 4}) {
                        const int b = a | axisBit;
                        if (b == a || (corner[a] < 0) == (corner[b] < 0)) continue;
                        const float t = corner[a] / (corner[a] - corner[b]);
                        for (int k = 0; k < 3; k++) {
                            const float pa = static_cast<float>(a >> k & 1), pb = static_cast<float>(b >> k & 1);
                            s[k] += pa + t * (pb - pa);
                        }
                        n++;
                    }
                id[at(x, y, z)] = static_cast<uint32_t>(m.v.size() / 3);
                const int c[3] = {x, y, z};
                for (int k = 0; k < 3; k++) m.v.push_back(lo[k] + vox * (static_cast<float>(c[k]) + s[k] / static_cast<float>(n)));
                m.shade.push_back(shade[at(x, y, z)]);
            }
    for (int z = 1; z + 1 < g[2]; z++)
        for (int y = 1; y + 1 < g[1]; y++)
            for (int x = 1; x + 1 < g[0]; x++) {
                const bool a = f[at(x, y, z)] < 0;
                const auto quad = [&](size_t p, size_t q, size_t r, size_t s) {
                    uint32_t i[4] = {id[p], id[q], id[r], id[s]};
                    if (!a) std::swap(i[1], i[3]);
                    m.tri.insert(m.tri.end(), {i[0], i[1], i[2], i[0], i[2], i[3]});
                };
                if (a != (f[at(x + 1, y, z)] < 0)) quad(at(x, y - 1, z - 1), at(x, y, z - 1), at(x, y, z), at(x, y - 1, z));
                if (a != (f[at(x, y + 1, z)] < 0)) quad(at(x - 1, y, z - 1), at(x - 1, y, z), at(x, y, z), at(x, y, z - 1));
                if (a != (f[at(x, y, z + 1)] < 0)) quad(at(x - 1, y - 1, z), at(x, y - 1, z), at(x, y, z), at(x - 1, y, z));
            }

    // Keep the largest connected piece.
    std::vector<uint32_t> root(m.v.size() / 3);
    std::iota(root.begin(), root.end(), 0u);
    const auto find = [&](uint32_t i) {
        while (root[i] != i) i = root[i] = root[root[i]];
        return i;
    };
    for (size_t t = 0; t < m.tri.size(); t += 3) {
        root[find(m.tri[t])] = find(m.tri[t + 1]);
        root[find(m.tri[t + 2])] = find(m.tri[t + 1]);
    }
    std::vector<uint32_t> count(root.size(), 0);
    for (uint32_t i = 0; i < root.size(); i++) count[find(i)]++;
    const uint32_t main = static_cast<uint32_t>(std::max_element(count.begin(), count.end()) - count.begin());
    Mesh kept;
    std::vector<uint32_t> map(root.size(), UINT32_MAX);
    for (uint32_t i = 0; i < root.size(); i++)
        if (find(i) == main) {
            map[i] = static_cast<uint32_t>(kept.v.size() / 3);
            kept.v.insert(kept.v.end(), {m.v[3 * i], m.v[3 * i + 1], m.v[3 * i + 2]});
            kept.shade.push_back(m.shade[i]);
        }
    for (size_t t = 0; t < m.tri.size(); t += 3)
        if (map[m.tri[t]] != UINT32_MAX) kept.tri.insert(kept.tri.end(), {map[m.tri[t]], map[m.tri[t + 1]], map[m.tri[t + 2]]});

    // Taubin smoothing: removes voxel steps without shrinking.
    std::vector<float> avg(kept.v.size());
    std::vector<int> deg(kept.v.size() / 3);
    for (int it = 0; it < 12; it++) {
        std::fill(avg.begin(), avg.end(), 0.0f);
        std::fill(deg.begin(), deg.end(), 0);
        for (size_t t = 0; t < kept.tri.size(); t += 3)
            for (int e = 0; e < 3; e++) {
                const uint32_t a = kept.tri[t + static_cast<size_t>(e)], b = kept.tri[t + static_cast<size_t>((e + 1) % 3)];
                for (int k = 0; k < 3; k++) avg[3 * a + k] += kept.v[3 * b + k], avg[3 * b + k] += kept.v[3 * a + k];
                deg[a]++, deg[b]++;
            }
        const float amount = it % 2 ? -0.53f : 0.5f;
        for (size_t i = 0; i < kept.v.size(); i++)
            if (deg[i / 3]) kept.v[i] += amount * (avg[i] / static_cast<float>(deg[i / 3]) - kept.v[i]);
    }
    // To the usual right-handed frame with z up (camera frames have y down).
    for (size_t i = 0; i < kept.v.size(); i += 3) {
        const float y = kept.v[i + 1], z = kept.v[i + 2];
        kept.v[i + 1] = z, kept.v[i + 2] = -y;
    }
    return kept;
}

namespace {
template <class T>
void put(std::string& s, T v) { s.append(reinterpret_cast<const char*>(&v), sizeof v); }
}  // namespace

std::string toStl(const Mesh& m) {
    std::string s(80, ' ');
    s.reserve(84 + m.tri.size() / 3 * 50);
    std::memcpy(&s[0], "LeapMIDI 3D scan, millimetres", 29);
    put(s, static_cast<uint32_t>(m.tri.size() / 3));
    for (size_t t = 0; t < m.tri.size(); t += 3) {
        const float *a = &m.v[3 * m.tri[t]], *b = &m.v[3 * m.tri[t + 1]], *c = &m.v[3 * m.tri[t + 2]];
        const float u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        float n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
        const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) + 1e-20f;
        for (float k : n) put(s, k / len);
        for (const float* p : {a, b, c})
            for (int k = 0; k < 3; k++) put(s, p[k]);
        put(s, static_cast<uint16_t>(0));
    }
    return s;
}

std::string toPly(const Mesh& m) {
    std::string s = "ply\nformat binary_little_endian 1.0\ncomment LeapMIDI 3D scan, millimetres\nelement vertex " +
                    std::to_string(m.v.size() / 3) +
                    "\nproperty float x\nproperty float y\nproperty float z\nproperty uchar red\nproperty uchar green\nproperty uchar blue\n"
                    "element face " + std::to_string(m.tri.size() / 3) + "\nproperty list uchar int vertex_indices\nend_header\n";
    for (size_t i = 0; i < m.v.size() / 3; i++) {
        for (int k = 0; k < 3; k++) put(s, m.v[3 * i + static_cast<size_t>(k)]);
        s.append(3, static_cast<char>(m.shade[i]));
    }
    for (size_t t = 0; t < m.tri.size(); t += 3) {
        put(s, static_cast<uint8_t>(3));
        for (size_t k = 0; k < 3; k++) put(s, static_cast<int32_t>(m.tri[t + k]));
    }
    return s;
}

void renderMesh(const Mesh& m, float yaw, float pitch, float zoom, int w, int h, std::vector<uint32_t>& out) {
    out.assign(static_cast<size_t>(w) * h, 0xFF14181E);
    if (m.tri.empty()) return;
    float lo[3], hi[3];
    m.bounds(lo, hi);
    const float size = std::sqrt((hi[0] - lo[0]) * (hi[0] - lo[0]) + (hi[1] - lo[1]) * (hi[1] - lo[1]) + (hi[2] - lo[2]) * (hi[2] - lo[2])) + 1e-3f;
    const float scale = zoom * static_cast<float>(std::min(w, h)) / size;
    const float cy = std::cos(yaw * kRad), sy = std::sin(yaw * kRad), cp = std::cos(pitch * kRad), sp = std::sin(pitch * kRad);
    std::vector<float> p(m.v.size());
    for (size_t i = 0; i < m.v.size(); i += 3) {  // z up in the model; screen x right, y down, z towards the viewer
        const float x = m.v[i] - (lo[0] + hi[0]) / 2, y = m.v[i + 1] - (lo[1] + hi[1]) / 2, z = m.v[i + 2] - (lo[2] + hi[2]) / 2;
        const float rx = cy * x - sy * y, ry = sy * x + cy * y;
        p[i] = static_cast<float>(w) / 2 + rx * scale;
        p[i + 1] = static_cast<float>(h) / 2 - (sp * ry + cp * z) * scale;
        p[i + 2] = -cp * ry + sp * z;
    }
    std::vector<float> depth(out.size(), -1e9f);
    for (size_t t = 0; t < m.tri.size(); t += 3) {
        const float *a = &p[3 * m.tri[t]], *b = &p[3 * m.tri[t + 1]], *c = &p[3 * m.tri[t + 2]];
        const float area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
        if (std::fabs(area) < 1e-6f) continue;
        const float u[3] = {b[0] - a[0], b[1] - a[1], (b[2] - a[2]) * scale}, v[3] = {c[0] - a[0], c[1] - a[1], (c[2] - a[2]) * scale};
        float n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
        const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) + 1e-9f;
        const float side = n[2] < 0 ? -1.0f : 1.0f;
        const float light = clampf(side * (-0.35f * n[0] - 0.45f * n[1] + 0.82f * n[2]) / len, 0, 1);
        const float k = 0.18f + 0.82f * light;
        const uint32_t colour = 0xFF000000u | static_cast<uint32_t>(120 * k) << 16 | static_cast<uint32_t>(205 * k) << 8 | static_cast<uint32_t>(235 * k);
        const int x0 = std::max(0, static_cast<int>(std::floor(std::min({a[0], b[0], c[0]})))), x1 = std::min(w - 1, static_cast<int>(std::ceil(std::max({a[0], b[0], c[0]}))));
        const int y0 = std::max(0, static_cast<int>(std::floor(std::min({a[1], b[1], c[1]})))), y1 = std::min(h - 1, static_cast<int>(std::ceil(std::max({a[1], b[1], c[1]}))));
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                const float fx = static_cast<float>(x), fy = static_cast<float>(y);
                const float wb = ((fx - a[0]) * (c[1] - a[1]) - (fy - a[1]) * (c[0] - a[0])) / area;
                const float wc = ((b[0] - a[0]) * (fy - a[1]) - (b[1] - a[1]) * (fx - a[0])) / area;
                if (wb < -1e-4f || wc < -1e-4f || wb + wc > 1.0001f) continue;
                const float z = a[2] + wb * (b[2] - a[2]) + wc * (c[2] - a[2]);
                const size_t i = static_cast<size_t>(y) * w + x;
                if (z > depth[i]) depth[i] = z, out[i] = colour;
            }
    }
}

// ---- Demo object: a little jug, 60 mm tall, standing off-centre on the turntable. ----

float demoObjectSdf(float x, float y, float z) {
    x -= 6, y -= 4;
    const float r = std::hypot(x, y);
    const auto box2 = [](float a, float b) { return std::min(std::max(a, b), 0.0f) + std::hypot(std::max(a, 0.0f), std::max(b, 0.0f)); };
    const float belly = std::sqrt(r * r + (z - 22) * (z - 22) * 1.1f) - 22;
    const float body = box2(r - 13, std::fabs(z - 30) - 30);
    const float ring = std::hypot(std::hypot(x - 20, z - 38) - 12, y) - 4;
    const float spout = std::hypot(std::hypot(x + 14, y), std::max(0.0f, std::fabs(z - 50) - 4)) - 6;
    float d = std::min(std::min(body, std::max(belly, -z)), std::min(ring, spout));
    return std::max(d, -z);
}

void renderDemoScan(float angleDeg, bool withObject, std::vector<uint8_t>& frame, uint32_t seed) {
    frame.assign(W * H * 2, 0);
    // The table's axis: 5 mm right of the cameras' centre, 150 mm away; object sits 28 mm below centre.
    const float c = std::cos(-angleDeg * kRad), s = std::sin(-angleDeg * kRad);
    const auto noise = [](float x, float y, float z) {
        return std::sin(x * 1.1f + 2 * std::sin(z * 0.9f)) * std::sin(y * 1.3f + std::sin(x * 0.7f)) + std::sin(z * 1.7f + x * 0.6f) * std::sin(y * 0.8f - z * 0.5f);
    };
    parallel(H, [&](int y0, int y1) {
        for (int y = y0; y < y1; y++) {
            uint32_t rng = (seed * 7919u + static_cast<uint32_t>(y)) * 2654435761u + 1;
            for (int x = 0; x < W; x++)
                for (int eye = 0; eye < 2; eye++) {
                    // The right eye is mounted 1.5 rows lower, as real units are never perfect.
                    const float dir[3] = {(static_cast<float>(x) - W / 2) / 134.0f, (static_cast<float>(y) - H / 2 - (eye ? 1.5f : 0)) / 134.0f, 1};
                    const float norm = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + 1);
                    float level = 3, t = 90 * norm;
                    if (withObject)
                        for (int i = 0; i < 60 && t < 230 * norm; i++) {
                            const float px = (eye ? 20.0f : -20.0f) + dir[0] / norm * t - 5, py = dir[1] / norm * t, pz = dir[2] / norm * t - 150;
                            const float ox = c * px + s * pz, oz = -s * px + c * pz, up = 28 - py;
                            const float d = demoObjectSdf(ox, oz, up);
                            if (d < 0.05f) {
                                level = 130 * (150 * 150) / (t * t) * (1 + 0.10f * noise(ox, oz, up));
                                break;
                            }
                            t += d * 0.9f;
                        }
                    rng ^= rng << 13, rng ^= rng >> 17, rng ^= rng << 5;
                    level += static_cast<float>(rng % 9) - 4 + 0.5f;
                    frame[(static_cast<size_t>(y) * W + x) * 2 + eye] = static_cast<uint8_t>(clampf(level, 0, 255));
                }
        }
    });
}

}  // namespace leap
