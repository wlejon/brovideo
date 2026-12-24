// Cameras through AVFoundation. A capture session's output keeps the picture
// that came first while its call is busy and drops the newer ones, so its call
// only takes them in; a queue of the camera's own hands over the newest.
//
// Built with ARC.

#include "brovideo/camera.h"

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

#include <mach/mach_time.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <utility>

namespace brovideo {
namespace {
class AvfCamera;
}
}  // namespace brovideo

// `camera` outlives the calls: it empties the queue before it goes.
@interface BrovideoCameraDelegate : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate>
@property(nonatomic, assign) brovideo::AvfCamera* camera;
@end

namespace brovideo {
namespace {

int64_t steady_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// steady_ns() less the host clock, which AVFoundation stamps by: the host
// clock stands still while the machine sleeps and the steady clock does not,
// so they part, but not while pictures come.
int64_t steady_less_host_ns() {
    static const mach_timebase_info_data_t base = [] {
        mach_timebase_info_data_t b;
        mach_timebase_info(&b);
        return b;
    }();
    // Again if something came between the two.
    int64_t best = 0;
    uint64_t least = ~uint64_t{0};
    for (int i = 0; i < 3; ++i) {
        const uint64_t before = mach_absolute_time();
        const int64_t steady = steady_ns();
        const uint64_t gap = (mach_absolute_time() - before) * base.numer / base.denom;
        if (gap < least) {
            least = gap;
            best = steady - int64_t(before * base.numer / base.denom + gap / 2);
        }
        if (gap < 2000) break;
    }
    return best;
}

std::string utf8(NSString* s) { return s ? std::string(s.UTF8String) : std::string(); }

bool fail(std::string* err, const char* what, NSString* why) {
    if (err) *err = std::string(what) + ": " + utf8(why);
    return false;
}

NSArray<AVCaptureDevice*>* find_cameras() {
    NSMutableArray<AVCaptureDeviceType>* types = [NSMutableArray array];
    if (@available(macOS 10.15, *)) [types addObject:AVCaptureDeviceTypeBuiltInWideAngleCamera];
    if (@available(macOS 14.0, *)) {
        [types addObject:AVCaptureDeviceTypeExternal];
        [types addObject:AVCaptureDeviceTypeContinuityCamera];  // a phone: after what is plugged in
    } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        [types addObject:AVCaptureDeviceTypeExternalUnknown];
#pragma clang diagnostic pop
    }
    return [AVCaptureDeviceDiscoverySession discoverySessionWithDeviceTypes:types
                                                                  mediaType:AVMediaTypeVideo
                                                                   position:AVCaptureDevicePositionUnspecified]
        .devices;
}

AVCaptureDevice* pick(const std::string& id, std::string* err) {
    for (AVCaptureDevice* d in find_cameras())
        if (id.empty() || utf8(d.uniqueID) == id) return d;
    if (err) *err = id.empty() ? "no camera is plugged in" : "that camera is not plugged in";
    return nil;
}

// A mode, and what sets it.
struct Native {
    CameraMode mode;
    AVCaptureDeviceFormat* format = nil;
    CMTime period = kCMTimeInvalid;
};

bool is_nv12(FourCharCode c) {
    return c == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange || c == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
}

CameraWire wire_of(FourCharCode c) {
    switch (c) {
        case kCVPixelFormatType_422YpCbCr8:
        case kCVPixelFormatType_422YpCbCr8_yuvs:
        case kCVPixelFormatType_420YpCbCr8Planar:
        case kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange:
        case kCVPixelFormatType_420YpCbCr10BiPlanarFullRange:
        case kCVPixelFormatType_24RGB:
        case kCVPixelFormatType_32BGRA:
        case kCVPixelFormatType_32ARGB: return CameraWire::Uncompressed;
        case kCMVideoCodecType_JPEG:
        case kCMVideoCodecType_JPEG_OpenDML: return CameraWire::Mjpeg;
        default: return is_nv12(c) ? CameraWire::Uncompressed : CameraWire::Other;
    }
}

std::vector<Native> native_modes(AVCaptureDevice* device) {
    std::vector<Native> out;
    // NV12 comes as it is: ahead of what has to be converted.
    for (const bool nv12 : {true, false}) {
        for (AVCaptureDeviceFormat* f in device.formats) {
            const FourCharCode code = CMFormatDescriptionGetMediaSubType(f.formatDescription);
            if (is_nv12(code) != nv12) continue;
            const CMVideoDimensions size = CMVideoFormatDescriptionGetDimensions(f.formatDescription);
            const auto add = [&](double fps, CMTime period) {
                Native n;
                n.mode = {uint32_t(size.width), uint32_t(size.height), fps, wire_of(code)};
                n.format = f;
                n.period = period;
                const auto same = [&](const Native& o) {
                    return o.mode.width == n.mode.width && o.mode.height == n.mode.height &&
                           o.mode.wire == n.mode.wire && std::abs(o.mode.fps - fps) < 0.01;
                };
                if (std::none_of(out.begin(), out.end(), same)) out.push_back(n);
            };
            for (AVFrameRateRange* r in f.videoSupportedFrameRateRanges) {
                add(r.maxFrameRate, r.minFrameDuration);
                // A range takes any rate within it: the usual ones.
                for (const int fps : {240, 120, 90, 60, 50, 30, 25, 24, 15})
                    if (fps > r.minFrameRate + 0.01 && fps < r.maxFrameRate - 0.01) add(fps, CMTimeMake(1, fps));
                if (r.minFrameRate < r.maxFrameRate - 0.01) add(r.minFrameRate, r.maxFrameDuration);
            }
        }
    }
    return out;
}

std::vector<CameraMode> modes_of(const std::vector<Native>& natives) {
    std::vector<CameraMode> out;
    for (const Native& n : natives) out.push_back(n.mode);
    return out;
}

// The user's leave, asked for where they were never asked: waits for them.
bool allowed(std::string* err) {
    AVAuthorizationStatus status = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo];
    if (status == AVAuthorizationStatusNotDetermined) {
        NSBundle* app = NSBundle.mainBundle;
        if ([app.bundlePath hasSuffix:@".app"] && ![app objectForInfoDictionaryKey:@"NSCameraUsageDescription"]) {
            // macOS ends an app that asks without saying what for.
            if (err)
                *err = "this app's Info.plist has no NSCameraUsageDescription, so macOS will not let it ask to use the "
                       "camera";
            return false;
        }
        const dispatch_semaphore_t answered = dispatch_semaphore_create(0);
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo
                                 completionHandler:^(BOOL) { dispatch_semaphore_signal(answered); }];
        dispatch_semaphore_wait(answered, DISPATCH_TIME_FOREVER);
        status = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo];
    }
    if (status == AVAuthorizationStatusAuthorized) return true;
    if (err)
        *err = status == AVAuthorizationStatusNotDetermined
                   ? "macOS could not ask for leave to use the camera (is anyone logged in at its screen?)"
                   : "macOS does not let this program use the camera (System Settings, Privacy & Security, Camera)";
    return false;
}

