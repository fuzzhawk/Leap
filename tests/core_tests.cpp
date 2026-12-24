#include <algorithm>
#include <cstring>
#include <map>
#include <string>

#include "../src/core/instrument.h"
#include "../src/core/scanner.h"
#include "../src/core/simulator.h"
#include "check.h"
#include "fake_leap.h"

using namespace leap;

static void testProtocol() {
    uint8_t h[20];
    sha1(reinterpret_cast<const uint8_t*>("abc"), 3, h);
    CHECK(!std::memcmp(h, "\xA9\x99\x3E\x36\x47\x06\x81\x6A\xBA\x3E\x25\x71\x78\x50\xC2\x6C\x9C\xD0\xD8\x9D", 20));
    const std::string longer(56, 'a');  // padding spills into a second block
    sha1(reinterpret_cast<const uint8_t*>(longer.data()), longer.size(), h);
    CHECK(!std::memcmp(h, "\xC2\xDB\x33\x0F\x60\x83\x85\x4C\x99\xD4\xB5\xBF\xB6\xE8\xF2\x9F\x20\x1B\xE6\x99", 20));

    FakeLeap dev;
    const Handshake r = unlock(dev, 0x12345678);
    CHECK(r.registersReadable && r.verified && r.serialLength == 11);
    CHECK(!dev.locked);
    CHECK(configure(dev, 500, 31, false));
    CHECK(dev.leds == 7 && dev.exposure == 500 && dev.gain == 31 && dev.ledPattern == 0);

    const Calibration c = readCalibration(dev);
    CHECK(c.fromDevice);
    NEAR(c.baselineMm, 40.01, 1e-4);
    NEAR(c.eye[1].focal, 134, 1e-4);
    dev.reg[leap::kCalibrationAddress + 20] ^= 1;  // damaged: fall back to defaults
    CHECK(!readCalibration(dev).fromDevice);
}

struct Rig {
    Tracker tracker;
    TrackerOptions opt;
    std::vector<uint8_t> frame;
    double t = 0;
    uint32_t seed = 1;
    int ambient = 0;
    void feed(const std::vector<SimHand>& hands, int frames) {
        for (int i = 0; i < frames; i++) {
            renderSim(hands, frame, seed++, ambient, !opt.alternateLeds || i % 2);
            tracker.process(frame.data(), kSimH, t += 1 / 115.0, opt);
        }
    }
};

static void testTracker() {
    for (const bool brightRoom : {false, true})
        for (const SimHand h : {SimHand{0, 90, 0, 1, 0}, SimHand{120, 200, 30, 0, 0}, SimHand{-100, 300, -40, 1, 0},
                                SimHand{20, 450, 0, 1, 0}, SimHand{0, 220, 0, 1, 25}, SimHand{0, 220, 0, 1, -25}}) {
            Rig r;
            r.opt.alternateLeds = brightRoom;
            r.ambient = brightRoom ? 120 : 0;
            r.feed({}, 70);
            CHECK(!r.tracker.hand(0).present && !r.tracker.hand(1).present);
            r.feed({h}, 60);
            const Hand& g = r.tracker.hand(0);
            CHECK(g.present && !r.tracker.hand(1).present);
            NEAR(g.x, h.x, 8);
            NEAR(g.y, h.y, 8);
            NEAR(g.z, h.z, 12);
            NEAR(g.open, h.open, 0.15);
            NEAR(g.roll, h.roll, 9);
            NEAR(g.fingers, h.open > 0.5f ? 5 : 0, 0);
            r.feed({}, 30);
            CHECK(!r.tracker.hand(0).present);
        }
}

static void testTrackerStart() {
    // Two hands at very different heights, then a hand that was there at start-up.
    Rig two;
    two.ambient = 120;
    two.feed({}, 70);
    two.feed({{100, 130, 0, 1, 0}, {-120, 330, 0, 0.0f, 0}}, 60);
    CHECK(two.tracker.hand(0).present && two.tracker.hand(1).present);
    Rig early;
    early.feed({{0, 200, 0, 1, 0}}, 90);
    CHECK(!early.tracker.hand(0).present);  // learned as background...
    early.feed({}, 40);
    early.feed({{0, 200, 0, 1, 0}}, 40);    // ...and forgotten once it moved away
    CHECK(early.tracker.hand(0).present);
}

struct Log {
    std::vector<uint32_t> all;
    std::map<int, int> held;
    int ons = 0;
    void add(const std::vector<uint32_t>& m) {
        for (uint32_t v : m) {
            CHECK((v & 0x80) && !(v & 0xFF808000u));
            const int st = v & 0xF0, key = static_cast<int>((v & 15) << 8 | ((v >> 8) & 127));
            if (st == 0x90) { CHECK(!held[key]); held[key] = 1, ons++; }
            if (st == 0x80) { CHECK(held[key]); held[key] = 0; }
            all.push_back(v);
        }
    }
    int holding() const {
        int n = 0;
        for (const auto& k : held) n += k.second;
        return n;
    }
};

static Hand handAt(float x, float y, float open, float vy = 0) {
    Hand h;
    h.present = true, h.id = 7, h.x = x, h.y = y, h.open = open, h.vy = vy;
    return h;
}

