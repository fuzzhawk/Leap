// Runs the app's real camera code against a make-believe Leap: a DirectShow capture
// filter with the same formats and controls, whose "firmware" stays silent until it
// has been unlocked. Everything except Windows' own USB driver is exercised.
#include <windows.h>
#include <dshow.h>
#include <dvdmedia.h>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <process.h>
#include <thread>

#include "../src/app/camera.h"
#include "../src/app/log.h"
#include "../src/app/qedit_min.h"
#include "../src/core/simulator.h"
#include "../src/core/tracker.h"
#include "check.h"
#include "fake_leap.h"

namespace {

struct Device {  // survives the filter, as the hardware would
    std::mutex m;
    FakeLeap leap;
    std::atomic<bool> unplugged{false};
    std::atomic<int> opened{0};
};

struct Mode { int w, h; REFERENCE_TIME interval; };
constexpr Mode kModes[] = {{640, 480, 173913}, {640, 240, 86956}, {640, 120, 46728}};

AM_MEDIA_TYPE makeType(const Mode& m) {
    AM_MEDIA_TYPE t{};
    t.majortype = MEDIATYPE_Video;
    t.subtype = kSubtypeYUY2;
    t.bFixedSizeSamples = TRUE;
    t.lSampleSize = static_cast<ULONG>(m.w * m.h * 2);
    t.formattype = FORMAT_VideoInfo;
    t.cbFormat = sizeof(VIDEOINFOHEADER);
    auto* v = static_cast<VIDEOINFOHEADER*>(CoTaskMemAlloc(sizeof(VIDEOINFOHEADER)));
    *v = VIDEOINFOHEADER{};
    v->AvgTimePerFrame = m.interval;
    v->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    v->bmiHeader.biWidth = m.w;
    v->bmiHeader.biHeight = m.h;
    v->bmiHeader.biPlanes = 1;
    v->bmiHeader.biBitCount = 16;
    v->bmiHeader.biCompression = MAKEFOURCC('Y', 'U', 'Y', '2');
    v->bmiHeader.biSizeImage = t.lSampleSize;
    t.pbFormat = reinterpret_cast<BYTE*>(v);
    return t;
}

template <class I>
struct Counted : I {
    std::atomic<ULONG> refs{1};
    virtual ~Counted() = default;
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = --refs;
        if (!n) delete this;
        return n;
    }
};

struct Filter;

