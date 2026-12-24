#include "engine.h"

#include <windows.h>
#include <algorithm>
#include <cmath>

#include "../core/simulator.h"
#include "log.h"

using namespace leap;

namespace {
constexpr int kAverageFrames = 16;
}

Engine::Engine() = default;
Engine::~Engine() { stop(); }

void Engine::start() {
    stop_ = false;
    camera_.start();
    thread_ = std::thread([this] { run(); });
}

void Engine::stop() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    if (builder_.joinable()) builder_.join();
    camera_.stop();
}

void Engine::setSource(Source s) {
    source_ = s;
    relearn_ = true;
}

void Engine::setSettings(const Settings& s) {
    std::lock_guard<std::mutex> l(mutex_);
    if (settings_.exposure != s.exposure || !s.autoExposure) lastHand_ = 0;
    settings_ = s;
}

void Engine::setScanSettings(const ScanSettings& s) {
    std::lock_guard<std::mutex> l(mutex_);
    scanSettings_ = s;
}

void Engine::setMouse(float x, float y, float wheel, bool down, bool inside) {
    std::lock_guard<std::mutex> l(mutex_);
    mouse_ = {x, y, wheel, down, inside};
}

void Engine::learnController(int role, int axis) {
    std::lock_guard<std::mutex> l(mutex_);
    learnRole_ = role, learnAxis_ = axis;
}

void Engine::scan(ScanCommand c) {
    std::lock_guard<std::mutex> l(mutex_);
    commands_.push_back(c);
}

void Engine::view(PlayView& out) {
    std::lock_guard<std::mutex> l(mutex_);
    out = playView_;
}

void Engine::view(ScanView& out) {
    std::lock_guard<std::mutex> l(mutex_);
    out = scanView_;
}

Calibration Engine::calibration() const { return source_ == Source::Demo ? Calibration{} : camera_.calibration(); }

std::string Engine::status() {
    if (source_ == Source::Demo) return page_ == Page::Play ? "Demo: simulated hands" : "Demo: simulated object";
    if (source_ == Source::Mouse && page_ == Page::Play) return "Mouse: move over the picture, hold the left button to open the hand";
    std::string s = camera_.message();
    if (camera_.state() == LeapCamera::State::Streaming) {
        char b[96];
        wsprintfA(b, ", %d pictures per second%s", static_cast<int>(camera_.fps() + 0.5), camera_.calibration().fromDevice ? "" : " (no lens calibration)");
        s += b;
    }
    return s;
}

std::string Engine::midiStatus() {
    std::lock_guard<std::mutex> l(mutex_);
    if (!midiError_.empty()) return midiError_;
    const int n = midi_.listeners();
    std::string s = "MIDI: " + std::to_string(sent_) + " messages sent";
    if (n >= 0) s += n == 0 ? ", no program is listening yet" : ", " + std::to_string(n) + (n == 1 ? " program listening" : " programs listening");
    return s;
}

void Engine::run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    timeBeginPeriod(1);
    demoStart_ = now();
    while (!stop_) {
        {
            std::lock_guard<std::mutex> l(mutex_);
            if (openOutput_ != settings_.output) {
                openOutput_ = settings_.output;
                midiError_ = midi_.open(openOutput_);
                applog::add("MIDI output \"" + openOutput_ + "\": " + (midiError_.empty() ? "open" : midiError_));
            }
        }
        const Page p = page_;
        if (p != lastPage_) {
            lastPage_ = p;
            relearn_ = true;
            capturing_ = false;
            std::vector<uint32_t> out;
            instrument_.allOff(out);
            midi_.send(out);
        }
        const bool scanning = p == Page::Scan;
        camera_.setHeight(scanning ? kScanH : kH);
        bool alternate;
        {
            std::lock_guard<std::mutex> l(mutex_);
            alternate = !scanning && settings_.tracker.alternateLeds;
            if (scanning) camera_.setExposure(scanSettings_.exposure);
        }
        camera_.setAlternateLeds(alternate);

        const double t = now();
        if (source_ == Source::Leap || (scanning && source_ == Source::Mouse)) {
            if (!camera_.waitFrame(frame_, 20)) {
                // Nothing arriving: let sounding notes stop.
                if (!scanning) {
                    if (t - frame_.time > 0.2) play(t);
                } else {
                    scanStep(t);
                }
                continue;
            }
        } else {
            const double period = scanning ? 0.1 : source_ == Source::Demo ? 1 / 60.0 : 1 / 125.0;
            if (t - lastTick_ < period) {
                Sleep(1);
                continue;
            }
            lastTick_ = t;
        }
        if (scanning) scanStep(t);
        else play(t);
    }
    std::vector<uint32_t> out;
    instrument_.allOff(out);
    midi_.send(out);
    timeEndPeriod(1);
}

