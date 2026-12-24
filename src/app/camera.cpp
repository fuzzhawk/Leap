#include "camera.h"

#include <windows.h>
#include <cfgmgr32.h>
#include <dshow.h>
#include <dvdmedia.h>
#include <mmsystem.h>
#include <setupapi.h>
#include <algorithm>
#include <cstdio>
#include <cstring>

#include "log.h"
#include "qedit_min.h"

namespace {

constexpr wchar_t kUsbId[] = L"vid_f182";

template <class T>
class Com {
public:
    Com() = default;
    explicit Com(T* p) : p_(p) {}
    ~Com() { reset(); }
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    void reset(T* p = nullptr) {
        if (p_) p_->Release();
        p_ = p;
    }
    T** out() { reset(); return &p_; }
    void** outv() { reset(); return reinterpret_cast<void**>(&p_); }
    T* get() const { return p_; }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
private:
    T* p_ = nullptr;
};

std::string hex(HRESULT hr) {
    char b[16];
    std::snprintf(b, sizeof b, "0x%08lX", static_cast<unsigned long>(hr));
    return b;
}

std::wstring lower(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
}

std::wstring property(IMoniker* m, const wchar_t* name) {
    Com<IPropertyBag> bag;
    if (FAILED(m->BindToStorage(nullptr, nullptr, IID_IPropertyBag, bag.outv()))) return L"";
    VARIANT v;
    VariantInit(&v);
    std::wstring s;
    if (SUCCEEDED(bag->Read(name, &v, nullptr)) && v.vt == VT_BSTR) s = v.bstrVal;
    VariantClear(&v);
    return s;
}

template <class F>
void eachCamera(F f) {
    Com<ICreateDevEnum> dev;
    if (FAILED(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_ICreateDevEnum, dev.outv()))) return;
    Com<IEnumMoniker> e;
    if (dev->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, e.out(), 0) != S_OK) return;
    IMoniker* m = nullptr;
    while (e->Next(1, &m, nullptr) == S_OK) {
        f(m);
        m->Release();
    }
}

IBaseFilter* findLeap() {
    IBaseFilter* found = nullptr;
    eachCamera([&](IMoniker* m) {
        if (found || lower(property(m, L"DevicePath")).find(kUsbId) == std::wstring::npos) return;
        const HRESULT hr = m->BindToObject(nullptr, nullptr, IID_IBaseFilter, reinterpret_cast<void**>(&found));
        if (FAILED(hr)) {
            applog::add("Opening the camera failed: " + hex(hr));
            found = nullptr;
        }
    });
    return found;
}

void freeMediaType(AM_MEDIA_TYPE& t) {
    if (t.cbFormat) CoTaskMemFree(t.pbFormat);
    if (t.pUnk) t.pUnk->Release();
    t = AM_MEDIA_TYPE{};
}

BITMAPINFOHEADER* bitmapHeader(AM_MEDIA_TYPE* t) {
    if (!t->pbFormat) return nullptr;
    if (t->formattype == FORMAT_VideoInfo && t->cbFormat >= sizeof(VIDEOINFOHEADER))
        return &reinterpret_cast<VIDEOINFOHEADER*>(t->pbFormat)->bmiHeader;
    if (t->formattype == FORMAT_VideoInfo2 && t->cbFormat >= sizeof(VIDEOINFOHEADER2))
        return &reinterpret_cast<VIDEOINFOHEADER2*>(t->pbFormat)->bmiHeader;
    return nullptr;
}

