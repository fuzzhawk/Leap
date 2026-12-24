// Streams the Leap through Windows' built-in USB camera driver, using DirectShow.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../core/leap_protocol.h"

struct IBaseFilter;

struct Frame {
    std::vector<uint8_t> data;  // 640 x height x 2, eyes interleaved
    int height = 0;
    double time = 0;            // seconds, from now()
    uint32_t number = 0;
};

double now();  // seconds, high resolution

class LeapCamera {
public:
    enum class State { Stopped, NotFound, Opening, Streaming, NoVideo, Failed };
    // Returns the camera's DirectShow filter with a reference, or null. Replaceable for tests.
    using Finder = std::function<IBaseFilter*()>;

    explicit LeapCamera(Finder finder = nullptr);
    ~LeapCamera();
    void start();
    void stop();

    // Newest frame, waiting up to timeoutMs for one that `out` does not already hold.
    bool waitFrame(Frame& out, int timeoutMs);

    void setExposure(int us) { exposure_ = us; }
    void setAlternateLeds(bool on) { alternate_ = on; }
    void setHeight(int h) { height_ = h; }  // 240 (fast) or 480 (sharp); reopens the stream

    State state() const { return state_; }
    std::string message() const;
    leap::Calibration calibration() const;
    double fps() const { return fps_; }

    void deliver(const uint8_t* data, size_t size);  // called by the stream

private:
    void run();
    bool session(int attempt);  // one open-stream-close cycle; true if frames arrived
    void setState(State s, const std::string& text);
    bool sleepFor(int ms);      // false when stopping

    Finder finder_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<int> exposure_{500}, height_{240}, openHeight_{240};
    std::atomic<bool> alternate_{false};
    std::atomic<State> state_{State::Stopped};
    std::atomic<double> fps_{0};
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::string message_;
    leap::Calibration calibration_;
    Frame latest_;
    std::vector<uint8_t> spare_;
    double lastFrame_ = 0;
    uint32_t count_ = 0;
    bool wrongSizeLogged_ = false;
};

// What Windows knows about the Leap and the cameras, for messages and the report.
struct UsbInfo {
    bool present = false;
    bool cameraDriver = false;  // Windows' own usbvideo driver is in charge
    int problem = 0;            // Device Manager problem code
    std::string text;
};
UsbInfo leapUsbInfo();
std::string cameraList();
bool cameraAccessDenied();  // Settings > Privacy > Camera is off