void Engine::play(double t) {
    Settings s;
    decltype(mouse_) mouse;
    int learnRole, learnAxis;
    {
        std::lock_guard<std::mutex> l(mutex_);
        s = settings_;
        mouse = mouse_;
        learnRole = learnRole_, learnAxis = learnAxis_;
        learnRole_ = -1;
    }
    if (relearn_.exchange(false)) {
        tracker_.relearnBackground();
        demoStart_ = t;
    }
    if (learnRole >= 0) instrument_.learn(learnRole, learnAxis, t);

    Hand hands[2];
    const Source src = source_;
    if (src == Source::Mouse) {
        if (mouse.inside) {
            Hand& h = hands[0];
            h.present = true, h.id = 1;
            h.x = (mouse.x * 2 - 1) * kReachX;
            h.y = kHigh - mouse.y * (kHigh - kLow);
            h.z = std::max(-kReachZ, std::min(kReachZ, mouse.wheel));
            h.open = mouse.down ? 1.0f : 0.0f;
            mouseFilter_(h.y, 0.008f, 20, 0.05f, 14);
            h.vy = mouseFilter_.rate();
        } else {
            mouseFilter_.reset();
        }
    } else if (src == Source::Demo) {
        tracker_.setCalibration(Calibration{});
        TrackerOptions o = s.tracker;
        o.alternateLeds = false;
        std::vector<SimHand> sim;
        if (!tracker_.learning()) sim = demoHands(t - demoStart_);
        renderSim(sim, simFrame_, simSeed_++);
        tracker_.process(simFrame_.data(), kSimH, t, o);
        for (int i = 0; i < 2; i++) hands[i] = tracker_.hand(i);
    } else if (t - frame_.time < 0.2 && frame_.height == kH) {
        tracker_.setCalibration(camera_.calibration());
        if (tracker_.process(frame_.data.data(), frame_.height, frame_.time, s.tracker))
            for (int i = 0; i < 2; i++) hands[i] = tracker_.hand(i);
        else
            return;

        // Keep the nearest hand well lit but not washed out; go back when it leaves.
        const float level = tracker_.handBrightness();
        int want = exposure_;
        if (level > 0) lastHand_ = t;
        if (!s.autoExposure || (t - lastHand_ > 1 && !tracker_.learning())) want = s.exposure;
        else if (level > 0 && t - lastExposure_ > 0.15) want = level > 215 ? exposure_ * 85 / 100 : level < 95 ? exposure_ * 118 / 100 : exposure_;
        want = std::max(60, std::min(4000, want));
        if (s.autoExposure) want = std::min(want, std::max(s.exposure, 1500));
        if (want != exposure_) {
            tracker_.scaleBackground(std::sqrt(static_cast<float>(want) / static_cast<float>(exposure_)));
            exposure_ = want;
            lastExposure_ = t;
        }
        camera_.setExposure(exposure_);
    }

    std::vector<uint32_t> out;
    instrument_.update(hands, t, s, out);
    midi_.send(out);
    sent_ += out.size();

    std::lock_guard<std::mutex> l(mutex_);
    PlayView& v = playView_;
    if (src == Source::Mouse) v.image.clear(), v.mask.clear();
    else v.image = tracker_.image(), v.mask = tracker_.mask();
    for (int i = 0; i < 2; i++) {
        v.hands[i] = hands[i];
        v.role[i] = instrument_.roleOf(i);
        v.active[i] = instrument_.roleActive(i);
        for (int a = 0; a < kAxes; a++) v.axis[i][a] = instrument_.axisValue(i, a);
    }
    v.sounding = instrument_.sounding();
    v.zone = instrument_.zone();
    v.sinceHit = t - instrument_.lastHit();
    v.learningBackground = src != Source::Mouse && tracker_.learning();
    v.learningCc = instrument_.learning(t);
}