// The camera's controls as Windows presents them.
class CameraControls : public leap::Controls {
public:
    explicit CameraControls(IBaseFilter* f) {
        f->QueryInterface(IID_IAMVideoProcAmp, amp_.outv());
        f->QueryInterface(IID_IAMCameraControl, cam_.outv());
    }
    bool usable() const { return amp_ && cam_; }
    bool set(leap::Ctl c, int v) override {
        HRESULT hr = E_NOINTERFACE;
        if (c == leap::Ctl::Exposure) {
            if (cam_) hr = cam_->Set(CameraControl_Zoom, v, CameraControl_Flags_Manual);
        } else if (amp_) {
            hr = amp_->Set(prop(c), v, VideoProcAmp_Flags_Manual);
        }
        if (FAILED(hr) && failures_++ < 12)
            applog::add("Setting control " + std::to_string(static_cast<int>(c)) + " to " + std::to_string(v) + " failed: " + hex(hr));
        return SUCCEEDED(hr);
    }
    bool get(leap::Ctl c, int& v) override {
        long value = 0, flags = 0;
        HRESULT hr = E_NOINTERFACE;
        if (c == leap::Ctl::Exposure) {
            if (cam_) hr = cam_->Get(CameraControl_Zoom, &value, &flags);
        } else if (amp_) {
            hr = amp_->Get(prop(c), &value, &flags);
        }
        v = static_cast<int>(value);
        return SUCCEEDED(hr);
    }
    void sleepMs(int ms) override { Sleep(static_cast<DWORD>(ms)); }
    void logRanges() {
        std::string s = "Control ranges:";
        const auto add = [&s](const char* name, HRESULT hr, long lo, long hi, long step) {
            char b[80];
            if (SUCCEEDED(hr)) std::snprintf(b, sizeof b, " %s %ld..%ld/%ld", name, lo, hi, step);
            else std::snprintf(b, sizeof b, " %s none", name);
            s += b;
        };
        long lo = 0, hi = 0, step = 0, def = 0, flags = 0;
        if (cam_) {
            const HRESULT hr = cam_->GetRange(CameraControl_Zoom, &lo, &hi, &step, &def, &flags);
            add("zoom", hr, lo, hi, step);
        }
        if (amp_)
            for (const auto& p : {std::pair<const char*, long>{"gain", VideoProcAmp_Gain}, {"contrast", VideoProcAmp_Contrast},
                                  {"gamma", VideoProcAmp_Gamma}, {"whitebalance", VideoProcAmp_WhiteBalance},
                                  {"sharpness", VideoProcAmp_Sharpness}, {"saturation", VideoProcAmp_Saturation}}) {
                const HRESULT hr = amp_->GetRange(p.second, &lo, &hi, &step, &def, &flags);
                add(p.first, hr, lo, hi, step);
            }
        applog::add(s);
    }

private:
    static long prop(leap::Ctl c) {
        switch (c) {
            case leap::Ctl::Gain: return VideoProcAmp_Gain;
            case leap::Ctl::Contrast: return VideoProcAmp_Contrast;
            case leap::Ctl::Gamma: return VideoProcAmp_Gamma;
            case leap::Ctl::LedPattern: return VideoProcAmp_WhiteBalance;
            case leap::Ctl::RegAddress: return VideoProcAmp_Sharpness;
            default: return VideoProcAmp_Saturation;
        }
    }
    Com<IAMVideoProcAmp> amp_;
    Com<IAMCameraControl> cam_;
    int failures_ = 0;
};

class GrabberCallback : public ISampleGrabberCB {
public:
    explicit GrabberCallback(LeapCamera* c) : camera_(c) {}
    // Lives on the stack of the session, which outlives the graph.
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** p) override {
        if (id == kIidSampleGrabberCB || id == IID_IUnknown) {
            *p = this;
            return S_OK;
        }
        *p = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE SampleCB(double, IMediaSample*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE BufferCB(double, BYTE* b, long n) override {
        camera_->deliver(b, static_cast<size_t>(n));
        return S_OK;
    }
private:
    LeapCamera* camera_;
};

IPin* firstPin(IBaseFilter* f, PIN_DIRECTION want, bool withStreamConfig) {
    Com<IEnumPins> e;
    if (FAILED(f->EnumPins(e.out()))) return nullptr;
    IPin* p = nullptr;
    while (e->Next(1, &p, nullptr) == S_OK) {
        PIN_DIRECTION d;
        Com<IAMStreamConfig> cfg;
        if (SUCCEEDED(p->QueryDirection(&d)) && d == want &&
            (!withStreamConfig || SUCCEEDED(p->QueryInterface(IID_IAMStreamConfig, cfg.outv()))))
            return p;
        p->Release();
    }
    return nullptr;
}

// Selects 640 x height at the fastest rate offered.
HRESULT selectFormat(IPin* pin, int height, bool logAll) {
    Com<IAMStreamConfig> cfg;
    HRESULT hr = pin->QueryInterface(IID_IAMStreamConfig, cfg.outv());
    if (FAILED(hr)) return hr;
    int count = 0, size = 0;
    hr = cfg->GetNumberOfCapabilities(&count, &size);
    if (FAILED(hr)) return hr;
    std::vector<BYTE> caps(static_cast<size_t>(std::max(size, 256)));
    HRESULT result = VFW_E_NO_ACCEPTABLE_TYPES;
    std::string list = "Formats:";
    for (int i = 0; i < count; i++) {
        AM_MEDIA_TYPE* t = nullptr;
        if (FAILED(cfg->GetStreamCaps(i, &t, caps.data())) || !t) continue;
        if (BITMAPINFOHEADER* b = bitmapHeader(t)) {
            REFERENCE_TIME* interval = t->formattype == FORMAT_VideoInfo
                                           ? &reinterpret_cast<VIDEOINFOHEADER*>(t->pbFormat)->AvgTimePerFrame
                                           : &reinterpret_cast<VIDEOINFOHEADER2*>(t->pbFormat)->AvgTimePerFrame;
            char line[64];
            std::snprintf(line, sizeof line, " %ldx%ld@%.0f", b->biWidth, std::labs(b->biHeight),
                          *interval > 0 ? 1e7 / static_cast<double>(*interval) : 0.0);
            list += line;
            if (FAILED(result) && t->subtype == kSubtypeYUY2 && b->biWidth == 640 && std::labs(b->biHeight) == height) {
                const auto* vc = reinterpret_cast<const VIDEO_STREAM_CONFIG_CAPS*>(caps.data());
                const REFERENCE_TIME normal = *interval;
                if (size >= static_cast<int>(sizeof(VIDEO_STREAM_CONFIG_CAPS)) && vc->MinFrameInterval > 0)
                    *interval = vc->MinFrameInterval;
                result = cfg->SetFormat(t);
                if (FAILED(result) && *interval != normal) {
                    *interval = normal;
                    result = cfg->SetFormat(t);
                }
            }
        }
        freeMediaType(*t);
        CoTaskMemFree(t);
    }
    if (logAll || FAILED(result)) applog::add(list);
    return result;
}

}  // namespace

