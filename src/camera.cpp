// What cameras have in common on every system: choosing a mode, and NV12 to RGBA.

#include "brovideo/camera.h"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace brovideo {

const char* camera_wire_name(CameraWire w) noexcept {
    switch (w) {
        case CameraWire::Uncompressed: return "uncompressed";
        case CameraWire::Mjpeg: return "mjpeg";
        case CameraWire::Other: break;
    }
    return "other";
}

const CameraMode* choose_camera_mode(const std::vector<CameraMode>& modes, const CameraConfig& config) {
    // Lower is better, the first difference deciding. Smaller than wanted is
    // worse than any amount larger: pixels of an eye cannot be had back.
    const auto cost = [&](const CameraMode& m) {
        const bool small = m.width < config.width || m.height < config.height;
        const double area = double(m.width) * m.height, wanted = double(config.width) * config.height;
        const double size = std::abs(std::log(std::max(area, 1.0) / std::max(wanted, 1.0)));
        // (29.97 is 30.)
        const bool slow = m.fps < config.fps * 0.99;
        const double rate = std::round(std::abs(m.fps - config.fps));
        return std::make_tuple(small, size, slow, rate, config.wire && m.wire != *config.wire, int(m.wire));
    };
    const auto best = std::min_element(modes.begin(), modes.end(),
                                       [&](const CameraMode& a, const CameraMode& b) { return cost(a) < cost(b); });
    return best == modes.end() ? nullptr : &*best;
}

void camera_to_rgba(const CameraFrame& f, uint32_t x0, uint32_t y0, uint32_t width, uint32_t height, uint8_t* out,
                    uint32_t out_stride) {
    if (!f.y || !f.uv || x0 >= f.width || y0 >= f.height) return;
    width = std::min(width, f.width - x0);
    height = std::min(height, f.height - y0);

    // R = Y' + rv V, G = Y' - gu U - gv V, B = Y' + bu U, in 16.16.
    const double kr = f.bt709 ? 0.2126 : 0.299, kb = f.bt709 ? 0.0722 : 0.114, kg = 1.0 - kr - kb;
    const double ys = f.full_range ? 1.0 : 255.0 / 219.0, cs = f.full_range ? 1.0 : 255.0 / 224.0;
    const auto fixed = [](double v) { return int32_t(std::lround(v * 65536.0)); };
    const int32_t y_mul = fixed(ys), y_off = f.full_range ? 0 : 16;
    const int32_t rv = fixed(cs * 2.0 * (1.0 - kr)), bu = fixed(cs * 2.0 * (1.0 - kb));
    const int32_t gu = fixed(cs * 2.0 * (1.0 - kb) * kb / kg), gv = fixed(cs * 2.0 * (1.0 - kr) * kr / kg);
    const auto byte = [](int32_t v) { return uint8_t(std::clamp((v + 32768) >> 16, 0, 255)); };

    for (uint32_t row = 0; row < height; ++row) {
        const uint8_t* y = f.y + size_t(y0 + row) * f.stride + x0;
        const uint8_t* uv = f.uv + size_t((y0 + row) / 2) * f.stride;
        uint8_t* p = out + size_t(row) * out_stride;
        for (uint32_t i = 0; i < width; ++i, p += 4) {
            const uint32_t c = (x0 + i) & ~1u;
            const int32_t u = int32_t(uv[c]) - 128, v = int32_t(uv[c + 1]) - 128;
            const int32_t l = (int32_t(y[i]) - y_off) * y_mul;
            p[0] = byte(l + rv * v);
            p[1] = byte(l - gu * u - gv * v);
            p[2] = byte(l + bu * u);
            p[3] = 255;
        }
    }
}

#if !defined(BROVIDEO_HAVE_CAMERA)

std::vector<CameraInfo> cameras(std::string* err) {
    if (err) *err = "this build reads no cameras";
    return {};
}

std::vector<CameraMode> camera_modes(const std::string&, std::string* err) {
    if (err) *err = "this build reads no cameras";
    return {};
}

std::unique_ptr<Camera> open_camera(const CameraConfig&, CameraFn, std::string* err) {
    if (err) *err = "this build reads no cameras";
    return nullptr;
}

#endif

}  // namespace brovideo
