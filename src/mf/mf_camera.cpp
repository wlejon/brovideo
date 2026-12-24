// Cameras through Media Foundation. A source reader queues what is not asked
// for, so it is asked for the next picture the moment one comes; a thread of
// the camera's own hands over the newest and lets go of those it was too busy
// for.

#include "brovideo/camera.h"
#include "mf_util.h"

#include <mferror.h>
#include <mfreadwrite.h>
#include <strmif.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

namespace brovideo {
namespace {

using mf::ComPtr;
using mf::hr_text;

constexpr DWORD kVideo = DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM);

std::string utf8(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(size_t(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

int64_t steady_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool fail(std::string* err, const char* what, HRESULT hr) {
    if (!err) return false;
    if (hr == E_ACCESSDENIED) *err = std::string(what) + ": Windows' privacy settings keep programs from the camera";
    else if (hr == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION) || hr == MF_E_HW_MFT_FAILED_START_STREAMING)
        *err = std::string(what) + ": another program has the camera";
    else *err = hr_text(what, hr);
    return false;
}

struct Found {
    CameraInfo info;
    ComPtr<IMFActivate> activate;
};

std::vector<Found> find_cameras(std::string* err) {
    std::vector<Found> out;
    if (!mf::ensure_started(err)) return out;
    ComPtr<IMFAttributes> want;
    HRESULT hr = MFCreateAttributes(&want, 1);
    if (SUCCEEDED(hr))
        hr = want->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    IMFActivate** found = nullptr;
    UINT32 count = 0;
    if (SUCCEEDED(hr)) hr = MFEnumDeviceSources(want.Get(), &found, &count);
    if (FAILED(hr)) {
        fail(err, "looking for cameras", hr);
        return out;
    }
    for (UINT32 i = 0; i < count; ++i) {
        Found f;
        f.activate.Attach(found[i]);
        const auto text = [&](REFGUID key) {
            wchar_t* w = nullptr;
            UINT32 n = 0;
            std::string s;
            if (SUCCEEDED(f.activate->GetAllocatedString(key, &w, &n))) s = utf8(w);
            CoTaskMemFree(w);
            return s;
        };
        f.info.name = text(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME);
        f.info.id = text(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK);
        out.push_back(std::move(f));
    }
    CoTaskMemFree(found);
    // Real ones first: a made-up camera (OBS, Camera Hub) hangs off the root bus.
    std::stable_partition(out.begin(), out.end(),
                          [](const Found& f) { return f.info.id.rfind("\\\\?\\root#", 0) != 0; });
    return out;
}

// A mode, and the camera's own type for it.
struct Native {
    CameraMode mode;
    ComPtr<IMFMediaType> type;
};

std::vector<Native> native_modes(IMFSourceReader* reader) {
    std::vector<Native> out;
    for (DWORD i = 0;; ++i) {
        Native n;
        if (FAILED(reader->GetNativeMediaType(kVideo, i, &n.type))) break;
        GUID sub{};
        UINT32 num = 0, den = 0;
        if (FAILED(n.type->GetGUID(MF_MT_SUBTYPE, &sub)) ||
            FAILED(MFGetAttributeSize(n.type.Get(), MF_MT_FRAME_SIZE, &n.mode.width, &n.mode.height)))
            continue;
        MFGetAttributeRatio(n.type.Get(), MF_MT_FRAME_RATE, &num, &den);
        n.mode.fps = den ? double(num) / den : 0.0;
        if (sub == MFVideoFormat_NV12 || sub == MFVideoFormat_YUY2 || sub == MFVideoFormat_UYVY ||
            sub == MFVideoFormat_I420 || sub == MFVideoFormat_IYUV || sub == MFVideoFormat_YV12 ||
            sub == MFVideoFormat_RGB24 || sub == MFVideoFormat_RGB32)
            n.mode.wire = CameraWire::Uncompressed;
        else if (sub == MFVideoFormat_MJPG)
            n.mode.wire = CameraWire::Mjpeg;
        else
            n.mode.wire = CameraWire::Other;
        // NV12 comes as it is: ahead of what has to be converted.
        if (sub == MFVideoFormat_NV12) out.insert(out.begin(), std::move(n));
        else out.push_back(std::move(n));
    }
    return out;
}

std::vector<CameraMode> modes_of(const std::vector<Native>& natives) {
    std::vector<CameraMode> out;
    for (const Native& n : natives) out.push_back(n.mode);
    return out;
}

class MfCamera;

// Media Foundation holds on to this for as long as it likes; `camera` goes
// null, under the lock its calls run in, when the camera is closed.
class ReaderCallback final : public IMFSourceReaderCallback {
public:
    explicit ReaderCallback(MfCamera* camera) : camera_(camera) {}

    void close() {
        std::lock_guard<std::mutex> lk(m_);
        camera_ = nullptr;
    }

    STDMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMFSourceReaderCallback)) {
            *out = static_cast<IMFSourceReaderCallback*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ULONG(InterlockedIncrement(&refs_)); }
    STDMETHODIMP_(ULONG) Release() override {
        const LONG n = InterlockedDecrement(&refs_);
        if (n == 0) delete this;
        return ULONG(n);
    }
    STDMETHODIMP OnReadSample(HRESULT hr, DWORD, DWORD flags, LONGLONG, IMFSample* sample) override;
    STDMETHODIMP OnFlush(DWORD) override { return S_OK; }
    STDMETHODIMP OnEvent(DWORD, IMFMediaEvent*) override { return S_OK; }

private:
    ~ReaderCallback() = default;
    LONG refs_ = 1;
    std::mutex m_;
    MfCamera* camera_;
};

class MfCamera final : public Camera {
public:
    explicit MfCamera(CameraFn fn) : fn_(std::move(fn)) {}

