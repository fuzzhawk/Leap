#include "tracker.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace leap {

namespace {
constexpr float kPi = 3.14159265f;
constexpr float kPalmRadiusMm = 38.0f;  // largest circle inside a typical palm
constexpr int kMinArea = 90;
constexpr double kConfirmSec = 0.03, kLostSec = 0.12;

float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
float wrapDeg(float a) {
    while (a > 180) a -= 360;
    while (a < -180) a += 360;
    return a;
}
}  // namespace

float Euro::operator()(float v, float dt, float minCutoff, float beta, float dCutoff) {
    if (!init_) {
        init_ = true;
        x_ = v;
        dx_ = 0;
        return v;
    }
    if (dt <= 0) return x_;
    const auto alpha = [dt](float cutoff) { return 1.0f / (1.0f + 1.0f / (2 * kPi * cutoff * dt)); };
    dx_ += alpha(dCutoff) * ((v - x_) / dt - dx_);
    x_ += alpha(minCutoff + beta * std::fabs(dx_)) * (v - x_);
    return x_;
}

Tracker::Tracker() {
    for (int e = 0; e < 2; e++) {
        raw_[e].assign(kW * kH, 0);
        prev_[e].assign(kW * kH, 0);
        img_[e].assign(kW * kH, 0);
    }
    fg_[0].assign(kW * kH, 0);
    bg_[0].assign(kW * kH, 0.0f);
    label_.assign(kW * kH, 0);
    dist_.assign(kW * kH, 0);
    relearnBackground();
}

void Tracker::relearnBackground() {
    learn_ = 60;
    std::fill(bg_[0].begin(), bg_[0].end(), 0.0f);
}

void Tracker::scaleBackground(float k) {
    for (float& b : bg_[0]) b = std::min(255.0f, b * k);
}