static void testInstrument() {
    Settings s;
    s.scale = 1, s.octave = 4, s.octaves = 1;  // C4..C5
    CHECK(Instrument::zones(s) == 8);
    CHECK(Instrument::zoneName(s, 0) == "C4" && Instrument::zoneNote(s, 0) == 60 && Instrument::zoneNote(s, 7) == 72);

    for (int mode = 0; mode < static_cast<int>(Mode::Count); mode++) {
        s.mode = static_cast<Mode>(mode);
        Instrument in;
        Log log;
        double t = 0;
        const auto step = [&](const Hand& h) {
            const Hand two[2] = {h, Hand{}};
            std::vector<uint32_t> out;
            in.update(two, t += 0.01, s, out);
            log.add(out);
        };
        step(handAt(-160, 200, 0));
        CHECK(log.ons == 0);
        if (s.mode == Mode::Drums) {
            for (float v : {-200.0f, -900.0f, -1200.0f, -500.0f, 0.0f}) step(handAt(-160, 200, 0, v));
            CHECK(log.ons == 1 && log.held[9 << 8 | 36] == 1);
            for (int i = 0; i < 12; i++) step(handAt(-160, 200, 0));
            CHECK(log.holding() == 0);
            continue;
        }
        for (int i = 0; i < 100; i++) step(handAt(-160, 200, 1));
        if (s.mode == Mode::Synth) CHECK(log.ons == 1 && log.held[60] == 1);
        if (s.mode == Mode::Chords) CHECK(log.held[60] && log.held[64] && log.held[67] && log.held[72] && log.ons == 4);
        if (s.mode == Mode::Arp) CHECK(log.ons >= 6 && log.ons <= 8 && log.holding() == 1);
        if (s.mode == Mode::Controllers) CHECK(log.ons == 0 && !log.all.empty());
        for (int i = 0; i <= 32; i++) step(handAt(-160 + 10.0f * static_cast<float>(i), 200, 1));  // slide
        if (s.mode == Mode::Synth) CHECK(log.ons == 8 && log.held[72] == 1 && log.holding() == 1);
        step(Hand{});  // hand gone: silence
        CHECK(log.holding() == 0);
    }

    // A hand wavering across a note border must not retrigger.
    s = Settings();
    s.scale = 1, s.octaves = 1;
    Instrument in;
    Log log;
    for (int i = 0; i < 50; i++) {
        const Hand two[2] = {handAt(i % 2 ? 3.0f : -3.0f, 200, 1), Hand{}};
        std::vector<uint32_t> out;
        in.update(two, i * 0.01, s, out);
        log.add(out);
    }
    CHECK(log.ons == 1);

    // Two-hand mode: the right hand plays even when the left arrives first.
    s.twoHands = true;
    Instrument duo;
    Hand left = handAt(-100, 200, 1), right = handAt(100, 200, 1);
    right.id = 8;
    std::vector<uint32_t> out;
    const Hand onlyLeft[2] = {left, Hand{}}, both[2] = {left, right};
    duo.update(onlyLeft, 0, s, out);
    CHECK(duo.sounding().empty());
    duo.update(both, 0.01, s, out);
    CHECK(duo.sounding().size() == 1 && duo.roleOf(0) == 1 && duo.roleOf(1) == 0);

    // Learn sends one controller and nothing else.
    duo.learn(0, kAxisDepth, 1);
    out.clear();
    std::vector<uint32_t> first;
    duo.update(both, 1.01, s, first);  // releases the note
    for (int i = 0; i < 100; i++) duo.update(both, 1.02 + i * 0.01, s, out);
    CHECK(!out.empty());
    for (uint32_t m : out) CHECK((m & 0xFFFF) == (0xB0u | 74 << 8));

    Settings a, b;
    a.mode = Mode::Arp, a.key = 5, a.cc[1][2] = 33, a.output = "Some Synth", a.tracker.flipX = true, a.tracker.smoothing = 0.8f;
    b.fromIni(a.toIni());
    CHECK(b.toIni() == a.toIni());
    b.fromIni("mode=99\nscale=-4\ncc99=3\ngarbage\n=\nchannel=0\n");  // hostile file: clamped
    CHECK(b.mode == Mode::Controllers && b.scale == 0 && b.channel == 1);
}

static void testEndToEnd() {
    Rig r;
    Settings s;
    s.twoHands = true;
    Instrument in;
    Log log;
    r.feed({}, 70);
    for (int i = 0; i < 115 * 5; i++) {
        r.feed(demoHands(i / 115.0), 1);
        const Hand h[2] = {r.tracker.hand(0), r.tracker.hand(1)};
        std::vector<uint32_t> out;
        in.update(h, r.t, s, out);
        log.add(out);
    }
    std::printf("demo: %d notes, %zu messages in 5 s\n", log.ons, log.all.size());
    CHECK(log.ons >= 6 && log.ons < 60);
    CHECK(log.all.size() > 100);
}