double now() {
    static const double period = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return 1.0 / static_cast<double>(f.QuadPart);
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) * period;
}

LeapCamera::LeapCamera(Finder finder) : finder_(finder ? std::move(finder) : Finder(findLeap)) {}
LeapCamera::~LeapCamera() { stop(); }

void LeapCamera::start() {
    if (thread_.joinable()) return;
    stop_ = false;
    thread_ = std::thread([this] { run(); });
}

void LeapCamera::stop() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    setState(State::Stopped, "");
}

std::string LeapCamera::message() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return message_;
}

leap::Calibration LeapCamera::calibration() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return calibration_;
}

void LeapCamera::setState(State s, const std::string& text) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (text != message_ && !text.empty()) applog::add(text);
    state_ = s;
    message_ = text;
}

bool LeapCamera::sleepFor(int ms) {
    for (; ms > 0 && !stop_; ms -= 20) Sleep(20);
    return !stop_;
}

void LeapCamera::deliver(const uint8_t* data, size_t size) {
    const size_t want = static_cast<size_t>(640) * 2 * static_cast<size_t>(openHeight_.load());
    if (size < want) {
        if (!wrongSizeLogged_) applog::add("Unexpected frame size " + std::to_string(size));
        wrongSizeLogged_ = true;
        return;
    }
    const double t = now();
    spare_.assign(data, data + want);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        latest_.data.swap(spare_);
        latest_.height = openHeight_;
        latest_.time = t;
        latest_.number++;
        count_++;
        lastFrame_ = t;
    }
    cv_.notify_all();
}

bool LeapCamera::waitFrame(Frame& out, int timeoutMs) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!cv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return latest_.number != out.number; })) return false;
    out.data = latest_.data;
    out.height = latest_.height;
    out.time = latest_.time;
    out.number = latest_.number;
    return true;
}

void LeapCamera::run() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    timeBeginPeriod(1);  // otherwise the short pauses while reading registers take 15 ms each
    int failed = 0;
    while (!stop_) {
        if (session(failed)) failed = 0;
        else failed++;
        fps_ = 0;
        if (!sleepFor(failed ? 1200 : 200)) break;
    }
    timeEndPeriod(1);
    CoUninitialize();
}