// Why pictures stopped. Shared with the notices, which may still be under way
// when the camera goes.
struct Trouble {
    std::mutex m;
    std::string text;
    void set(std::string s) {
        std::lock_guard<std::mutex> lk(m);
        text = std::move(s);
    }
};

class AvfCamera final : public Camera {
public:
    explicit AvfCamera(CameraFn fn) : fn_(std::move(fn)) {}

    ~AvfCamera() override {
        @autoreleasepool {
            for (id notice in notices_) [NSNotificationCenter.defaultCenter removeObserver:notice];
            [output_ setSampleBufferDelegate:nil queue:nil];
            [session_ stopRunning];
            // What is running, and what is already on its way.
            if (queue_) dispatch_sync(queue_, ^{});
            delegate_.camera = nullptr;
            keep(nullptr);
            if (hand_queue_) dispatch_sync(hand_queue_, ^{});
        }
    }

    bool open(AVCaptureDevice* device, const CameraConfig& config, std::string* err) {
        device_ = device;
        info_ = {utf8(device.uniqueID), utf8(device.localizedName)};
        const std::vector<Native> natives = native_modes(device);
        const std::vector<CameraMode> modes = modes_of(natives);
        const CameraMode* chosen = choose_camera_mode(modes, config);
        if (!chosen) {
            if (err) *err = "the camera offers no pictures";
            return false;
        }
        mode_ = *chosen;
        const Native& native = natives[size_t(chosen - modes.data())];

        NSError* error = nil;
        AVCaptureDeviceInput* input = [AVCaptureDeviceInput deviceInputWithDevice:device error:&error];
        if (!input) return fail(err, "opening the camera", error.localizedDescription);
        session_ = [[AVCaptureSession alloc] init];
        output_ = [[AVCaptureVideoDataOutput alloc] init];
        output_.alwaysDiscardsLateVideoFrames = YES;
        // As the camera makes it, where that is NV12.
        const FourCharCode made = CMFormatDescriptionGetMediaSubType(native.format.formatDescription);
        output_.videoSettings = @{
            (__bridge NSString*)kCVPixelBufferPixelFormatTypeKey :
                @(is_nv12(made) ? made : FourCharCode(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange))
        };
        const dispatch_queue_attr_t prompt =
            dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
        queue_ = dispatch_queue_create("brovideo.camera.in", prompt);
        hand_queue_ = dispatch_queue_create("brovideo.camera", prompt);
        delegate_ = [[BrovideoCameraDelegate alloc] init];
        delegate_.camera = this;
        [output_ setSampleBufferDelegate:delegate_ queue:queue_];

        [session_ beginConfiguration];
        const bool fits = [session_ canAddInput:input] && [session_ canAddOutput:output_];
        if (fits) {
            [session_ addInput:input];
            [session_ addOutput:output_];
        }
        [session_ commitConfiguration];
        if (!fits) return fail(err, "opening the camera", @"macOS would not take it");

        listen();
        // Held until it runs: starting would else put back a mode of the session's.
        if (![device lockForConfiguration:&error]) return fail(err, "setting the camera's mode", error.localizedDescription);
        bool set = set_mode(native, err);
        if (set) {
            [session_ startRunning];
            if (session_.running && ![device.activeFormat isEqual:native.format]) set = set_mode(native, err);
        }
        [device unlockForConfiguration];
        if (!set) return false;
        if (!session_.running) {
            const std::string why = trouble();
            if (err) *err = "starting the camera: " + (why.empty() ? std::string("macOS would not") : why);
            return false;
        }
        // (A setting it does not have is no reason not to open.)
        set_controls(config.controls, nullptr);
        return true;
    }

