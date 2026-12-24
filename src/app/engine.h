// The app without its window: reads the Leap (or a stand-in), and plays or scans.
#pragma once
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../core/instrument.h"
#include "../core/scanner.h"
#include "../core/tracker.h"
#include "camera.h"
#include "midi_out.h"

enum class Page { Play, Scan };
enum class Source { Leap, Demo, Mouse };

struct ScanSettings {
    int shots = 24;       // per full turn
    int exposure = 900;   // microseconds
    bool upsideDown = false;
    leap::ScanOptions range;
};

// What the window shows; a copy is taken for every repaint.
struct PlayView {
    std::vector<uint8_t> image, mask;  // 320 x 240
    leap::Hand hands[2];
    int role[2] = {-1, -1};
    float axis[2][leap::kAxes] = {};
    bool active[2] = {false, false};
    std::vector<int> sounding;
    int zone = -1;
    double sinceHit = 99;
    bool learningBackground = false, learningCc = false;
};
struct ScanView {
    std::vector<uint8_t> image;        // 640 x 480, live
    std::vector<uint8_t> mask;         // of the last shot
    std::vector<float> depth;
    std::vector<uint32_t> shotAngles;  // taken so far, degrees
    std::shared_ptr<const leap::Mesh> mesh;
    std::string message;
    float progress = -1;               // 0..1 while building
    bool haveBackground = false, capturing = false;
    uint32_t meshVersion = 0;
};

class Engine {
public:
    Engine();
    ~Engine();
    void start();
    void stop();

    void setPage(Page p) { page_ = p; }
    void setSource(Source s);
    Source source() const { return source_; }
    void setSettings(const leap::Settings& s);
    void setScanSettings(const ScanSettings& s);
    void setMouse(float x, float y, float wheel, bool down, bool inside);
    void learnController(int role, int axis);
    void relearnBackground() { relearn_ = true; }

    enum class ScanCommand { Background, Shot, Relief, Build, Reset };
    void scan(ScanCommand c);

    void view(PlayView& out);
    void view(ScanView& out);
    std::string status();       // about the Leap
    std::string midiStatus();
    bool leapStreaming() const { return camera_.state() == LeapCamera::State::Streaming; }
    uint64_t messagesSent() const { return sent_; }

private:
    void run();
    void play(double t);
    void scanStep(double t);
    void finishCapture();
    void build(bool relief);
    void say(const std::string& s);
    leap::Calibration calibration() const;

    LeapCamera camera_;
    MidiOut midi_;
    std::string midiError_, openOutput_;
    std::thread thread_, builder_;
    std::atomic<bool> stop_{false}, relearn_{false}, building_{false};
    std::atomic<Page> page_{Page::Play};
    std::atomic<Source> source_{Source::Leap};
    std::atomic<uint64_t> sent_{0};
    std::mutex mutex_;  // everything below
    leap::Settings settings_;
    ScanSettings scanSettings_;
    PlayView playView_;
    ScanView scanView_;
    struct { float x = 0.5f, y = 0.5f, wheel = 0; bool down = false, inside = false; } mouse_;
    int learnRole_ = -1, learnAxis_ = 0;
    std::vector<ScanCommand> commands_;

    // Engine thread only.
    leap::Tracker tracker_;
    leap::Instrument instrument_;
    Frame frame_;
    std::vector<uint8_t> simFrame_;
    uint32_t simSeed_ = 1;
    int exposure_ = 500;
    double lastExposure_ = 0, lastHand_ = 0, demoStart_ = 0, lastTick_ = 0;
    leap::Euro mouseFilter_;
    leap::Averager averager_;
    ScanCommand capture_ = ScanCommand::Shot;
    int skip_ = 0;
    bool capturing_ = false;
    leap::ScanImage background_[2];
    struct Shot { leap::ScanImage eye[2]; float angle; };
    std::vector<Shot> shots_;
    Page lastPage_ = Page::Play;
};
