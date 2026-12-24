// Cameras: the parts that need none (choosing a mode, NV12 to RGBA), and a
// look at the machine's own.
//
//   test_camera                     the checks; opens no camera
//   test_camera --list              the cameras here and their modes
//   test_camera --watch [NAME] [WxH@FPS] [EXPOSURE_MS] [BUSY_MS] [mjpeg]
//                                   five seconds of one: rate, gaps, delay,
//                                   each picture held for BUSY_MS

#include "brovideo/camera.h"
#include "check.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

using namespace brovideo;

namespace {

void test_choice() {
    const std::vector<CameraMode> modes = {
        {640, 480, 30, CameraWire::Uncompressed},  {1280, 720, 60, CameraWire::Mjpeg},
        {1920, 1080, 5, CameraWire::Uncompressed}, {1920, 1080, 30, CameraWire::Mjpeg},
        {1920, 1080, 60, CameraWire::Mjpeg},       {1920, 1080, 60, CameraWire::Uncompressed},
        {3840, 2160, 30, CameraWire::Mjpeg},
    };
    const auto pick = [&](uint32_t w, uint32_t h, double fps) {
        CameraConfig c;
        c.width = w;
        c.height = h;
        c.fps = fps;
        return int(choose_camera_mode(modes, c) - modes.data());
    };
    CHECK_EQ(pick(1920, 1080, 60), 5);  // the same mode unpacked beats MJPEG
    CHECK_EQ(pick(1920, 1080, 30), 3);  // MJPEG at the rate beats 5 a second without
    CHECK_EQ(pick(1280, 720, 120), 1);  // the size, at the most it does
    CHECK_EQ(pick(1600, 900, 60), 5);   // larger, not smaller
    CHECK_EQ(pick(7680, 4320, 30), 6);  // the largest there is
    CHECK_EQ(pick(640, 480, 29.97), 0);
    CameraConfig packed;
    packed.wire = CameraWire::Mjpeg;
    CHECK_EQ(int(choose_camera_mode(modes, packed) - modes.data()), 4);
    CHECK_EQ(choose_camera_mode({}, {}) == nullptr, true);
}

void test_colour() {
    // One 2x2 block a colour, limited-range BT.709 and full-range BT.601.
    const auto rgba = [](uint8_t y, uint8_t u, uint8_t v, bool full, bool bt709) {
        const uint8_t ys[4] = {y, y, y, y}, uv[2] = {u, v};
        CameraFrame f;
        f.width = f.height = f.stride = 2;
        f.y = ys;
        f.uv = uv;
        f.full_range = full;
        f.bt709 = bt709;
        uint8_t out[16];
        camera_to_rgba(f, 0, 0, 2, 2, out, 8);
        CHECK_EQ(std::memcmp(out, out + 12, 4), 0);
        return std::vector<int>{out[0], out[1], out[2], out[3]};
    };
    const auto near = [](const std::vector<int>& a, int r, int g, int b) {
        return std::abs(a[0] - r) <= 2 && std::abs(a[1] - g) <= 2 && std::abs(a[2] - b) <= 2 && a[3] == 255;
    };
    CHECK_EQ(near(rgba(16, 128, 128, false, true), 0, 0, 0), true);
    CHECK_EQ(near(rgba(235, 128, 128, false, true), 255, 255, 255), true);
    CHECK_EQ(near(rgba(63, 102, 240, false, true), 255, 0, 0), true);
    CHECK_EQ(near(rgba(32, 240, 118, false, true), 0, 0, 255), true);
    CHECK_EQ(near(rgba(76, 85, 255, true, false), 255, 0, 0), true);
    CHECK_EQ(near(rgba(150, 44, 21, true, false), 0, 255, 0), true);

    // A rectangle that starts on an odd pixel takes the colour of its pair.
    const uint8_t y[16] = {76, 76, 150, 150, 76, 76, 150, 150, 76, 76, 150, 150, 76, 76, 150, 150};
    const uint8_t uv[8] = {85, 255, 44, 21, 85, 255, 44, 21};
    CameraFrame f;
    f.width = f.height = f.stride = 4;
    f.y = y;
    f.uv = uv;
    f.full_range = true;
    uint8_t out[8];
    camera_to_rgba(f, 1, 1, 2, 1, out, 8);
    CHECK_EQ(out[0] > 250 && out[1] < 5 && out[4] < 5 && out[5] > 250, true);
}

int list() {
    std::string err;
    for (const CameraInfo& c : cameras(&err)) {
        std::printf("%s\n    %s\n", c.name.c_str(), c.id.c_str());
        for (const CameraMode& m : camera_modes(c.id, &err))
            std::printf("    %4ux%-4u %7.2f fps  %s\n", m.width, m.height, m.fps, camera_wire_name(m.wire));
    }
    if (!err.empty()) std::printf("%s\n", err.c_str());
    return 0;
}

int watch(int argc, char** argv) {
    CameraConfig config;
    std::string err;
    if (argc > 2)
        for (const CameraInfo& c : cameras(&err))
            if (c.name.find(argv[2]) != std::string::npos) config.id = c.id;
    if (argc > 3) std::sscanf(argv[3], "%ux%u@%lf", &config.width, &config.height, &config.fps);
    if (argc > 4) config.controls.exposure = std::atof(argv[4]) / 1000.0;
    if (argc > 6) config.wire = std::string(argv[6]) == "mjpeg" ? CameraWire::Mjpeg : CameraWire::Uncompressed;
    const int busy_ms = argc > 5 ? std::atoi(argv[5]) : 0;
    std::atomic<double> light{0.0};
    const auto camera = open_camera(config, [&](const CameraFrame& f) {
        double sum = 0.0;
        for (uint32_t x = 0; x < f.width; ++x) sum += f.y[size_t(f.height / 2) * f.stride + x];
        light = sum / f.width;
        if (busy_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(busy_ms));
    }, &err);
    if (!camera) {
        std::printf("%s\n", err.c_str());
        return 1;
    }
    const CameraMode m = camera->mode();
    std::printf("%s: %ux%u at %.2f fps, %s\n", camera->info().name.c_str(), m.width, m.height, m.fps,
                camera_wire_name(m.wire));
    for (int i = 0; i < 5; ++i) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const CameraStats s = camera->stats();
        std::printf("%llu pictures, %.2f fps, %llu late, %.1f ms from taken to here, middle row %.0f  %s\n",
                    static_cast<unsigned long long>(s.frames), s.fps, static_cast<unsigned long long>(s.late),
                    s.arrival_ms, light.load(), camera->trouble().c_str());
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && !std::strcmp(argv[1], "--list")) return list();
    if (argc > 1 && !std::strcmp(argv[1], "--watch")) return watch(argc, argv);
    test_choice();
    test_colour();
    return check::finish();
}