bool Tracker::process(const uint8_t* frame, int height, double now, const TrackerOptions& opt) {
    const double dt = lastTime_ < 0 ? 0.01 : std::min(0.1, std::max(0.0005, now - lastTime_));
    lastTime_ = now;

    // Separate the eyes and halve the width (the sensor has already halved the height).
    const int rowStep = height >= 2 * kH ? 2 : 1;
    const int rows = std::min(kH, height / rowStep);
    for (int y = 0; y < rows; y++) {
        const uint8_t* s = frame + static_cast<size_t>(y) * rowStep * kW * 4;
        uint8_t* l = &raw_[0][static_cast<size_t>(y) * kW];
        uint8_t* r = &raw_[1][static_cast<size_t>(y) * kW];
        for (int x = 0; x < kW; x++, s += 4) {
            l[x] = static_cast<uint8_t>((s[0] + s[2]) / 2);
            r[x] = static_cast<uint8_t>((s[1] + s[3]) / 2);
        }
    }
    // The last row ends in metadata rather than picture.
    for (auto& r : raw_) std::memset(&r[static_cast<size_t>(rows - 1) * kW], 0, static_cast<size_t>(kH - rows + 1) * kW);

    double sum = 0;
    for (uint8_t v : raw_[0]) sum += v;
    mean_ = static_cast<float>(sum / (kW * kH));

    // Pick the picture to track: the frame itself, or lit minus unlit.
    const std::vector<uint8_t>* src[2] = {&raw_[0], &raw_[1]};
    std::vector<uint8_t> diff[2];
    if (opt.alternateLeds) {
        const bool have = havePrev_;
        if (have) {
            const bool curLit = mean_ >= prevMean_;
            for (int e = 0; e < 2; e++) {
                diff[e].resize(kW * kH);
                const auto& lit = curLit ? raw_[e] : prev_[e];
                const auto& dark = curLit ? prev_[e] : raw_[e];
                for (size_t i = 0; i < diff[e].size(); i++) diff[e][i] = static_cast<uint8_t>(std::max(0, lit[i] - dark[i]));
                src[e] = &diff[e];
            }
        }
        prev_[0] = raw_[0];
        prev_[1] = raw_[1];
        prevMean_ = mean_;
        havePrev_ = true;
        if (!have) return false;
    } else {
        havePrev_ = false;
    }

    // 3x3 blur against sensor noise.
    for (int e = 0; e < 2; e++) {
        const uint8_t* s = src[e]->data();
        uint8_t* d = img_[e].data();
        for (int y = 1; y < kH - 1; y++)
            for (int x = 1; x < kW - 1; x++) {
                const uint8_t* p = s + y * kW + x;
                const int v = p[-kW - 1] + p[-kW + 1] + p[kW - 1] + p[kW + 1] + 2 * (p[-kW] + p[kW] + p[-1] + p[1]) + 4 * p[0];
                d[y * kW + x] = static_cast<uint8_t>(v >> 4);
            }
    }

    if (learn_ > 0) {
        learn_--;
        for (size_t i = 0; i < bg_[0].size(); i++) bg_[0][i] = std::max(bg_[0][i], static_cast<float>(img_[0][i]));
        std::fill(label_.begin(), label_.end(), static_cast<uint8_t>(0));
        for (auto& t : track_) t = Track{};
        for (auto& h : hands_) h = Hand{};
        handLevel_ = 0;
        return true;
    }

    for (size_t i = 0; i < bg_[0].size(); i++)
        fg_[0][i] = static_cast<uint8_t>(std::max(0.0f, static_cast<float>(img_[0][i]) - bg_[0][i] - 5.0f));

    std::vector<Blob> blobs;
    findBlobs(blobs);
    updateBackground(dt);

    // Match blobs to the hands we already follow, nearest first.
    std::vector<int> owner(blobs.size(), -1);
    bool taken[2] = {false, false};
    for (int round = 0; round < 2; round++) {
        float best = 1e9f;
        int bt = -1, bb = -1;
        for (int t = 0; t < 2; t++) {
            if (!track_[t].active || taken[t]) continue;
            for (size_t b = 0; b < blobs.size(); b++) {
                if (owner[b] >= 0) continue;
                const float d = std::hypot(blobs[b].px - track_[t].hand.px, blobs[b].py - track_[t].hand.py);
                if (d < best) best = d, bt = t, bb = static_cast<int>(b);
            }
        }
        if (bt < 0 || best > 90) break;
        taken[bt] = true;
        owner[static_cast<size_t>(bb)] = bt;
    }
    for (int& o : owner) {
        if (o >= 0) continue;
        for (int t = 0; t < 2; t++) {
            if (track_[t].active || taken[t]) continue;
            track_[t] = Track{};
            track_[t].active = true;
            track_[t].born = now;
            track_[t].hand.id = nextId_++;
            taken[t] = true;
            o = t;
            break;
        }
    }

    const float cut = 14.0f * std::pow(0.08f, clampf(opt.smoothing, 0, 1));  // 14 Hz .. 1.1 Hz
    handLevel_ = 0;
    for (size_t i = 0; i < blobs.size(); i++) {
        if (owner[i] < 0) continue;
        Track& t = track_[owner[i]];
        Blob& b = blobs[i];
        const float fdt = static_cast<float>(dt);
        Hand& h = t.hand;
        h.x = t.fx(opt.flipX ? -b.x : b.x, fdt, cut, 0.03f);
        h.y = t.fy(b.y, fdt, cut, 0.03f);
        h.z = t.fz(opt.flipZ ? -b.z : b.z, fdt, cut, 0.03f);
        h.open = t.fo(b.open, fdt, cut * 0.8f, 1.5f);
        h.roll = t.fr(opt.flipX ? -b.roll : b.roll, fdt, cut * 0.4f, 0.01f);
        t.fv(b.y, fdt, 20.0f, 0.05f, 14.0f);
        h.vy = t.fv.rate();
        h.fingers = b.fingers;
        h.px = b.px, h.py = b.py, h.pr = b.pr;
        h.tips = std::move(b.tips);
        t.lastSeen = now;
        handLevel_ = std::max(handLevel_, b.level);
    }
    for (int i = 0; i < 2; i++) {
        Track& t = track_[i];
        if (t.active && now - t.lastSeen > kLostSec) t = Track{};
        t.hand.present = t.active && t.lastSeen - t.born >= kConfirmSec;
        hands_[i] = t.hand;
    }
    return true;
}

void Tracker::updateBackground(double dt) {
    const float rise = static_cast<float>(dt / 3.0);
    for (size_t i = 0; i < bg_[0].size(); i++) {
        const float d = static_cast<float>(img_[0][i]) - bg_[0][i];
        if (d < 0) bg_[0][i] += 0.2f * d;
        else if (!label_[i]) bg_[0][i] += rise * d;
    }
}