struct Pin : IPin, IAMStreamConfig {
    Filter* f = nullptr;
    int mode = 0;
    IPin* peer = nullptr;
    IMemInputPin* sink = nullptr;
    IMemAllocator* alloc = nullptr;
    std::thread thread;
    std::atomic<bool> running{false};

    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** p) override {
        if (id == IID_IUnknown || id == IID_IPin) *p = static_cast<IPin*>(this);
        else if (id == IID_IAMStreamConfig) *p = static_cast<IAMStreamConfig*>(this);
        else { *p = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Connect(IPin* to, const AM_MEDIA_TYPE*) override {
        AM_MEDIA_TYPE t = makeType(kModes[mode]);
        HRESULT hr = to->ReceiveConnection(this, &t);
        CoTaskMemFree(t.pbFormat);
        if (FAILED(hr)) return hr;
        if (FAILED(hr = to->QueryInterface(IID_IMemInputPin, reinterpret_cast<void**>(&sink)))) return hr;
        if (FAILED(sink->GetAllocator(&alloc)))
            hr = CoCreateInstance(CLSID_MemoryAllocator, nullptr, CLSCTX_INPROC_SERVER, IID_IMemAllocator, reinterpret_cast<void**>(&alloc));
        if (FAILED(hr)) return hr;
        ALLOCATOR_PROPERTIES want{4, kModes[mode].w * kModes[mode].h * 2, 1, 0}, got{};
        if (FAILED(hr = alloc->SetProperties(&want, &got))) return hr;
        if (FAILED(hr = sink->NotifyAllocator(alloc, FALSE))) return hr;
        (peer = to)->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ReceiveConnection(IPin*, const AM_MEDIA_TYPE*) override { return E_UNEXPECTED; }
    HRESULT STDMETHODCALLTYPE Disconnect() override {
        if (sink) sink->Release();
        if (alloc) alloc->Release();
        if (!peer) return S_FALSE;
        peer->Release();
        peer = nullptr, sink = nullptr, alloc = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ConnectedTo(IPin** p) override {
        *p = peer;
        if (!peer) return VFW_E_NOT_CONNECTED;
        peer->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ConnectionMediaType(AM_MEDIA_TYPE* t) override {
        if (!peer) return VFW_E_NOT_CONNECTED;
        *t = makeType(kModes[mode]);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryPinInfo(PIN_INFO* i) override;
    HRESULT STDMETHODCALLTYPE QueryDirection(PIN_DIRECTION* d) override { *d = PINDIR_OUTPUT; return S_OK; }
    HRESULT STDMETHODCALLTYPE QueryId(LPWSTR* s) override {
        *s = static_cast<LPWSTR>(CoTaskMemAlloc(4));
        lstrcpynW(*s, L"1", 2);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryAccept(const AM_MEDIA_TYPE*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE EnumMediaTypes(IEnumMediaTypes** e) override;
    HRESULT STDMETHODCALLTYPE QueryInternalConnections(IPin**, ULONG*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EndOfStream() override { return E_UNEXPECTED; }
    HRESULT STDMETHODCALLTYPE BeginFlush() override { return E_UNEXPECTED; }
    HRESULT STDMETHODCALLTYPE EndFlush() override { return E_UNEXPECTED; }
    HRESULT STDMETHODCALLTYPE NewSegment(REFERENCE_TIME, REFERENCE_TIME, double) override { return S_OK; }

    HRESULT STDMETHODCALLTYPE SetFormat(AM_MEDIA_TYPE* t) override {
        const auto* v = reinterpret_cast<const VIDEOINFOHEADER*>(t->pbFormat);
        for (int i = 0; i < 3; i++)
            if (kModes[i].h == v->bmiHeader.biHeight && kModes[i].w == v->bmiHeader.biWidth) { mode = i; return S_OK; }
        return VFW_E_INVALIDMEDIATYPE;
    }
    HRESULT STDMETHODCALLTYPE GetFormat(AM_MEDIA_TYPE**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetNumberOfCapabilities(int* n, int* size) override {
        *n = 3, *size = sizeof(VIDEO_STREAM_CONFIG_CAPS);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStreamCaps(int i, AM_MEDIA_TYPE** t, BYTE* caps) override {
        if (i < 0 || i > 2) return S_FALSE;
        *t = static_cast<AM_MEDIA_TYPE*>(CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE)));
        **t = makeType(kModes[i]);
        VIDEO_STREAM_CONFIG_CAPS c{};
        c.MinFrameInterval = c.MaxFrameInterval = kModes[i].interval;
        memcpy(caps, &c, sizeof c);
        return S_OK;
    }
    void stream();
    void start() { if (!running && sink) { running = true; alloc->Commit(); thread = std::thread([this] { stream(); }); } }
    void halt() { running = false; if (alloc) alloc->Decommit(); if (thread.joinable()) thread.join(); }
};

struct EnumTypes : Counted<IEnumMediaTypes> {
    Mode mode; ULONG at = 0;
    explicit EnumTypes(const Mode& m) : mode(m) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** p) override {
        if (id != IID_IUnknown && id != IID_IEnumMediaTypes) { *p = nullptr; return E_NOINTERFACE; }
        *p = this; AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Next(ULONG n, AM_MEDIA_TYPE** t, ULONG* got) override {
        const ULONG k = n && !at ? 1 : 0;
        if (k) { *t = static_cast<AM_MEDIA_TYPE*>(CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE))); **t = makeType(mode); at = 1; }
        if (got) *got = k;
        return k == n ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG n) override { at += n; return S_OK; }
    HRESULT STDMETHODCALLTYPE Reset() override { at = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE Clone(IEnumMediaTypes** e) override { *e = new EnumTypes(mode); return S_OK; }
};
HRESULT STDMETHODCALLTYPE Pin::EnumMediaTypes(IEnumMediaTypes** e) { *e = new EnumTypes(kModes[mode]); return S_OK; }

struct EnumPins : Counted<IEnumPins> {
    IPin* pin; ULONG at = 0;
    explicit EnumPins(IPin* p) : pin(p) { pin->AddRef(); }
    ~EnumPins() override { pin->Release(); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** p) override {
        if (id != IID_IUnknown && id != IID_IEnumPins) { *p = nullptr; return E_NOINTERFACE; }
        *p = this; AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Next(ULONG n, IPin** p, ULONG* got) override {
        const ULONG k = n && !at ? 1 : 0;
        if (k) { *p = pin; pin->AddRef(); at = 1; }
        if (got) *got = k;
        return k == n ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG n) override { at += n; return S_OK; }
    HRESULT STDMETHODCALLTYPE Reset() override { at = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE Clone(IEnumPins** e) override { *e = new EnumPins(pin); return S_OK; }
};

struct Filter : Counted<IBaseFilter> {
    Device* dev; Pin pin; IFilterGraph* graph = nullptr; IReferenceClock* clock = nullptr;
    FILTER_STATE st = State_Stopped; WCHAR name[128] = L"";
    explicit Filter(Device* d) : dev(d) { pin.f = this; dev->opened++; }
    ~Filter() override { pin.halt(); pin.Disconnect(); if (clock) clock->Release(); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** p) override {
        if (id == IID_IUnknown || id == IID_IPersist || id == IID_IMediaFilter || id == IID_IBaseFilter) *p = static_cast<IBaseFilter*>(this);
        else { *p = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetClassID(CLSID* c) override { *c = GUID_NULL; return S_OK; }
    HRESULT STDMETHODCALLTYPE Stop() override { pin.halt(); st = State_Stopped; return S_OK; }
    HRESULT STDMETHODCALLTYPE Pause() override { if (st == State_Stopped) pin.start(); st = State_Paused; return S_OK; }
    HRESULT STDMETHODCALLTYPE Run(REFERENCE_TIME) override { pin.start(); st = State_Running; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetState(DWORD, FILTER_STATE* s) override { *s = st; return st == State_Paused ? VFW_S_CANT_CUE : S_OK; }
    HRESULT STDMETHODCALLTYPE SetSyncSource(IReferenceClock* c) override { if (c) c->AddRef(); if (clock) clock->Release(); clock = c; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetSyncSource(IReferenceClock** c) override { *c = clock; if (clock) clock->AddRef(); return S_OK; }
    HRESULT STDMETHODCALLTYPE EnumPins(IEnumPins** e) override { *e = new ::EnumPins(&pin); return S_OK; }
    HRESULT STDMETHODCALLTYPE FindPin(LPCWSTR, IPin** p) override { *p = &pin; pin.AddRef(); return S_OK; }
    HRESULT STDMETHODCALLTYPE QueryFilterInfo(FILTER_INFO* i) override { lstrcpynW(i->achName, name, 128); i->pGraph = graph; if (graph) graph->AddRef(); return S_OK; }
    HRESULT STDMETHODCALLTYPE JoinFilterGraph(IFilterGraph* g, LPCWSTR n) override { graph = g; lstrcpynW(name, n ? n : L"", 128); return S_OK; }
    HRESULT STDMETHODCALLTYPE QueryVendorInfo(LPWSTR*) override { return E_NOTIMPL; }

    static bool map(long p, leap::Ctl& c) {
        switch (p) {
            case VideoProcAmp_Gain: c = leap::Ctl::Gain; return true;
            case VideoProcAmp_Contrast: c = leap::Ctl::Contrast; return true;
            case VideoProcAmp_Gamma: c = leap::Ctl::Gamma; return true;
            case VideoProcAmp_WhiteBalance: c = leap::Ctl::LedPattern; return true;
            case VideoProcAmp_Sharpness: c = leap::Ctl::RegAddress; return true;
            case VideoProcAmp_Saturation: c = leap::Ctl::RegValue; return true;
            default: return false;
        }
    }
};

ULONG STDMETHODCALLTYPE Pin::AddRef() { return f->AddRef(); }
ULONG STDMETHODCALLTYPE Pin::Release() { return f->Release(); }
HRESULT STDMETHODCALLTYPE Pin::QueryPinInfo(PIN_INFO* i) {
    i->pFilter = f, f->AddRef();
    i->dir = PINDIR_OUTPUT;
    lstrcpynW(i->achName, L"Capture", 128);
    return S_OK;
}

void Pin::stream() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::vector<uint8_t> picture, frame;
    uint32_t n = 0;
    const int h = kModes[mode].h;
    while (running) {
        Sleep(8);
        bool lit;
        {
            std::lock_guard<std::mutex> l(f->dev->m);
            if (f->dev->leap.locked) continue;
            lit = f->dev->leap.leds == 7;
        }
        if (f->dev->unplugged) continue;
        std::vector<leap::SimHand> hands;
        if (n > 70) hands.push_back({60, 220, 10, 1, 0});
        leap::renderSim(hands, picture, ++n, 0, lit);
        frame.resize(static_cast<size_t>(640) * 2 * static_cast<size_t>(h));
        for (int y = 0; y < h; y++) memcpy(&frame[static_cast<size_t>(y) * 1280], &picture[static_cast<size_t>(y * 240 / h) * 1280], 1280);
        IMediaSample* s = nullptr;
        if (FAILED(alloc->GetBuffer(&s, nullptr, nullptr, 0))) break;
        BYTE* b = nullptr;
        s->GetPointer(&b);
        memcpy(b, frame.data(), frame.size());
        s->SetActualDataLength(static_cast<long>(frame.size()));
        sink->Receive(s);
        s->Release();
    }
    CoUninitialize();
}

// IAMVideoProcAmp and IAMCameraControl declare the same methods, so each gets its own object.
template <class I, bool kCamera>
struct ControlTearOff : I {
    Filter* f;
    explicit ControlTearOff(Filter* x) : f(x) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return f->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override { return f->Release(); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** p) override { return f->QueryInterface(id, p); }
    HRESULT STDMETHODCALLTYPE GetRange(long p, long* a, long* b, long* c, long* d, long* e) override {
        (void)p;
        *a = 0, *b = 65535, *c = 1, *d = 0, *e = 2;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Set(long p, long v, long) override {
        leap::Ctl c = leap::Ctl::Exposure;
        if (kCamera ? p != CameraControl_Zoom : !Filter::map(p, c)) return E_PROP_ID_UNSUPPORTED;
        std::lock_guard<std::mutex> l(f->dev->m);
        return f->dev->leap.set(c, static_cast<int>(v)) ? S_OK : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE Get(long p, long* v, long* flags) override {
        leap::Ctl c = leap::Ctl::Exposure;
        if (kCamera ? p != CameraControl_Zoom : !Filter::map(p, c)) return E_PROP_ID_UNSUPPORTED;
        std::lock_guard<std::mutex> l(f->dev->m);
        int x = 0;
        if (!f->dev->leap.get(c, x)) return E_FAIL;
        *v = x, *flags = 2;
        return S_OK;
    }
};

struct FakeCamera : Filter {
    ControlTearOff<IAMVideoProcAmp, false> amp{this};
    ControlTearOff<IAMCameraControl, true> cam{this};
    using Filter::Filter;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** p) override {
        if (id == IID_IAMVideoProcAmp) *p = &amp;
        else if (id == IID_IAMCameraControl) *p = &cam;
        else return Filter::QueryInterface(id, p);
        AddRef();
        return S_OK;
    }
};

}  // namespace

// Later steps depend on earlier ones, so stop at the first failure.
#define NEED(c) do { CHECK(c); if (g_failed) { std::printf("%s", applog::text().c_str()); std::fflush(stdout); _exit(1); } } while (0)

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Device dev;
    {
        LeapCamera cam([&]() -> IBaseFilter* { return dev.unplugged ? nullptr : new FakeCamera(&dev); });
        cam.start();
        leap::Tracker tracker;
        leap::TrackerOptions opt;
        Frame f;
        const auto pump = [&](int frames) {
            int got = 0;
            for (int i = 0; i < frames; i++) {
                if (!cam.waitFrame(f, 4000)) break;
                got++;
                tracker.process(f.data.data(), f.height, f.time, opt);
            }
            return got;
        };
        NEED(pump(110) == 110);
        NEED(cam.state() == LeapCamera::State::Streaming);
        CHECK(!dev.leap.locked && dev.leap.leds == 7);
        CHECK(cam.calibration().fromDevice);
        CHECK(tracker.hand(0).present);
        NEAR(tracker.hand(0).x, 60, 8);
        NEAR(tracker.hand(0).y, 220, 8);
        cam.setExposure(321);
        pump(10);
        CHECK(dev.leap.exposure == 321);

        cam.setHeight(480);  // scanner mode
        for (int i = 0; i < 400 && f.height != 480; i++) cam.waitFrame(f, 50);
        NEED(f.height == 480 && f.data.size() == 640 * 480 * 2);

        dev.unplugged = true;  // pull the cable: it must notice, then recover, locked again
        for (int i = 0; i < 600 && cam.state() != LeapCamera::State::NotFound; i++) Sleep(10);
        NEED(cam.state() == LeapCamera::State::NotFound);
        { std::lock_guard<std::mutex> l(dev.m); dev.leap.locked = true; }
        dev.unplugged = false;
        for (int i = 0; i < 600 && cam.state() != LeapCamera::State::Streaming; i++) Sleep(10);
        CHECK(cam.state() == LeapCamera::State::Streaming && !dev.leap.locked);
        cam.stop();
    }
    std::printf("%s", applog::text().c_str());
    std::printf("opened %d times\n%s\n", dev.opened.load(), g_failed ? "FAILED" : "camera test passed");
    return g_failed != 0;
}