    [[nodiscard]] const CameraInfo& info() const override { return info_; }
    [[nodiscard]] CameraMode mode() const override { return mode_; }

    [[nodiscard]] CameraStats stats() const override {
        std::lock_guard<std::mutex> lk(m_);
        return stats_;
    }

    [[nodiscard]] std::string trouble() const override {
        @autoreleasepool {
            if (!device_.connected) return "the camera is gone";
            if (@available(macOS 11.0, *))
                if (device_.suspended) return "the camera is asleep (is the lid shut?)";
        }
        std::lock_guard<std::mutex> lk(trouble_->m);
        return trouble_->text;
    }

    // macOS lets a program hand a setting to the camera, and set no value of
    // its own (what does that is there on iOS only).
    bool set_controls(const CameraControls& c, std::string* err) override {
        if (!c.exposure && !c.gain && !c.focus && !c.white_balance) return true;
        @autoreleasepool {
            NSError* error = nil;
            if (![device_ lockForConfiguration:&error]) return fail(err, "setting the camera", error.localizedDescription);
            std::string missing;
            const auto need = [&](bool ok, const char* what) {
                if (!ok) missing += (missing.empty() ? "" : ", ") + std::string(what);
            };
            if (c.exposure) {
                const bool can = *c.exposure <= 0.0 &&
                                 [device_ isExposureModeSupported:AVCaptureExposureModeContinuousAutoExposure];
                if (can) device_.exposureMode = AVCaptureExposureModeContinuousAutoExposure;
                need(can, "exposure");
            }
            if (c.focus) {
                const bool can = *c.focus < 0.0 && [device_ isFocusModeSupported:AVCaptureFocusModeContinuousAutoFocus];
                if (can) device_.focusMode = AVCaptureFocusModeContinuousAutoFocus;
                need(can, "focus");
            }
            if (c.gain) need(false, "gain");
            if (c.white_balance) {
                const bool can = *c.white_balance <= 0.0 &&
                                 [device_ isWhiteBalanceModeSupported:AVCaptureWhiteBalanceModeContinuousAutoWhiteBalance];
                if (can) device_.whiteBalanceMode = AVCaptureWhiteBalanceModeContinuousAutoWhiteBalance;
                need(can, "white balance");
            }
            [device_ unlockForConfiguration];
            if (missing.empty()) return true;
            if (err) *err = "macOS would not take: " + missing;
            return false;
        }
    }