static double volume(const Mesh& m) {  // positive when the faces point outwards
    double v = 0;
    for (size_t t = 0; t < m.tri.size(); t += 3) {
        const float *a = &m.v[3 * m.tri[t]], *b = &m.v[3 * m.tri[t + 1]], *c = &m.v[3 * m.tri[t + 2]];
        v += a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) + a[2] * (b[0] * c[1] - b[1] * c[0]);
    }
    return v / 6;
}

// Scans the simulated jug and compares the model with its true shape. The Leap may stand
// either way up, and the turntable may turn either way.
static void scanDemo(bool upsideDown, bool reversed) {
    constexpr int kShots = 18;
    std::vector<uint8_t> frame;
    Averager avg;
    ScanImage bg[2], eye[2];
    const auto shoot = [&](float angle, bool object, uint32_t seed) {
        avg.reset();
        for (uint32_t i = 0; i < 4; i++) {
            renderDemoScan(angle, object, frame, seed * 8 + i);
            // Standing on its head, the device sees everything turned, by the other eye.
            if (upsideDown) std::reverse(frame.begin(), frame.end());
            avg.add(frame.data());
        }
        avg.get(eye[0], eye[1]);
        if (upsideDown) turnUpright(eye[0], eye[1]);
    };
    shoot(0, false, 1);
    bg[0] = eye[0];
    Calibration cal;
    if (upsideDown) {  // column 320 has become column 319
        for (Eye& e : cal.eye) e.cx = e.cy = -1;
        cal = turnUpright(cal);
    }
    std::vector<DepthView> views;
    RowAlignment rows;
    for (int i = 0; i < kShots; i++) {
        shoot((reversed ? -1.0f : 1.0f) * 360.0f * static_cast<float>(i) / kShots, true, static_cast<uint32_t>(i) + 2);
        if (!rows.measured) rows = measureRowAlignment(eye[0], eye[1]);
        views.push_back(computeDepth(eye[0], eye[1], bg[0], cal, rows, ScanOptions{}));
        views.back().angle = 360.0f * static_cast<float>(i) / kShots;
    }
    NEAR(rows.a, 1.5, 0.3);  // built into the simulated device
    const Axis3 axis = findAxis(views, cal);
    NEAR(axis.x, 25, 3);
    NEAR(axis.dist, 150, 4);
    CHECK(axis.direction == (reversed ? -1 : 1));
    CHECK(axis.cost < 0.08f);
    const Mesh m = fuseTurntable(views, cal, axis, 130);
    CHECK(m.tri.size() > 30000);
    std::vector<float> err;
    for (size_t i = 0; i < m.v.size(); i += 3) err.push_back(std::fabs(demoObjectSdf(m.v[i], m.v[i + 1], m.v[i + 2] + 28)));
    std::sort(err.begin(), err.end());
    if (err.empty()) return;
    std::printf("scan: %zu faces, error median %.2f mm, 95%% %.2f mm\n", m.tri.size() / 3, static_cast<double>(err[err.size() / 2]), static_cast<double>(err[err.size() * 95 / 100]));
    CHECK(err[err.size() / 2] < 1.0f);
    CHECK(err[err.size() * 95 / 100] < 2.5f);
    // Watertight and the right way out, as 3D printing needs.
    std::map<std::pair<uint32_t, uint32_t>, int> edges;
    for (size_t t = 0; t < m.tri.size(); t += 3)
        for (size_t k = 0; k < 3; k++) {
            const uint32_t a = m.tri[t + k], b = m.tri[t + (k + 1) % 3];
            edges[{std::min(a, b), std::max(a, b)}] += a < b ? 1 : -1;
        }
    int open = 0;
    for (const auto& e : edges) open += e.second != 0;
    CHECK(open == 0);
    CHECK(volume(m) > 30000);
    CHECK(toStl(m).size() == 84 + m.tri.size() / 3 * 50);
    const std::string ply = toPly(m);
    CHECK(ply.size() == ply.find("end_header\n") + 11 + m.v.size() / 3 * 15 + m.tri.size() / 3 * 13);

    const Mesh relief = meshFromView(views[0], cal);
    CHECK(relief.tri.size() > 600);
    double facing = 0;
    for (size_t t = 0; t < relief.tri.size(); t += 3) {
        const float *a = &relief.v[3 * relief.tri[t]], *b = &relief.v[3 * relief.tri[t + 1]], *c = &relief.v[3 * relief.tri[t + 2]];
        facing += (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    }
    CHECK(facing > 0);  // towards the viewer
}
static void testScanner() { scanDemo(false, false); }
static void testScannerReversed() { scanDemo(true, true); }

// With a name, runs just that group (ctest runs the groups in parallel).
int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    const auto group = [&](const char* name, void (*f)()) {
        if (only.empty() || only == name) f();
    };
    group("protocol", testProtocol);
    group("tracker", testTracker);
    group("tracker-start", testTrackerStart);
    group("instrument", testInstrument);
    group("end-to-end", testEndToEnd);
    group("scanner", testScanner);
    group("scanner-reversed", testScannerReversed);
    std::printf(g_failed ? "%d check(s) FAILED\n" : "core tests passed\n", g_failed);
    return g_failed != 0;
}