void Engine::say(const std::string& s) {
    std::lock_guard<std::mutex> l(mutex_);
    scanView_.message = s;
    applog::add("Scan: " + s);
}

void Engine::scanStep(double) {
    ScanSettings s;
    std::vector<ScanCommand> commands;
    {
        std::lock_guard<std::mutex> l(mutex_);
        s = scanSettings_;
        commands.swap(commands_);
    }
    const float stepDeg = 360.0f / static_cast<float>(s.shots);
    for (ScanCommand c : commands) {
        if (building_) continue;
        switch (c) {
            case ScanCommand::Background:
            case ScanCommand::Shot:
            case ScanCommand::Relief:
                if (source_ != Source::Demo && !leapStreaming()) {
                    say("The Leap is not sending pictures yet.");
                    break;
                }
                if (c == ScanCommand::Shot && static_cast<int>(shots_.size()) >= s.shots) {
                    say("That is a full turn. Press Build model.");
                    break;
                }
                capture_ = c;
                capturing_ = true;
                skip_ = 3;  // pictures already on their way when the button was pressed
                averager_.reset();
                break;
            case ScanCommand::Build:
                if (shots_.size() < 6) say("Take at least 6 shots around the object first.");
                else build(false);
                break;
            case ScanCommand::Reset: {
                shots_.clear();
                std::lock_guard<std::mutex> l(mutex_);
                scanView_.mesh.reset();
                scanView_.mask.clear();
                scanView_.depth.clear();
                scanView_.shotAngles.clear();
                scanView_.message = "Started over.";
                break;
            }
        }
    }

    const uint8_t* data = nullptr;
    if (source_ == Source::Demo) {
        const float angle = static_cast<float>(shots_.size()) * stepDeg;
        renderDemoScan(angle, !(capturing_ && capture_ == ScanCommand::Background), simFrame_, simSeed_++);
        data = simFrame_.data();
    } else if (frame_.height == kScanH && now() - frame_.time < 0.5) {
        data = frame_.data.data();
    }
    if (!data) return;

    if (capturing_ && skip_-- <= 0) {
        averager_.add(data);
        if (averager_.count() >= (source_ == Source::Demo ? 5 : kAverageFrames)) finishCapture();
    }
    std::lock_guard<std::mutex> l(mutex_);
    scanView_.capturing = capturing_;
    scanView_.image.resize(static_cast<size_t>(kScanW) * kScanH);
    const size_t n = scanView_.image.size();
    if (s.upsideDown && source_ != Source::Demo)
        for (size_t i = 0; i < n; i++) scanView_.image[n - 1 - i] = data[2 * i + 1];
    else
        for (size_t i = 0; i < n; i++) scanView_.image[i] = data[2 * i];
}