    // From the output, on its queue.
    void on_sample(CMSampleBufferRef sample) {
        // One that was still waiting gives way, and its turn is this one's.
        if (!keep(sample)) dispatch_async(hand_queue_, ^{ hand_over(); });
    }

private:
    // Makes `sample` the newest; true if there was one not handed over yet.
    bool keep(CMSampleBufferRef sample) {
        if (sample) CFRetain(sample);
        CMSampleBufferRef old = nullptr;
        {
            std::lock_guard<std::mutex> lk(newest_m_);
            old = std::exchange(newest_, sample);
        }
        if (old) CFRelease(old);
        return old != nullptr;
    }

    void hand_over() {
        CMSampleBufferRef sample = nullptr;
        {
            std::lock_guard<std::mutex> lk(newest_m_);
            sample = std::exchange(newest_, nullptr);
        }
        if (!sample) return;
        deliver(sample);
        CFRelease(sample);
    }

    void deliver(CMSampleBufferRef sample) {
        const CVImageBufferRef picture = CMSampleBufferGetImageBuffer(sample);
        if (!picture || !is_nv12(CVPixelBufferGetPixelFormatType(picture)) ||
            CVPixelBufferLockBaseAddress(picture, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess)
            return;
        CameraFrame f;
        f.width = uint32_t(CVPixelBufferGetWidth(picture));
        f.height = uint32_t(CVPixelBufferGetHeight(picture));
        f.y = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(picture, 0));
        f.uv = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(picture, 1));
        f.stride = uint32_t(CVPixelBufferGetBytesPerRowOfPlane(picture, 0));
        const size_t uv_stride = CVPixelBufferGetBytesPerRowOfPlane(picture, 1);
        if (f.y && f.uv && uv_stride != f.stride) {
            // A frame has one stride for both.
            const size_t rows = (f.height + 1) / 2, bytes = std::min<size_t>(uv_stride, f.stride);
            uv_.resize(rows * f.stride);
            for (size_t r = 0; r < rows; ++r) std::memcpy(uv_.data() + r * f.stride, f.uv + r * uv_stride, bytes);
            f.uv = uv_.data();
        }
        f.full_range = CVPixelBufferGetPixelFormatType(picture) == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        // (What replaces it needs macOS 12.)
        const CFTypeRef matrix = CVBufferGetAttachment(picture, kCVImageBufferYCbCrMatrixKey, nullptr);
#pragma clang diagnostic pop
        f.bt709 = matrix && CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2);
        f.arrived_ns = steady_ns();
        f.taken_ns = taken_at(CMSampleBufferGetPresentationTimeStamp(sample));
        const int64_t age = f.arrived_ns - f.taken_ns;
        if (age < 0 || age > 1'000'000'000) f.taken_ns = f.arrived_ns;
        if (f.y && f.uv) {
            count(f);
            fn_(f);
        }
        CVPixelBufferUnlockBaseAddress(picture, kCVPixelBufferLock_ReadOnly);
    }

    bool set_mode(const Native& n, std::string* err) {
        // (It throws at what it will not take.)
        @try {
            device_.activeFormat = n.format;
            device_.activeVideoMinFrameDuration = n.period;
            device_.activeVideoMaxFrameDuration = n.period;
            return true;
        } @catch (NSException* e) {
            return fail(err, "setting the camera's mode", e.reason);
        }
    }

    // 0, which is not believed, where it cannot be told.
    int64_t taken_at(CMTime t) const {
        CMClockRef clock = nullptr;
        if (@available(macOS 12.3, *)) {
            clock = session_.synchronizationClock;
        } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            clock = session_.masterClock;
#pragma clang diagnostic pop
        }
        const CMClockRef host = CMClockGetHostTimeClock();
        if (clock && clock != host) t = CMSyncConvertTime(t, clock, host);
        if (!CMTIME_IS_NUMERIC(t)) return 0;
        return CMTimeConvertScale(t, 1'000'000'000, kCMTimeRoundingMethod_Default).value + steady_less_host_ns();
    }

    void listen() {
        NSNotificationCenter* center = NSNotificationCenter.defaultCenter;
        const std::shared_ptr<Trouble> trouble = trouble_;
        const auto on = [&](NSNotificationName name, id of, void (^then)(NSNotification*)) {
            [notices_ addObject:[center addObserverForName:name object:of queue:nil usingBlock:then]];
        };
        on(AVCaptureDeviceWasDisconnectedNotification, device_,
           ^(NSNotification*) { trouble->set("the camera is gone"); });
        on(AVCaptureSessionRuntimeErrorNotification, session_, ^(NSNotification* n) {
            NSError* e = n.userInfo[AVCaptureSessionErrorKey];
            trouble->set("the camera stopped: " + utf8(e.localizedDescription));
        });
        on(AVCaptureSessionWasInterruptedNotification, session_,
           ^(NSNotification*) { trouble->set("macOS interrupted the camera"); });
        on(AVCaptureSessionInterruptionEndedNotification, session_, ^(NSNotification*) { trouble->set({}); });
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
    AVCaptureDevice* device_ = nil;
    AVCaptureSession* session_ = nil;
    AVCaptureVideoDataOutput* output_ = nil;
    BrovideoCameraDelegate* delegate_ = nil;
    dispatch_queue_t queue_ = nil;       // pictures come in on it
    dispatch_queue_t hand_queue_ = nil;  // and go out on it
    std::mutex newest_m_;
    CMSampleBufferRef newest_ = nullptr;  // not handed over yet
    NSMutableArray* notices_ = [NSMutableArray array];
    const std::shared_ptr<Trouble> trouble_ = std::make_shared<Trouble>();
    std::vector<uint8_t> uv_;
    int64_t last_ns_ = 0, since_ns_ = 0;
    uint64_t since_index_ = 0;
    mutable std::mutex m_;
    CameraStats stats_;
};

}  // namespace