void Tracker::findBlobs(std::vector<Blob>& out) {
    std::vector<uint8_t>& fg = fg_[0];
    std::fill(label_.begin(), label_.end(), static_cast<uint8_t>(0));

    int hist[256] = {};
    for (uint8_t v : fg) hist[v]++;
    int peak = 255;
    for (int n = 0; peak > 0 && (n += hist[peak]) < 60; peak--) {}
    const int threshold = std::max(14, peak * 22 / 100);

    // Connected regions, biggest few first.
    struct Region { int label, area, level; };
    std::vector<Region> regions;
    int next = 1;
    for (int start = 0; start < kW * kH && next < 250; start++) {
        if (label_[start] || fg[start] < threshold) continue;
        int bh[256] = {}, area = 0;
        stack_.assign(1, start);
        label_[start] = static_cast<uint8_t>(next);
        while (!stack_.empty()) {
            const int i = stack_.back();
            stack_.pop_back();
            area++;
            bh[fg[i]]++;
            const int x = i % kW;
            const int nb[4] = {x > 0 ? i - 1 : -1, x < kW - 1 ? i + 1 : -1, i - kW, i + kW};
            for (int j : nb)
                if (j >= 0 && j < kW * kH && !label_[j] && fg[j] >= threshold) {
                    label_[j] = static_cast<uint8_t>(next);
                    stack_.push_back(j);
                }
        }
        if (area >= kMinArea) {
            int level = 255;
            for (int n = 0; level > 0 && (n += bh[level]) < area / 10; level--) {}
            regions.push_back({next, area, level});
        }
        next++;
    }
    std::sort(regions.begin(), regions.end(), [](const Region& a, const Region& b) { return a.area > b.area; });
    if (regions.size() > 4) regions.resize(4);

    // Within each region drop the dim parts (forearm, sleeve): they are further away.
    uint8_t cut[256] = {};
    for (const Region& r : regions) cut[r.label] = static_cast<uint8_t>(std::max(threshold, r.level * 42 / 100));
    for (int i = 0; i < kW * kH; i++)
        if (label_[i] && (!cut[label_[i]] || fg[i] < cut[label_[i]])) label_[i] = 0;

    // Distance of every remaining pixel to the edge of its region (3-4 chamfer).
    for (int i = 0; i < kW * kH; i++) dist_[i] = label_[i] ? 255 : 0;
    const auto relax = [this](int i, int j, int w) {
        const int via = (label_[j] == label_[i] ? dist_[j] : 0) + w;
        if (via < dist_[i]) dist_[i] = static_cast<uint8_t>(via);
    };
    for (int y = 1; y < kH - 1; y++)
        for (int x = 1; x < kW - 1; x++) {
            const int i = y * kW + x;
            if (!label_[i]) continue;
            relax(i, i - 1, 3), relax(i, i - kW, 3), relax(i, i - kW - 1, 4), relax(i, i - kW + 1, 4);
        }
    for (int y = kH - 2; y > 0; y--)
        for (int x = kW - 2; x > 0; x--) {
            const int i = y * kW + x;
            if (!label_[i]) continue;
            relax(i, i + 1, 3), relax(i, i + kW, 3), relax(i, i + kW + 1, 4), relax(i, i + kW - 1, 4);
        }

    uint8_t keep[256] = {};
    for (const Region& r : regions) {
        Blob b;
        b.level = static_cast<float>(r.level);
        b.area = r.area;
        if (out.size() < 2 && measure(b, r.label)) {
            out.push_back(b);
            keep[r.label] = static_cast<uint8_t>(out.size());
        }
    }
    for (uint8_t& l : label_) l = keep[l];
}

