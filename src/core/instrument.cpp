#include "instrument.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>

namespace leap {

const char* const kModeNames[] = {"Air synth", "Air chords", "Arpeggiator", "Air drums", "Controllers only"};
const char* const kModeHelp[] = {
    "Open your hand to play, close it to stop. Left-right picks the note.",
    "Open your hand to play a chord, close it to stop. Left-right picks the chord.",
    "Hold your hand open: the chord under it plays as a pattern. Raise it for more octaves.",
    "Hit downwards. Left-right picks the drum (MIDI channel 10). Harder hits are louder.",
    "No notes: every movement is a MIDI controller. Use Learn to assign them.",
};
const char* const kAxisNames[] = {"Left-right", "Height", "Forward-back", "Open hand", "Tilt"};
const char* const kNoteNames[] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
const std::vector<Scale> kScales = {
    {"Chromatic", {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}},
    {"Major", {0, 2, 4, 5, 7, 9, 11}},
    {"Minor", {0, 2, 3, 5, 7, 8, 10}},
    {"Major pentatonic", {0, 2, 4, 7, 9}},
    {"Minor pentatonic", {0, 3, 5, 7, 10}},
    {"Blues", {0, 3, 5, 6, 7, 10}},
    {"Dorian", {0, 2, 3, 5, 7, 9, 10}},
    {"Mixolydian", {0, 2, 4, 5, 7, 9, 10}},
    {"Harmonic minor", {0, 2, 3, 5, 7, 8, 11}},
    {"Whole tone", {0, 2, 4, 6, 8, 10}},
};

namespace {
struct Drum { int note; const char* name; };
constexpr Drum kDrums[] = {{36, "Kick"}, {38, "Snare"}, {42, "Hat"}, {46, "Open hat"}, {45, "Tom"}, {49, "Crash"}};
constexpr int kDrumCount = 6;

float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
int clampi(int v, int lo, int hi) { return std::min(hi, std::max(lo, v)); }
uint32_t msg(int status, int channel, int a, int b) {
    return static_cast<uint32_t>(status | (channel & 15)) | static_cast<uint32_t>(a & 127) << 8 |
           static_cast<uint32_t>(b & 127) << 16;
}
const std::vector<int>& steps(const Settings& s) {
    // Chords need seven notes to stack thirds on; smaller scales borrow their parent.
    if (s.mode == Mode::Chords || s.mode == Mode::Arp) {
        if (s.scale == 0 || s.scale == 3 || s.scale == 9) return kScales[1].steps;
        if (s.scale == 4 || s.scale == 5) return kScales[2].steps;
    }
    return kScales[static_cast<size_t>(clampi(s.scale, 0, static_cast<int>(kScales.size()) - 1))].steps;
}
int degree(const Settings& s, int n) {
    const auto& st = steps(s);
    const int len = static_cast<int>(st.size());
    return 12 * (s.octave + 1) + s.key + 12 * (n / len) + st[static_cast<size_t>(n % len)];
}
}  // namespace

Settings::Settings() {
    cc[0] = {kOff, 1, 74, kOff, kOff};
    cc[1] = {kOff, 71, 91, kOff, kPitchBend};  // nothing that can silence a synth by accident
}

std::string Settings::toIni() const {
    std::ostringstream o;
    o << "mode=" << static_cast<int>(mode) << "\nkey=" << key << "\nscale=" << scale << "\noctave=" << octave
      << "\noctaves=" << octaves << "\nchannel=" << channel << "\nbpm=" << bpm << "\ntwoHands=" << twoHands
      << "\ngrip=" << grip << "\nexposure=" << exposure << "\nautoExposure=" << autoExposure
      << "\nflipX=" << tracker.flipX << "\nflipZ=" << tracker.flipZ
      << "\nsmoothing=" << static_cast<int>(std::lround(tracker.smoothing * 100)) << "\nbrightRoom=" << tracker.alternateLeds
      << "\noutput=" << output << "\n";
    for (int r = 0; r < 2; r++)
        for (int a = 0; a < kAxes; a++) o << "cc" << r << a << "=" << cc[r][a] << "\n";
    return o.str();
}

void Settings::fromIni(const std::string& text) {
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        const int n = std::atoi(v.c_str());
        if (k == "mode") mode = static_cast<Mode>(clampi(n, 0, static_cast<int>(Mode::Count) - 1));
        else if (k == "key") key = clampi(n, 0, 11);
        else if (k == "scale") scale = clampi(n, 0, static_cast<int>(kScales.size()) - 1);
        else if (k == "octave") octave = clampi(n, 0, 7);
        else if (k == "octaves") octaves = clampi(n, 1, 4);
        else if (k == "channel") channel = clampi(n, 1, 16);
        else if (k == "bpm") bpm = clampi(n, 40, 240);
        else if (k == "twoHands") twoHands = n != 0;
        else if (k == "grip") grip = clampi(n, 10, 90);
        else if (k == "exposure") exposure = clampi(n, 50, 4000);
        else if (k == "autoExposure") autoExposure = n != 0;
        else if (k == "flipX") tracker.flipX = n != 0;
        else if (k == "flipZ") tracker.flipZ = n != 0;
        else if (k == "smoothing") tracker.smoothing = static_cast<float>(clampi(n, 0, 100)) / 100;
        else if (k == "brightRoom") tracker.alternateLeds = n != 0;
        else if (k == "output") output = v;
        else if (k.size() == 4 && k.compare(0, 2, "cc") == 0) {
            const int r = k[2] - '0', a = k[3] - '0';
            if (r >= 0 && r < 2 && a >= 0 && a < kAxes) cc[r][a] = clampi(n, kOff, kPitchBend);
        }
    }
}