    ~MfCamera() override {
        if (callback_) callback_->close();
        {
            std::lock_guard<std::mutex> lk(newest_m_);
            closing_ = true;
        }
        newest_cv_.notify_one();
        if (thread_.joinable()) thread_.join();
        newest_.Reset();
        // (Before the reader goes: it shuts the source down with it.)
        if (source_) {
            ComPtr<IAMCameraControl> lens;
            ComPtr<IAMVideoProcAmp> amp;
            source_.As(&lens);
            source_.As(&amp);
            put_back(lens.Get(), lens_before_);
            put_back(amp.Get(), amp_before_);
        }
        reader_.Reset();
        if (source_) source_->Shutdown();
    }

    bool open(Found found, const CameraConfig& config, std::string* err) {
        info_ = found.info;
        HRESULT hr = found.activate->ActivateObject(IID_PPV_ARGS(&source_));
        if (FAILED(hr)) return fail(err, "opening the camera", hr);

        callback_.Attach(new ReaderCallback(this));
        ComPtr<IMFAttributes> a;
        hr = MFCreateAttributes(&a, 4);
        if (SUCCEEDED(hr)) hr = a->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, callback_.Get());
        if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_LOW_LATENCY, TRUE);
        if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
        if (SUCCEEDED(hr)) hr = MFCreateSourceReaderFromMediaSource(source_.Get(), a.Get(), &reader_);
        if (FAILED(hr)) return fail(err, "reading the camera", hr);

        const std::vector<Native> natives = native_modes(reader_.Get());
        const std::vector<CameraMode> modes = modes_of(natives);
        const CameraMode* chosen = choose_camera_mode(modes, config);
        if (!chosen) {
            if (err) *err = "the camera offers no pictures";
            return false;
        }
        mode_ = *chosen;
        ComPtr<IMFSourceReaderEx> ex;
        DWORD changed = 0;
        hr = reader_.As(&ex);
        if (SUCCEEDED(hr))
            hr = ex->SetNativeMediaType(kVideo, natives[size_t(chosen - modes.data())].type.Get(), &changed);
        if (FAILED(hr)) return fail(err, "setting the camera's mode", hr);