void Engine::finishCapture() {
    capturing_ = false;
    ScanSettings s;
    {
        std::lock_guard<std::mutex> l(mutex_);
        s = scanSettings_;
    }
    const bool turn = s.upsideDown && source_ != Source::Demo;
    Shot shot;
    averager_.get(shot.eye[0], shot.eye[1]);
    if (turn) turnUpright(shot.eye[0], shot.eye[1]);
    if (capture_ == ScanCommand::Background) {
        background_[0] = shot.eye[0], background_[1] = shot.eye[1];
        {
            std::lock_guard<std::mutex> l(mutex_);
            scanView_.haveBackground = true;
        }
        say("Empty scene stored. Put the object on the turntable.");
        return;
    }
    if (capture_ == ScanCommand::Relief) shots_.clear();
    shot.angle = 360.0f * static_cast<float>(shots_.size()) / static_cast<float>(s.shots);
    const Calibration cal = turn ? turnUpright(calibration()) : calibration();
    const DepthView d = computeDepth(shot.eye[0], shot.eye[1], background_[0], cal, measureRowAlignment(shot.eye[0], shot.eye[1]), s.range);
    shots_.push_back(std::move(shot));
    {
        std::lock_guard<std::mutex> l(mutex_);
        scanView_.mask = d.mask;
        scanView_.depth = d.depth;
        scanView_.shotAngles.clear();
        for (const Shot& q : shots_) scanView_.shotAngles.push_back(static_cast<uint32_t>(std::lround(q.angle)));
        if (capture_ == ScanCommand::Shot) scanView_.mesh.reset();
    }
    MessageBeep(MB_OK);
    const int percent = d.object ? 100 * d.valid / d.object : 0;
    if (d.object < 700) {
        say("No object found in that shot. Check the distance range, or raise the exposure.");
    } else if (capture_ == ScanCommand::Relief) {
        build(true);
    } else {
        const int n = static_cast<int>(shots_.size());
        say("Shot " + std::to_string(n) + " of " + std::to_string(s.shots) + ": depth found on " + std::to_string(percent) + "% of the object. " +
            (n == s.shots ? "Full turn done: press Build model." : "Turn it " + std::to_string(static_cast<int>(std::lround(360.0 / s.shots))) + " degrees."));
    }
}

void Engine::build(bool relief) {
    if (builder_.joinable()) builder_.join();
    building_ = true;
    ScanSettings s;
    {
        std::lock_guard<std::mutex> l(mutex_);
        s = scanSettings_;
        scanView_.progress = 0;
    }
    const Calibration cal = s.upsideDown && source_ != Source::Demo ? turnUpright(calibration()) : calibration();
    builder_ = std::thread([this, relief, s, cal, shots = shots_, bg = background_[0]] {
        const auto progress = [this](float p) {
            std::lock_guard<std::mutex> l(mutex_);
            scanView_.progress = p;
        };
        auto mesh = std::make_shared<Mesh>();
        std::string text;
        RowAlignment rows;
        for (const Shot& q : shots) {  // the first shot with enough detail settles it
            rows = measureRowAlignment(q.eye[0], q.eye[1]);
            if (rows.measured) break;
        }
        if (relief) {
            *mesh = meshFromView(computeDepth(shots[0].eye[0], shots[0].eye[1], bg, cal, rows, s.range), cal);
            text = "Relief of one side ready.";
        } else {
            std::vector<DepthView> views;
            for (size_t i = 0; i < shots.size() && !stop_; i++) {
                views.push_back(computeDepth(shots[i].eye[0], shots[i].eye[1], bg, cal, rows, s.range));
                views.back().angle = shots[i].angle;
                if (views.back().object < 700) views.pop_back();
                progress(0.4f * static_cast<float>(i + 1) / static_cast<float>(shots.size()));
            }
            if (stop_) return;
            const Axis3 axis = findAxis(views, cal);
            progress(0.5f);
            *mesh = fuseTurntable(views, cal, axis, 170, [&](float p) { progress(0.5f + 0.5f * p); });
            char b[160];
            sprintf_s(b, "Turntable axis found %.0f mm away. Views disagree by %.0f%%%s.", static_cast<double>(axis.dist), static_cast<double>(axis.cost * 100),
                      axis.cost > 0.16f ? " - that is a lot: check the turning angle, and that only the object moves" : "");
            text = b;
        }
        if (mesh->tri.size() < 300) {
            text = "Could not build a model from these shots. " + text;
            mesh.reset();
        } else {
            float lo[3], hi[3];
            mesh->bounds(lo, hi);
            char b[96];
            sprintf_s(b, " Size %.0f x %.0f x %.0f mm.", static_cast<double>(hi[0] - lo[0]), static_cast<double>(hi[1] - lo[1]), static_cast<double>(hi[2] - lo[2]));
            text += b;
        }
        say(text);
        std::lock_guard<std::mutex> l(mutex_);
        scanView_.mesh = mesh;
        scanView_.meshVersion++;
        scanView_.progress = -1;
        building_ = false;
    });
}