int Instrument::zones(const Settings& s) {
    switch (s.mode) {
        case Mode::Controllers: return 0;
        case Mode::Drums: return kDrumCount;
        case Mode::Chords:
        case Mode::Arp: return static_cast<int>(steps(s).size()) + 1;
        default: return static_cast<int>(steps(s).size()) * s.octaves + 1;
    }
}

int Instrument::zoneNote(const Settings& s, int zone) {
    return s.mode == Mode::Drums ? kDrums[clampi(zone, 0, kDrumCount - 1)].note : clampi(degree(s, zone), 0, 127);
}

std::string Instrument::zoneName(const Settings& s, int zone) {
    if (s.mode == Mode::Drums) return kDrums[clampi(zone, 0, kDrumCount - 1)].name;
    const int n = zoneNote(s, zone);
    std::string name = kNoteNames[n % 12];
    if (s.mode == Mode::Chords || s.mode == Mode::Arp) {
        const int third = degree(s, zone + 2) - degree(s, zone), fifth = degree(s, zone + 4) - degree(s, zone);
        return name + (third == 3 ? (fifth == 6 ? "dim" : "m") : fifth == 8 ? "aug" : "");
    }
    return name + std::to_string(n / 12 - 1);
}

std::vector<int> Instrument::chord(const Settings& s, int zone) const {
    std::vector<int> n = {degree(s, zone), degree(s, zone + 2), degree(s, zone + 4), degree(s, zone) + 12};
    n.erase(std::remove_if(n.begin(), n.end(), [](int v) { return v < 0 || v > 127; }), n.end());
    return n;
}

void Instrument::on(int note, int velocity, int channel, std::vector<uint32_t>& out) {
    out.push_back(msg(0x90, channel, note, clampi(velocity, 1, 127)));
    held_.push_back(note);
    heldChannel_ = channel;
}

void Instrument::off(std::vector<uint32_t>& out) {
    for (int n : held_) out.push_back(msg(0x80, heldChannel_, n, 0));
    held_.clear();
}

void Instrument::allOff(std::vector<uint32_t>& out) {
    off(out);
    out.push_back(msg(0xB0, heldChannel_, 123, 0));
    gate_ = striking_ = false;
    zone_ = -1;
}

void Instrument::update(const Hand hands[2], double t, const Settings& s, std::vector<uint32_t>& out) {
    // Give each new hand a job: play, or only control.
    for (int i = 0; i < 2; i++) {
        if (!hands[i].present) {
            role_[i] = -1, seenId_[i] = 0;
        } else if (hands[i].id != seenId_[i]) {
            seenId_[i] = hands[i].id;
            int want = s.twoHands ? (hands[i].x >= 0 ? 0 : 1) : 0;
            if (role_[1 - i] == want) want = 1 - want;
            role_[i] = want;
        }
    }
    const Hand* by[2] = {nullptr, nullptr};
    for (int i = 0; i < 2; i++)
        if (role_[i] >= 0) by[role_[i]] = &hands[i];
    for (int r = 0; r < 2; r++) {
        active_[r] = by[r] != nullptr;
        if (!by[r]) continue;
        const Hand& h = *by[r];
        value_[r] = {clamp01((h.x + kReachX) / (2 * kReachX)), clamp01((h.y - kLow) / (kHigh - kLow)),
                     clamp01((h.z + kReachZ) / (2 * kReachZ)), clamp01(h.open),
                     clamp01((h.roll + kReachRoll) / (2 * kReachRoll))};
    }
    if (s.mode != lastMode_) {
        allOff(out);
        lastMode_ = s.mode;
    }
    if (learning(t)) off(out), gate_ = false;
    else play(by[0], t, s, out);
    controllers(t, s, out);
}