        ComPtr<IMFMediaType> nv12;
        hr = MFCreateMediaType(&nv12);
        if (SUCCEEDED(hr)) hr = nv12->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        if (SUCCEEDED(hr)) hr = nv12->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        if (SUCCEEDED(hr)) hr = MFSetAttributeSize(nv12.Get(), MF_MT_FRAME_SIZE, mode_.width, mode_.height);
        if (SUCCEEDED(hr)) hr = reader_->SetCurrentMediaType(kVideo, nullptr, nv12.Get());
        if (SUCCEEDED(hr)) hr = read_format();
        if (FAILED(hr)) return fail(err, "having the camera's pictures as NV12", hr);

        // (A setting it does not have is no reason not to open.)
        set_controls(config.controls, nullptr);
        thread_ = std::thread([this] { hand_over(); });
        hr = reader_->ReadSample(kVideo, 0, nullptr, nullptr, nullptr, nullptr);
        if (FAILED(hr)) return fail(err, "starting the camera", hr);
        return true;
    }

    [[nodiscard]] const CameraInfo& info() const override { return info_; }
    [[nodiscard]] CameraMode mode() const override { return mode_; }

    [[nodiscard]] CameraStats stats() const override {
        std::lock_guard<std::mutex> lk(m_);
        return stats_;
    }

    [[nodiscard]] std::string trouble() const override {
        std::lock_guard<std::mutex> lk(m_);
        return trouble_;
    }

    bool set_controls(const CameraControls& c, std::string* err) override {
        ComPtr<IAMCameraControl> lens;
        ComPtr<IAMVideoProcAmp> amp;
        source_.As(&lens);
        source_.As(&amp);
        std::string missing;
        const auto need = [&](bool ok, const char* what) {
            if (!ok) missing += (missing.empty() ? "" : ", ") + std::string(what);
        };
        if (c.exposure) {
            // DirectShow counts exposure in powers of two of a second.
            const bool automatic = *c.exposure <= 0.0;
            need(set(lens.Get(), lens_before_, CameraControl_Exposure, automatic, [&](const Range& r) {
                     return std::clamp(long(std::lround(std::log2(*c.exposure))), r.least, r.most);
                 }), "exposure");
        }
        if (c.focus) {
            need(set(lens.Get(), lens_before_, CameraControl_Focus, *c.focus < 0.0, [&](const Range& r) { return r.at(*c.focus); }),
                 "focus");
        }
        if (c.gain) {
            need(set(amp.Get(), amp_before_, VideoProcAmp_Gain, false, [&](const Range& r) { return r.at(*c.gain); }), "gain");
        }
        if (c.white_balance) {
            need(set(amp.Get(), amp_before_, VideoProcAmp_WhiteBalance, *c.white_balance <= 0.0, [&](const Range& r) {
                     return std::clamp(long(std::lround(*c.white_balance)), r.least, r.most);
                 }), "white balance");
        }
        if (missing.empty()) return true;
        if (err) *err = "the camera would not take: " + missing;
        return false;
    }

    // From the reader, on its thread, never two at once.
    void on_sample(HRESULT hr, DWORD flags, IMFSample* sample) {
        if (SUCCEEDED(hr) && (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)))
            hr = MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED;
        if (SUCCEEDED(hr) && (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)) hr = read_format();
        if (SUCCEEDED(hr) && sample) {
            {
                std::lock_guard<std::mutex> lk(newest_m_);
                newest_ = sample;
                newest_layout_ = layout_;
            }
            newest_cv_.notify_one();
        }
        if (SUCCEEDED(hr)) hr = reader_->ReadSample(kVideo, 0, nullptr, nullptr, nullptr, nullptr);
        if (FAILED(hr)) stopped(hr);
    }