bool Tracker::measure(Blob& b, int label) {
    // Palm: the largest circle that fits, preferring the far end of the arm and,
    // to avoid jumping, the place it was last seen.
    float best = 0;
    int at = -1;
    for (int y = 1; y < kH - 1; y++)
        for (int x = 1; x < kW - 1; x++) {
            const int i = y * kW + x;
            if (label_[i] != label || dist_[i] < 6) continue;
            float s = static_cast<float>(dist_[i]) * (0.85f + 0.3f * static_cast<float>(y) / kH);
            for (const Track& t : track_)
                if (t.active && std::fabs(static_cast<float>(x) - t.hand.px) < t.hand.pr &&
                    std::fabs(static_cast<float>(y) - t.hand.py) < t.hand.pr)
                    s *= 1.1f;
            if (s > best) best = s, at = i;
        }
    if (at < 0) return false;
    const float dmax = dist_[at];
    b.pr = dmax / 3.0f;
    if (b.pr < 3.5f) return false;

    // Sub-pixel palm centre: average of the pixels nearly as deep inside.
    {
        const int cx = at % kW, cy = at / kW, r = static_cast<int>(b.pr);
        double sw = 0, sx = 0, sy = 0;
        for (int y = std::max(1, cy - r); y <= std::min(kH - 2, cy + r); y++)
            for (int x = std::max(1, cx - r); x <= std::min(kW - 2, cx + r); x++) {
                const int i = y * kW + x;
                if (label_[i] != label) continue;
                double w = std::max(0.0f, dist_[i] / dmax - 0.6f);
                w *= w;
                sw += w, sx += w * x, sy += w * y;
            }
        b.px = static_cast<float>(sx / sw);
        b.py = static_cast<float>(sy / sw);
    }

    // Distance from the shift between the two eyes. The cameras sit about one palm
    // radius apart, so that shift is close to the palm's radius in pixels: search there.
    const float f = cal_.eye[0].focal / 2;
    const float offset = (cal_.eye[0].cx - cal_.eye[1].cx) / 2;
    float score = 0, neg = 0;
    float d = disparity(b.px, b.py, b.pr * 1.25f, b.pr * 0.45f, b.pr * 2.0f, score);
    const float dn = disparity(b.px, b.py, b.pr * 1.25f, -b.pr * 2.0f, -b.pr * 0.45f, neg);
    if (neg > score + 0.05f) d = dn, score = neg;
    const float bySize = kPalmRadiusMm * f / b.pr;
    const bool stereo = score > 0.6f && std::fabs(d - offset) > 1.5f;
    const float dist = stereo ? f * cal_.baselineMm / std::fabs(d - offset) : bySize;
    const float palmMm = b.pr * dist / f;
    if (palmMm < 13 || palmMm > 80 || dist < 40 || dist > 750) return false;
    b.y = dist;
    b.x = (b.px - (kW / 2 + cal_.eye[0].cx / 2)) * dist / f - cal_.baselineMm / 2;
    b.z = (b.py - (kH / 2 + cal_.eye[0].cy / 2)) * dist / f;

    // Roll: compare the distance of the palm's two sides.
    if (stereo) {
        const float o = b.pr * 0.6f;
        float s1 = 0, s2 = 0;
        const float lo = d - 4, hi = d + 4;
        const float dl = disparity(b.px - o, b.py, o, lo, hi, s1), dr = disparity(b.px + o, b.py, o, lo, hi, s2);
        if (s1 > 0.6f && s2 > 0.6f && std::fabs(dl - offset) > 1.5f && std::fabs(dr - offset) > 1.5f) {
            const float zl = f * cal_.baselineMm / std::fabs(dl - offset), zr = f * cal_.baselineMm / std::fabs(dr - offset);
            // The outline of the palm dominates each match, so the two measurements
            // effectively sit near the palm's edges rather than at the patch centres.
            b.roll = clampf(std::atan2(zr - zl, 1.8f * b.pr * dist / f) * 180 / kPi, -60, 60);
        }
    }

    // Fingers: look at rings around the palm.
    const auto inside = [&](float deg, float radius) {
        const float a = deg * kPi / 180;
        const int x = static_cast<int>(std::lround(b.px + std::cos(a) * radius * b.pr));
        const int y = static_cast<int>(std::lround(b.py + std::sin(a) * radius * b.pr));
        return x >= 0 && y >= 0 && x < kW && y < kH && label_[y * kW + x] == label;
    };
    struct Run { float centre, width; };
    std::vector<Run> runs;
    constexpr int kStep = 3, kN = 360 / kStep;
    bool ring[kN];
    int firstGap = -1;
    for (int i = 0; i < kN; i++) {
        ring[i] = inside(static_cast<float>(i * kStep), 1.75f);
        if (!ring[i] && firstGap < 0) firstGap = i;
    }
    if (firstGap >= 0)
        for (int n = 0; n < kN;) {
            if (!ring[(firstGap + n) % kN]) { n++; continue; }
            const int s = n;
            while (n < kN && ring[(firstGap + n) % kN]) n++;
            runs.push_back({wrapDeg((static_cast<float>(firstGap) + static_cast<float>(s + n - 1) / 2) * kStep),
                            static_cast<float>((n - s) * kStep)});
        }
    // The wrist leaves towards the user, which is up in the raw picture (-90 degrees).
    float wrist = -90, widest = 0;
    for (const Run& r : runs)
        if (std::fabs(wrapDeg(r.centre + 90)) < 80 && r.width > widest) widest = r.width, wrist = r.centre;
    int filled = 0, total = 0;
    for (int i = 0; i < kN; i++) {
        const float a = static_cast<float>(i * kStep);
        if (std::fabs(wrapDeg(a - wrist)) < 55) continue;
        for (float radius : {1.4f, 1.6f, 1.8f, 2.0f, 2.2f, 2.4f}) total++, filled += inside(a, radius);
    }
    b.open = clampf((static_cast<float>(filled) / static_cast<float>(total) - 0.05f) / 0.13f, 0, 1);
    for (const Run& r : runs) {
        if (std::fabs(wrapDeg(r.centre - wrist)) < 45 || r.width > 60 || b.fingers >= 5) continue;
        float reach = 1.75f;
        while (reach < 4 && inside(r.centre, reach + 0.1f)) reach += 0.1f;
        b.fingers++;
        b.tips.push_back(b.px + std::cos(r.centre * kPi / 180) * reach * b.pr);
        b.tips.push_back(b.py + std::sin(r.centre * kPi / 180) * reach * b.pr);
    }
    return true;
}