std::vector<CameraInfo> cameras(std::string*) {
    @autoreleasepool {
        std::vector<CameraInfo> out;
        for (AVCaptureDevice* d in find_cameras()) out.push_back({utf8(d.uniqueID), utf8(d.localizedName)});
        return out;
    }
}

std::vector<CameraMode> camera_modes(const std::string& id, std::string* err) {
    @autoreleasepool {
        AVCaptureDevice* device = pick(id, err);
        return device ? modes_of(native_modes(device)) : std::vector<CameraMode>();
    }
}

std::unique_ptr<Camera> open_camera(const CameraConfig& config, CameraFn on_frame, std::string* err) {
    @autoreleasepool {
        AVCaptureDevice* device = pick(config.id, err);
        if (!device || !allowed(err)) return nullptr;
        auto camera = std::make_unique<AvfCamera>(std::move(on_frame));
        if (!camera->open(device, config, err)) return nullptr;
        return camera;
    }
}

}  // namespace brovideo

@implementation BrovideoCameraDelegate
- (void)captureOutput:(AVCaptureOutput*)output
    didOutputSampleBuffer:(CMSampleBufferRef)sample
           fromConnection:(AVCaptureConnection*)connection {
    (void)output;
    (void)connection;
    if (self.camera) self.camera->on_sample(sample);
}
@end