private:
    // A picture's shape, which can change while the camera runs.
    struct Layout {
        CameraFrame frame;  // what every picture shares
        UINT32 coded_width = 0, coded_height = 0, stride = 0;
    };

    void stopped(HRESULT hr) {
        std::lock_guard<std::mutex> lk(m_);
        trouble_ = hr == MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED ? "the camera is gone"
                       : hr == MF_E_VIDEO_RECORDING_DEVICE_PREEMPTED ? "another program took the camera"
                                                                     : hr_text("the camera stopped", hr);
    }

    void hand_over() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        for (;;) {
            ComPtr<IMFSample> sample;
            Layout layout;
            {
                std::unique_lock<std::mutex> lk(newest_m_);
                newest_cv_.wait(lk, [this] { return closing_ || newest_; });
                if (closing_) break;
                sample.Swap(newest_);
                layout = newest_layout_;
            }
            if (const HRESULT hr = deliver(sample.Get(), layout); FAILED(hr)) stopped(hr);
        }
        CoUninitialize();
    }

    struct Range {
        long least = 0, most = 0, step = 1;
        [[nodiscard]] long at(double t) const {
            const double v = least + std::clamp(t, 0.0, 1.0) * double(most - least);
            return least + long(std::lround((v - least) / std::max(1L, step))) * std::max(1L, step);
        }
    };

    // What each setting changed here was before: its value and flags. A camera
    // keeps its settings after a program lets it go, so they are put back.
    using Before = std::map<long, std::pair<long, long>>;

    template <class Control>
    static void put_back(Control* control, const Before& before) {
        if (!control) return;
        for (const auto& [property, was] : before) control->Set(property, was.first, was.second);
    }

    // IAMCameraControl and IAMVideoProcAmp are alike in all but name; so are
    // their flags (1 automatic, 2 by hand).
    template <class Control, class Value>
    static bool set(Control* control, Before& before, long property, bool automatic, Value value) {
        Range r;
        long usual = 0, can = 0;
        if (!control || FAILED(control->GetRange(property, &r.least, &r.most, &r.step, &usual, &can))) return false;
        const long flag = automatic ? 1 : 2;
        long was = 0, was_flag = 0;
        const bool known = SUCCEEDED(control->Get(property, &was, &was_flag));
        if (!(can & flag) || FAILED(control->Set(property, automatic ? usual : value(r), flag))) return false;
        if (known) before.try_emplace(property, was, was_flag);
        return true;
    }

    HRESULT read_format() {
        ComPtr<IMFMediaType> t;
        HRESULT hr = reader_->GetCurrentMediaType(kVideo, &t);
        if (SUCCEEDED(hr)) hr = MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &layout_.coded_width, &layout_.coded_height);
        if (FAILED(hr)) return hr;
        // A decoder's picture may be padded (1088 rows for 1080).
        layout_.frame.width = std::min(layout_.coded_width, mode_.width);
        layout_.frame.height = std::min(layout_.coded_height, mode_.height);
        layout_.frame.full_range = MFGetAttributeUINT32(t.Get(), MF_MT_VIDEO_NOMINAL_RANGE, 0) == MFNominalRange_0_255;
        layout_.frame.bt709 = MFGetAttributeUINT32(t.Get(), MF_MT_YUV_MATRIX, 0) == MFVideoTransferMatrix_BT709;
        layout_.stride = MFGetAttributeUINT32(t.Get(), MF_MT_DEFAULT_STRIDE, layout_.coded_width);
        return S_OK;
    }

    HRESULT deliver(IMFSample* sample, const Layout& layout) {
        ComPtr<IMFMediaBuffer> buffer;
        HRESULT hr = sample->ConvertToContiguousBuffer(&buffer);
        if (FAILED(hr)) return hr;
        ComPtr<IMF2DBuffer> flat;
        BYTE* data = nullptr;
        LONG pitch = 0;
        DWORD length = 0;
        if (SUCCEEDED(buffer.As(&flat))) {
            hr = flat->Lock2D(&data, &pitch);
        } else {
            pitch = LONG(layout.stride);
            hr = buffer->Lock(&data, nullptr, &length);
            if (SUCCEEDED(hr) && length < size_t(layout.stride) * layout.coded_height * 3 / 2) {
                buffer->Unlock();
                return S_OK;  // half a picture: a camera starting up sends such
            }
        }
        if (FAILED(hr)) return hr;

        CameraFrame f = layout.frame;
        f.y = data;
        f.stride = uint32_t(pitch);
        f.uv = data + size_t(pitch) * layout.coded_height;
        f.arrived_ns = steady_ns();
        // The driver's stamp is on the performance counter, in 100 ns; the
        // steady clock is that counter in ns.
        UINT64 stamp = 0;
        f.taken_ns = SUCCEEDED(sample->GetUINT64(MFSampleExtension_DeviceTimestamp, &stamp)) ? int64_t(stamp) * 100 : 0;
        const int64_t age = f.arrived_ns - f.taken_ns;
        if (age < 0 || age > 1'000'000'000) f.taken_ns = f.arrived_ns;
        count(f);
        fn_(f);
        if (flat) flat->Unlock2D();
        else buffer->Unlock();
        return S_OK;
    }

    void count(CameraFrame& f) {
        std::lock_guard<std::mutex> lk(m_);
        f.index = stats_.frames++;
        const double arrival = double(f.arrived_ns - f.taken_ns) * 1e-6;
        stats_.arrival_ms = f.index == 0 ? arrival : stats_.arrival_ms + 0.05 * (arrival - stats_.arrival_ms);
        if (f.index > 0) {
            const double gap = double(f.taken_ns - last_ns_) * 1e-9;
            const double usual = stats_.fps > 0.0 ? 1.0 / stats_.fps : 0.0;
            if (usual > 0.0 && gap > 1.5 * usual) ++stats_.late;
        }
        last_ns_ = f.taken_ns;
        if (f.index == 0 || f.taken_ns - since_ns_ >= 1'000'000'000) {
            if (f.index > 0) stats_.fps = double(f.index - since_index_) * 1e9 / double(f.taken_ns - since_ns_);
            since_ns_ = f.taken_ns;
            since_index_ = f.index;
        }
    }

    const CameraFn fn_;
    CameraInfo info_;
    CameraMode mode_;
    ComPtr<ReaderCallback> callback_;
    ComPtr<IMFMediaSource> source_;
    ComPtr<IMFSourceReader> reader_;
    Before lens_before_, amp_before_;
    Layout layout_;  // the reader's thread's
    std::mutex newest_m_;
    std::condition_variable newest_cv_;
    ComPtr<IMFSample> newest_;  // not handed over yet
    Layout newest_layout_;
    bool closing_ = false;
    std::thread thread_;
    int64_t last_ns_ = 0, since_ns_ = 0;
    uint64_t since_index_ = 0;
    mutable std::mutex m_;
    CameraStats stats_;
    std::string trouble_;
};

