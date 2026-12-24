#pragma once
// Cameras: what is plugged in, what each can do, and its pictures as they
// arrive, on the camera's own thread and stamped with when they were taken.
//
// Built for tracking a face with as little delay as the camera allows: a
// picture is handed over the moment it is ready, never queued behind an older
// one, and says on the steady clock when the camera took it, so what is made
// of it can be carried forward to when it is shown.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace brovideo {

struct CameraInfo {
    std::string id;    // the system's name for it: the same every time it is plugged in there
    std::string name;  // for people
};

// How a camera sends its pictures. All reach the caller as NV12.
enum class CameraWire : uint8_t {
    Uncompressed = 0,  // NV12, YUY2 and the like
    Mjpeg = 1,         // each picture a JPEG: what USB cameras need for big or fast modes
    Other = 2,
};

[[nodiscard]] const char* camera_wire_name(CameraWire) noexcept;  // "uncompressed", "mjpeg", "other"

struct CameraMode {
    uint32_t width = 0;
    uint32_t height = 0;
    double fps = 0.0;
    CameraWire wire = CameraWire::Uncompressed;
};

// The camera's own settings. Unset leaves it as it is; closing the camera puts
// back what was changed.
struct CameraControls {
    // Seconds each picture is exposed; 0 hands it back to the camera. A camera
    // left to itself lengthens this in a dim room until pictures blur and,
    // past a frame's time, until fewer of them come.
    std::optional<double> exposure;
    std::optional<double> gain;           // 0..1 over the camera's range
    std::optional<double> focus;          // 0..1 over the camera's range; below 0: automatic
    std::optional<double> white_balance;  // kelvin; 0: automatic
};

struct CameraConfig {
    std::string id;  // from cameras(), real ones before made-up ones; empty: the first
    // What is wanted. The nearest mode the camera has is taken: the size
    // first, then the rate, then the wire that costs the least to unpack.
    uint32_t width = 1920;
    uint32_t height = 1080;
    double fps = 60.0;
    std::optional<CameraWire> wire;  // only when two modes are otherwise as good; unset: the least to unpack
    CameraControls controls;
};

// One picture, NV12, valid during the call that hands it over.
struct CameraFrame {
    uint64_t index = 0;  // counts what the camera delivered, from 0
    uint32_t width = 0;
    uint32_t height = 0;
    const uint8_t* y = nullptr;   // `height` rows, `stride` bytes apart
    const uint8_t* uv = nullptr;  // (height + 1) / 2 rows of interleaved U V, `stride` bytes apart
    uint32_t stride = 0;
    bool full_range = false;  // Y runs 0..255 rather than 16..235
    bool bt709 = false;       // else BT.601
    // On the steady clock (std::chrono::steady_clock's own).
    int64_t taken_ns = 0;    // when the camera says it took it
    int64_t arrived_ns = 0;  // when it was here, unpacked
};

struct CameraStats {
    uint64_t frames = 0;
    uint64_t late = 0;          // gaps longer than one and a half periods
    double fps = 0.0;           // as measured over the last second or so
    double arrival_ms = 0.0;    // taken to arrived, smoothed
};

class Camera {
public:
    virtual ~Camera() = default;  // no call is running or comes once this returns
    [[nodiscard]] virtual const CameraInfo& info() const = 0;
    [[nodiscard]] virtual CameraMode mode() const = 0;
    [[nodiscard]] virtual CameraStats stats() const = 0;
    // False with *err when one of them could not be set; the others are.
    virtual bool set_controls(const CameraControls& controls, std::string* err = nullptr) = 0;
    // Empty while pictures come; else why they stopped (unplugged, taken).
    [[nodiscard]] virtual std::string trouble() const = 0;
};

// Called on the camera's thread. Taking longer than a frame's time drops
// pictures rather than letting them queue.
using CameraFn = std::function<void(const CameraFrame&)>;

[[nodiscard]] std::vector<CameraInfo> cameras(std::string* err = nullptr);
[[nodiscard]] std::vector<CameraMode> camera_modes(const std::string& id, std::string* err = nullptr);
[[nodiscard]] std::unique_ptr<Camera> open_camera(const CameraConfig& config, CameraFn on_frame,
                                                  std::string* err = nullptr);

// The mode of `modes` open_camera takes for `config`; null when there is none.
[[nodiscard]] const CameraMode* choose_camera_mode(const std::vector<CameraMode>& modes, const CameraConfig& config);

// NV12 to RGBA8, `out_stride` bytes a row, of the picture's rectangle at x, y.
void camera_to_rgba(const CameraFrame& frame, uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint8_t* out,
                    uint32_t out_stride);

}  // namespace brovideo