bool LeapCamera::session(int attempt) {
    Com<IBaseFilter> camera(finder_());
    if (!camera) {
        const UsbInfo usb = leapUsbInfo();
        if (!usb.present)
            setState(State::NotFound, "Leap Motion not found. Plug it in, directly to the PC if you can.");
        else if (usb.problem || !usb.cameraDriver)
            setState(State::Failed,
                     "The Leap is plugged in, but another driver controls it. In Device Manager, find it, choose Update driver > "
                     "Browse > Let me pick, and select \"USB Video Device\". Then replug it.");
        else
            setState(State::Failed, "The Leap is plugged in, but Windows would not open it. Close other camera programs and replug it.");
        return false;
    }
    if (state_ != State::NoVideo) setState(State::Opening, "Leap found. Starting it...");

    CameraControls controls(camera.get());
    if (!controls.usable()) applog::add("Warning: the camera controls are missing");
    if (attempt == 0) controls.logRanges();
    const auto unlockNow = [&] {
        LARGE_INTEGER c;
        QueryPerformanceCounter(&c);
        const leap::Handshake h = leap::unlock(controls, static_cast<uint32_t>(c.QuadPart) * 2654435761u ^ GetTickCount());
        applog::add("Unlock: " + h.describe());
    };
    int exposure = exposure_;
    bool alternate = alternate_;
    // Firmware 1.7.0 and older wants the handshake before the stream is negotiated, which
    // happens as soon as the graph is connected.
    unlockNow();
    if (!calibration().fromDevice) {
        const leap::Calibration cal = leap::readCalibration(controls);
        applog::add(cal.fromDevice ? "Lens calibration read from the device" : "No lens calibration found; using typical values");
        std::lock_guard<std::mutex> lock(mutex_);
        calibration_ = cal;
    }
    leap::configure(controls, exposure, 31, alternate);
    if (stop_) return true;

    openHeight_ = height_.load();
    wrongSizeLogged_ = false;
    GrabberCallback callback(this);
    Com<IGraphBuilder> graph;
    Com<IBaseFilter> grabFilter, sink;
    Com<ISampleGrabber> grabber;
    Com<IMediaControl> control;
    Com<IMediaFilter> clock;
    Com<IMediaEvent> events;
    HRESULT hr = S_OK;
    const char* what = "";
    const auto step = [&](const char* name, HRESULT r) {
        what = name;
        hr = r;
        return SUCCEEDED(r);
    };
    bool ok = step("create graph", CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_IGraphBuilder, graph.outv())) &&
              step("create grabber", CoCreateInstance(kClsidSampleGrabber, nullptr, CLSCTX_INPROC_SERVER, IID_IBaseFilter, grabFilter.outv())) &&
              step("create sink", CoCreateInstance(kClsidNullRenderer, nullptr, CLSCTX_INPROC_SERVER, IID_IBaseFilter, sink.outv())) &&
              step("grabber interface", grabFilter->QueryInterface(kIidSampleGrabber, grabber.outv())) &&
              step("add camera", graph->AddFilter(camera.get(), L"Leap")) && step("add grabber", graph->AddFilter(grabFilter.get(), L"Grabber")) &&
              step("add sink", graph->AddFilter(sink.get(), L"Sink"));
    if (ok) {
        Com<IPin> out(firstPin(camera.get(), PINDIR_OUTPUT, true)), in(firstPin(grabFilter.get(), PINDIR_INPUT, false)),
            grabOut, sinkIn(firstPin(sink.get(), PINDIR_INPUT, false));
        AM_MEDIA_TYPE type{};
        type.majortype = MEDIATYPE_Video;
        type.subtype = kSubtypeYUY2;
        ok = step("find video pin", out && in && sinkIn ? S_OK : E_FAIL) && step("choose format", selectFormat(out.get(), openHeight_, attempt == 0)) &&
             step("grabber type", grabber->SetMediaType(&type)) && step("connect camera", graph->ConnectDirect(out.get(), in.get(), nullptr));
        if (ok) {
            grabOut.reset(firstPin(grabFilter.get(), PINDIR_OUTPUT, false));
            AM_MEDIA_TYPE agreed{};
            ok = step("read format", grabber->GetConnectedMediaType(&agreed)) &&
                 step("connect sink", graph->ConnectDirect(grabOut.get(), sinkIn.get(), &agreed));
            freeMediaType(agreed);
        }
    }
    ok = ok && step("grabber mode", grabber->SetBufferSamples(FALSE)) && step("grabber callback", grabber->SetCallback(&callback, 1)) &&
         step("clock", graph->QueryInterface(IID_IMediaFilter, clock.outv())) && step("no clock", clock->SetSyncSource(nullptr)) &&
         step("control", graph->QueryInterface(IID_IMediaControl, control.outv())) &&
         step("events", graph->QueryInterface(IID_IMediaEvent, events.outv())) && step("run", control->Run());
    if (!ok) {
        setState(State::Failed, cameraAccessDenied()
                                    ? "Windows is blocking camera access. Turn on Settings > Privacy > Camera > \"Allow desktop apps to access your camera\"."
                                    : std::string("Could not start the Leap (") + what + ", " + hex(hr) + "). Another program may be using it.");
    }

    bool gotFrames = false;
    if (ok) {
        const double started = now();
        double lastCount = started;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            lastFrame_ = 0;
            count_ = 0;
        }
        if (attempt % 2) unlockNow();  // some units may only accept it once the stream is open
        leap::configure(controls, exposure, 31, alternate);
        while (!stop_ && height_ == openHeight_) {
            Sleep(10);
            const double t = now();
            double last;
            uint32_t n = 0;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                last = lastFrame_;
                if (t - lastCount >= 1) n = count_, count_ = 0;
            }
            if (t - lastCount >= 1) {
                fps_ = n / (t - lastCount);
                lastCount = t;
            }
            if (last > 0 && !gotFrames) {
                gotFrames = true;
                setState(State::Streaming, "Leap connected");
                leap::configure(controls, exposure, 31, alternate);  // LEDs can only be confirmed while streaming
            }
            if (exposure != exposure_) controls.set(leap::Ctl::Exposure, exposure = exposure_);
            if (alternate != alternate_) controls.set(leap::Ctl::LedPattern, (alternate = alternate_) ? 2 : 0);
            long code = 0;
            LONG_PTR p1 = 0, p2 = 0;
            bool lost = false;
            while (events->GetEvent(&code, &p1, &p2, 0) == S_OK) {
                if (code == EC_DEVICE_LOST || code == EC_ERRORABORT) lost = true;
                events->FreeEventParams(code, p1, p2);
            }
            if (lost || t - std::max(last, started) > 2.5) {
                applog::add(lost ? "The device was disconnected" : "No frames for 2.5 seconds");
                break;
            }
        }
        control->Stop();
        grabber->SetCallback(nullptr, 1);
        if (!gotFrames && !stop_ && height_ == openHeight_ && attempt >= 2)
            setState(State::NoVideo,
                     "The Leap answers but sends no pictures. Unplug it, wait five seconds, plug it into another USB port. If that "
                     "does not help, save a report.");
    }
    // Take the graph apart before our callback and the camera go away.
    if (graph) {
        if (sink) graph->RemoveFilter(sink.get());
        if (grabFilter) graph->RemoveFilter(grabFilter.get());
        graph->RemoveFilter(camera.get());
    }
    return gotFrames || stop_ || height_ != openHeight_;
}