void Instrument::play(const Hand* h, double t, const Settings& s, std::vector<uint32_t>& out) {
    const int n = zones(s), ch = s.mode == Mode::Drums ? 9 : s.channel - 1;
    if (!held_.empty() && ch != heldChannel_) off(out);
    if (s.mode == Mode::Drums && !held_.empty() && t > drumOff_) off(out);
    if (!h || n == 0) {
        off(out);
        gate_ = striking_ = false;
        zone_ = -1;
        return;
    }

    // Which note is under the hand. Sticky, so a hand on a border does not flutter.
    const float pos = value_[0][kAxisX] * static_cast<float>(n);
    const int raw = clampi(static_cast<int>(pos), 0, n - 1);
    const bool moved = zone_ < 0 || zone_ >= n || pos < static_cast<float>(zone_) - 0.2f || pos > static_cast<float>(zone_) + 1.2f;
    if (moved) zone_ = raw;

    if (s.mode == Mode::Drums) {
        // A hit is a fast move down that starts to slow; its peak speed is the velocity.
        constexpr float kFast = 380;
        if (h->vy < -kFast) {
            striking_ = true;
            strikePeak_ = std::max(strikePeak_, -h->vy);
        }
        if (striking_ && -h->vy < 0.7f * strikePeak_) {
            if (t - lastHit_ > 0.09) {
                off(out);
                on(kDrums[zone_].note, static_cast<int>(35 + 92 * clamp01((strikePeak_ - kFast) / 1300)), ch, out);
                lastHit_ = t;
                drumOff_ = t + 0.08;
            }
            striking_ = false;
            strikePeak_ = 0;
        }
        return;
    }

    // Open hand = sound, with a dead band.
    const float open = value_[0][kAxisOpen], threshold = static_cast<float>(s.grip) / 100;
    const bool was = gate_;
    gate_ = open > (gate_ ? threshold - 0.12f : threshold + 0.05f);
    if (gate_ != was) gateSince_ = t;
    if (!gate_) {
        off(out);
        return;
    }
    const int velocity = static_cast<int>(70 + 50 * value_[0][kAxisHeight]);

    if (s.mode == Mode::Arp) {
        if (!was) nextStep_ = t, step_ = 0;
        if (t < nextStep_) return;
        const std::vector<int> c = chord(s, zone_);
        const int octs = 1 + static_cast<int>(value_[0][kAxisHeight] * 2.99f);
        const int len = 3 * octs, i = step_++ % std::max(1, 2 * len - 2);
        const int k = i < len ? i : 2 * len - 2 - i;  // up and down
        off(out);
        const int note = c[static_cast<size_t>(k % 3) % c.size()] + 12 * (k / 3);
        if (note <= 127) on(note, velocity, ch, out);
        const double period = 15.0 / s.bpm;
        nextStep_ += period;
        if (nextStep_ < t) nextStep_ = t + period;
        return;
    }
    const std::vector<int> want = s.mode == Mode::Chords ? chord(s, zone_) : std::vector<int>{zoneNote(s, zone_)};
    if (held_ == want) return;
    // New notes before releasing the old ones, so mono synths glide.
    const std::vector<int> old = held_;
    held_.clear();
    for (int note : old)
        if (std::find(want.begin(), want.end(), note) != want.end()) held_.push_back(note);
    for (int note : want)
        if (std::find(old.begin(), old.end(), note) == old.end()) on(note, velocity, ch, out);
    for (int note : old)
        if (std::find(want.begin(), want.end(), note) == want.end()) out.push_back(msg(0x80, ch, note, 0));
    held_ = want;
    heldChannel_ = ch;
}

void Instrument::controllers(double t, const Settings& s, std::vector<uint32_t>& out) {
    if (!sentInit_) {
        for (auto& r : sent_) r.fill(-1);
        sentInit_ = true;
    }
    for (int r = 0; r < 2; r++)
        for (int a = 0; a < kAxes; a++) {
            const int target = s.cc[r][a];
            const bool isLearn = learning(t) && r == learnRole_ && a == learnAxis_;
            if (target == kOff || (learning(t) && !isLearn)) continue;
            float v = value_[r][a];
            if (isLearn) v = 0.5f + 0.5f * static_cast<float>(std::sin((learnUntil_ - t) * 4));
            else if (!active_[r]) {
                // Controllers stay where the hand left them; pitch bend springs back.
                if (target != kPitchBend || sent_[r][a] < 0) continue;
                v = 0.5f;
            }
            if (target == kPitchBend) {
                float b = v * 2 - 1;  // small dead zone in the middle
                b = std::fabs(b) < 0.12f ? 0 : (b - (b > 0 ? 0.12f : -0.12f)) / 0.88f;
                const int bend = clampi(8192 + static_cast<int>(std::lround(b * 8191)), 0, 16383);
                if (sent_[r][a] >= 0 && std::abs(bend - sent_[r][a]) < 24 && !(bend == 8192 && sent_[r][a] != 8192)) continue;
                sent_[r][a] = bend;
                out.push_back(msg(0xE0, s.channel - 1, bend & 127, bend >> 7));
            } else {
                // Half a step of hysteresis keeps a still hand silent.
                const float f = v * 127;
                if (sent_[r][a] >= 0 && std::fabs(f - static_cast<float>(sent_[r][a])) < 0.75f) continue;
                const int c = clampi(static_cast<int>(std::lround(f)), 0, 127);
                if (c == sent_[r][a]) continue;
                sent_[r][a] = c;
                out.push_back(msg(0xB0, s.channel - 1, target, c));
            }
        }
}

}  // namespace leap