// Best horizontal shift (left x minus right x) in [lo, hi] by normalised correlation.
float Tracker::disparity(float px, float py, float half, float lo, float hi, float& score) const {
    half = clampf(half, 4, 50);
    const int step = std::max(1, static_cast<int>(half / 8));
    const int n = static_cast<int>(half) / step;
    const int cx = static_cast<int>(std::lround(px)), cy = static_cast<int>(std::lround(py));
    const int d0 = static_cast<int>(std::floor(lo)) - 1, d1 = static_cast<int>(std::ceil(hi)) + 1;
    const int row = static_cast<int>(std::lround((cal_.eye[1].cy - cal_.eye[0].cy) / 2));
    const auto ncc = [&](int d, int dy) -> float {
        double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
        int m = 0;
        for (int j = -n; j <= n; j++) {
            const int ya = cy + j * step, yb = ya + dy;
            if (ya < 0 || yb < 0 || ya >= kH || yb >= kH) continue;
            const uint8_t* a = &img_[0][static_cast<size_t>(ya) * kW];
            const uint8_t* b = &img_[1][static_cast<size_t>(yb) * kW];
            for (int i = -n; i <= n; i++) {
                const int xa = cx + i * step, xb = xa - d;
                if (xa < 0 || xb < 0 || xa >= kW || xb >= kW) continue;
                const double u = a[xa], v = b[xb];
                sa += u, sb += v, saa += u * u, sbb += v * v, sab += u * v;
                m++;
            }
        }
        if (m * 3 < (2 * n + 1) * (2 * n + 1)) return -1;  // mostly outside the picture
        const double va = saa - sa * sa / m, vb = sbb - sb * sb / m;
        if (va < m * 4.0 || vb < m * 4.0) return -1;  // featureless
        return static_cast<float>((sab - sa * sb / m) / std::sqrt(va * vb));
    };
    score = -1;
    int bd = 0, by = 0;
    for (int dy = row - 2; dy <= row + 2; dy++)
        for (int d = d0; d <= d1; d++) {
            const float s = ncc(d, dy);
            if (s > score) score = s, bd = d, by = dy;
        }
    if (score < 0) return 0;
    const float l = ncc(bd - 1, by), r = ncc(bd + 1, by), denom = l - 2 * score + r;
    const float sub = l > -1 && r > -1 && denom < -1e-6f ? clampf(0.5f * (l - r) / denom, -0.5f, 0.5f) : 0;
    return static_cast<float>(bd) + sub;
}

}  // namespace leap