STDMETHODIMP ReaderCallback::OnReadSample(HRESULT hr, DWORD, DWORD flags, LONGLONG, IMFSample* sample) {
    std::lock_guard<std::mutex> lk(m_);
    if (camera_) camera_->on_sample(hr, flags, sample);
    return S_OK;
}

bool pick(const std::string& id, Found& out, std::string* err) {
    std::string why;
    for (Found& f : find_cameras(&why)) {
        if (!id.empty() && f.info.id != id) continue;
        out = std::move(f);
        return true;
    }
    if (err) *err = !why.empty() ? why : id.empty() ? "no camera is plugged in" : "that camera is not plugged in";
    return false;
}

}  // namespace

std::vector<CameraInfo> cameras(std::string* err) {
    std::vector<CameraInfo> out;
    for (Found& f : find_cameras(err)) out.push_back(std::move(f.info));
    return out;
}

std::vector<CameraMode> camera_modes(const std::string& id, std::string* err) {
    Found found;
    if (!pick(id, found, err)) return {};
    ComPtr<IMFMediaSource> source;
    HRESULT hr = found.activate->ActivateObject(IID_PPV_ARGS(&source));
    ComPtr<IMFSourceReader> reader;
    if (SUCCEEDED(hr)) hr = MFCreateSourceReaderFromMediaSource(source.Get(), nullptr, &reader);
    std::vector<CameraMode> out;
    if (SUCCEEDED(hr)) out = modes_of(native_modes(reader.Get()));
    else fail(err, "opening the camera", hr);
    reader.Reset();
    if (source) source->Shutdown();
    return out;
}

std::unique_ptr<Camera> open_camera(const CameraConfig& config, CameraFn on_frame, std::string* err) {
    Found found;
    if (!pick(config.id, found, err)) return nullptr;
    auto camera = std::make_unique<MfCamera>(std::move(on_frame));
    if (!camera->open(std::move(found), config, err)) return nullptr;
    return camera;
}

}  // namespace brovideo