UsbInfo leapUsbInfo() {
    UsbInfo info;
    HDEVINFO set = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) return info;
    SP_DEVINFO_DATA d{};
    d.cbSize = sizeof d;
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &d); i++) {
        const auto prop = [&](DWORD p) {
            wchar_t b[512] = L"";
            SetupDiGetDeviceRegistryPropertyW(set, &d, p, nullptr, reinterpret_cast<BYTE*>(b), sizeof b - 2, nullptr);
            return std::wstring(b);
        };
        const std::wstring id = prop(SPDRP_HARDWAREID);
        if (lower(id).find(kUsbId) == std::wstring::npos) continue;
        info.present = true;
        const std::wstring service = prop(SPDRP_SERVICE);
        ULONG status = 0, problem = 0;
        CM_Get_DevNode_Status(&status, &problem, d.DevInst, 0);
        if (!lstrcmpiW(service.c_str(), L"usbvideo")) info.cameraDriver = true;
        if (problem) info.problem = static_cast<int>(problem);
        info.text += "  " + utf8(id) + " | " + utf8(prop(SPDRP_DEVICEDESC)) + " | maker " + utf8(prop(SPDRP_MFG)) + " | driver service \"" +
                     utf8(service) + "\" | problem code " + std::to_string(problem) + "\r\n";
    }
    SetupDiDestroyDeviceInfoList(set);
    return info;
}

std::string cameraList() {
    std::string s;
    eachCamera([&](IMoniker* m) {
        s += "  " + utf8(property(m, L"FriendlyName"));
        if (lower(property(m, L"DevicePath")).find(kUsbId) != std::wstring::npos) s += "   <- the Leap";
        s += "\r\n";
    });
    return s.empty() ? "  none\r\n" : s;
}

bool cameraAccessDenied() {
    constexpr wchar_t base[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\webcam";
    const std::wstring packaged = std::wstring(base) + L"\\NonPackaged";
    for (HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE})
        for (const wchar_t* path : {base, packaged.c_str()}) {
            wchar_t v[32] = L"";
            DWORD size = sizeof v;
            if (!RegGetValueW(root, path, L"Value", RRF_RT_REG_SZ, nullptr, v, &size) && !lstrcmpiW(v, L"Deny")) return true;
        }
    return false;
}
