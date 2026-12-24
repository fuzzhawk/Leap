// Turns tracked hands into MIDI messages.
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "tracker.h"

namespace leap {

enum class Mode { Synth, Chords, Arp, Drums, Controllers, Count };
enum Axis { kAxisX, kAxisHeight, kAxisDepth, kAxisOpen, kAxisRoll, kAxes };
constexpr int kOff = -1, kPitchBend = 128;  // besides CC numbers 0..127

extern const char* const kModeNames[];
extern const char* const kModeHelp[];
extern const char* const kAxisNames[];
extern const char* const kNoteNames[];
struct Scale { const char* name; std::vector<int> steps; };
extern const std::vector<Scale> kScales;

struct Settings {
    Mode mode = Mode::Synth;
    int key = 0;           // 0 = C
    int scale = 4;         // index into kScales
    int octave = 3;        // of the lowest note
    int octaves = 2;       // playing range
    int channel = 1;       // 1..16
    int bpm = 110;         // arpeggiator
    bool twoHands = false; // right hand plays, left hand only controls
    int grip = 50;         // how far the hand must open to play a note, percent
    int exposure = 500;    // microseconds
    bool autoExposure = true;
    TrackerOptions tracker;
    std::array<std::array<int, kAxes>, 2> cc{};  // [playing hand, other hand][axis]
    std::string output = "LeapMIDI";             // MIDI port name

    Settings();
    std::string toIni() const;
    void fromIni(const std::string& text);
};

class Instrument {
public:
    // Appends MIDI messages (status | data1 << 8 | data2 << 16) for this frame.
    void update(const Hand hands[2], double timeSec, const Settings& s, std::vector<uint32_t>& out);
    void allOff(std::vector<uint32_t>& out);
    // For a few seconds send only this controller, moving, so a DAW's "MIDI learn" catches it.
    void learn(int role, int axis, double timeSec) { learnRole_ = role, learnAxis_ = axis, learnUntil_ = timeSec + 4; }
    bool learning(double timeSec) const { return timeSec < learnUntil_; }

    // For display.
    int roleOf(int slot) const { return role_[slot]; }        // 0 plays, 1 controls, -1 none
    float axisValue(int role, int axis) const { return value_[role][axis]; }  // 0..1
    bool roleActive(int role) const { return active_[role]; }
    const std::vector<int>& sounding() const { return held_; }
    static int zones(const Settings& s);
    static std::string zoneName(const Settings& s, int zone);
    static int zoneNote(const Settings& s, int zone);
    int zone() const { return zone_; }
    double lastHit() const { return lastHit_; }

private:
    void on(int note, int velocity, int channel, std::vector<uint32_t>& out);
    void off(std::vector<uint32_t>& out);
    void play(const Hand* h, double t, const Settings& s, std::vector<uint32_t>& out);
    void controllers(double t, const Settings& s, std::vector<uint32_t>& out);
    std::vector<int> chord(const Settings& s, int zone) const;

    int role_[2] = {-1, -1};
    int seenId_[2] = {0, 0};
    std::array<std::array<float, kAxes>, 2> value_{};
    std::array<std::array<int, kAxes>, 2> sent_{};
    bool active_[2] = {false, false};
    std::vector<int> held_;
    int heldChannel_ = 0;
    int zone_ = -1;
    bool gate_ = false;
    double gateSince_ = 0;
    float strikePeak_ = 0;
    bool striking_ = false;
    double lastHit_ = -10, nextStep_ = 0, drumOff_ = 0;
    int step_ = 0;
    double learnUntil_ = -1;
    int learnRole_ = 0, learnAxis_ = 0;
    Mode lastMode_ = Mode::Synth;
    bool sentInit_ = false;
};

constexpr float kReachX = 170, kLow = 90, kHigh = 380, kReachZ = 110, kReachRoll = 45;  // playing space, mm and degrees

}  // namespace leap
