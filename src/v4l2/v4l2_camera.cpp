// Cameras through V4L2: a few mapped buffers, a thread that waits for one to
// fill, takes the newest and hands the older ones straight back, so nothing
// queues between the camera and its user.

#include "brovideo/camera.h"
#include "v4l2_unpack.h"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <thread>
#include <utility>

namespace brovideo {
namespace {

namespace fs = std::filesystem;

// The one being read, the one being filled, and two for a caller that is late.
// More would add no delay, as only the newest is taken, and no use either.
constexpr uint32_t kBuffers = 4;

int64_t steady_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int control(int fd, unsigned long request, void* arg) {
    int r;
    do r = ioctl(fd, request, arg);
    while (r < 0 && errno == EINTR);
    return r;
}

bool fail(std::string* err, const char* what, int code) {
    if (!err) return false;
    *err = std::string(what) + ": ";
    if (code == EACCES || code == EPERM) *err += "this user may not use it (the video group, or a seat, lets one)";
    else if (code == EBUSY) *err += "another program has the camera";
    else if (code == ENODEV || code == ENXIO || code == ENOENT) *err += "the camera is gone";
    else *err += std::strerror(code);
    return false;
}

class Fd {
public:
    explicit Fd(int fd = -1) : fd_(fd) {}
    Fd(Fd&& o) noexcept : fd_(std::exchange(o.fd_, -1)) {}
    Fd& operator=(Fd&& o) noexcept {
        std::swap(fd_, o.fd_);
        return *this;
    }
    ~Fd() {
        if (fd_ >= 0) ::close(fd_);
    }
    [[nodiscard]] int get() const { return fd_; }

private:
    int fd_;
};

// A mode, and the camera's own format and interval for it.
struct Native {
    CameraMode mode;
    uint32_t format = 0;
    v4l2_fract interval{};
};

bool is_jpeg(uint32_t format) { return format == V4L2_PIX_FMT_MJPEG || format == V4L2_PIX_FMT_JPEG; }

// Only what is unpacked here: a mode listed is a mode that opens.
bool readable(uint32_t format) {
    return format == V4L2_PIX_FMT_NV12 || format == V4L2_PIX_FMT_YUYV || format == V4L2_PIX_FMT_UYVY ||
           (is_jpeg(format) && v4l2::JpegUnpacker::available());
}

std::vector<uint32_t> formats_of(int fd) {
    std::vector<uint32_t> out;
    v4l2_fmtdesc d{};
    d.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    for (; control(fd, VIDIOC_ENUM_FMT, &d) == 0; ++d.index) {
        if (!readable(d.pixelformat) || (d.flags & V4L2_FMT_FLAG_EMULATED)) continue;
        // NV12 comes as it is: ahead of what has to be converted.
        out.insert(d.pixelformat == V4L2_PIX_FMT_NV12 ? out.begin() : out.end(), d.pixelformat);
    }
    return out;
}

double seconds(const v4l2_fract& f) { return f.denominator ? double(f.numerator) / f.denominator : 0.0; }

std::vector<v4l2_fract> intervals_of(int fd, uint32_t format, uint32_t width, uint32_t height) {
    std::vector<v4l2_fract> out;
    v4l2_frmivalenum e{};
    e.pixel_format = format;
    e.width = width;
    e.height = height;
    for (; control(fd, VIDIOC_ENUM_FRAMEINTERVALS, &e) == 0; ++e.index) {
        if (e.type == V4L2_FRMIVAL_TYPE_DISCRETE) {
            out.push_back(e.discrete);
            continue;
        }
        // Any between two: the fastest, and the usual ones slower than it.
        out.push_back(e.stepwise.min);
        for (const uint32_t fps : {120u, 90u, 60u, 30u, 15u}) {
            const v4l2_fract f{1, fps};
            if (seconds(f) > seconds(e.stepwise.min) * 1.001 && seconds(f) <= seconds(e.stepwise.max)) out.push_back(f);
        }
        break;
    }
    if (out.empty()) out.push_back({0, 0});  // it does not say
    return out;
}

std::vector<Native> native_modes(int fd) {
    std::vector<Native> out;
    for (const uint32_t format : formats_of(fd)) {
        const auto add = [&](uint32_t w, uint32_t h) {
            for (const v4l2_fract& i : intervals_of(fd, format, w, h)) {
                const double s = seconds(i);
                out.push_back({{w, h, s > 0.0 ? 1.0 / s : 0.0,
                                is_jpeg(format) ? CameraWire::Mjpeg : CameraWire::Uncompressed}, format, i});
            }
        };
        v4l2_frmsizeenum e{};
        e.pixel_format = format;
        for (; control(fd, VIDIOC_ENUM_FRAMESIZES, &e) == 0; ++e.index) {
            if (e.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
                add(e.discrete.width, e.discrete.height);
                continue;
            }
            const auto& r = e.stepwise;
            const auto on = [](uint32_t v, uint32_t least, uint32_t most, uint32_t step) {
                return v >= least && v <= most && (v - least) % std::max(step, 1u) == 0;
            };
            static constexpr uint32_t kUsual[][2] = {{640, 360}, {640, 480}, {800, 600}, {1280, 720},
                                                     {1920, 1080}, {2560, 1440}, {3840, 2160}};
            for (const auto& s : kUsual)
                if (on(s[0], r.min_width, r.max_width, r.step_width) && on(s[1], r.min_height, r.max_height, r.step_height))
                    add(s[0], s[1]);
            add(r.max_width, r.max_height);
            break;
        }
    }
    return out;
}

std::vector<CameraMode> modes_of(const std::vector<Native>& natives) {
    std::vector<CameraMode> out;
    for (const Native& n : natives) out.push_back(n.mode);
    return out;
}

struct Found {
    CameraInfo info;
    Fd fd;
    bool made_up = false;
};

// udev's links to a node: by-id follows the camera to any port (two alike
// without serial numbers share one, which leads to just one of them), by-path
// the port.
std::string lasting_name(const fs::path& node) {
    for (const char* dir : {"/dev/v4l/by-id", "/dev/v4l/by-path"}) {
        std::error_code ec;
        std::vector<std::string> links;
        for (const auto& link : fs::directory_iterator(dir, ec))
            if (std::error_code bad; fs::canonical(link.path(), bad) == node) links.push_back(link.path());
        if (!links.empty()) return *std::min_element(links.begin(), links.end());
    }
    return node;
}

// A camera that is a program's (v4l2loopback) hangs off no bus; the kernel's test
// camera claims the platform's.
bool is_made_up(const fs::path& node, const v4l2_capability& cap) {
    std::error_code ec;
    const std::string device = fs::canonical("/sys/class/video4linux" / node.filename(), ec);
    return device.starts_with("/sys/devices/virtual/") ||
           !std::strncmp(reinterpret_cast<const char*>(cap.driver), "vivid", sizeof cap.driver);
}

std::vector<Found> find_cameras(std::string* err) {
    std::vector<std::pair<int, fs::path>> nodes;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator("/dev", ec)) {
        int n = 0, used = 0;
        const std::string name = e.path().filename();
        if (std::sscanf(name.c_str(), "video%d%n", &n, &used) == 1 && size_t(used) == name.size())
            nodes.emplace_back(n, e.path());
    }
    std::sort(nodes.begin(), nodes.end());

    std::vector<Found> out;
    for (const auto& [n, path] : nodes) {
        Found f;
        f.fd = Fd(::open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC));
        if (f.fd.get() < 0) {
            if (errno == EACCES) fail(err, path.c_str(), errno);
            continue;
        }
        v4l2_capability cap{};
        if (control(f.fd.get(), VIDIOC_QUERYCAP, &cap) < 0) continue;
        // A camera has more nodes than the one its pictures come from.
        const uint32_t caps = cap.capabilities & V4L2_CAP_DEVICE_CAPS ? cap.device_caps : cap.capabilities;
        if (!(caps & V4L2_CAP_VIDEO_CAPTURE) || !(caps & V4L2_CAP_STREAMING) || formats_of(f.fd.get()).empty()) continue;
        f.info.name.assign(reinterpret_cast<const char*>(cap.card),
                           strnlen(reinterpret_cast<const char*>(cap.card), sizeof cap.card));
        f.info.id = lasting_name(path);
        f.made_up = is_made_up(path, cap);
        out.push_back(std::move(f));
    }
    std::stable_partition(out.begin(), out.end(), [](const Found& f) { return !f.made_up; });
    return out;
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

class V4l2Camera final : public Camera {
public:
    explicit V4l2Camera(CameraFn fn) : fn_(std::move(fn)) {}

    ~V4l2Camera() override {
        if (thread_.joinable()) {
            const uint64_t one = 1;
            [[maybe_unused]] const auto n = ::write(stop_.get(), &one, sizeof one);
            thread_.join();
        }
        int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (fd_.get() >= 0) control(fd_.get(), VIDIOC_STREAMOFF, &type);
        put_back();
        for (const Buffer& b : buffers_) ::munmap(b.data, b.size);
    }

    bool open(Found found, const CameraConfig& config, std::string* err) {
        info_ = std::move(found.info);
        fd_ = std::move(found.fd);
        const std::vector<Native> natives = native_modes(fd_.get());
        const std::vector<CameraMode> modes = modes_of(natives);
        const CameraMode* chosen = choose_camera_mode(modes, config);
        if (!chosen) {
            if (err) *err = "the camera offers no pictures";
            return false;
        }
        mode_ = *chosen;
        if (!set_mode(natives[size_t(chosen - modes.data())], err)) return false;
        // (A setting it does not have is no reason not to open.)
        set_controls(config.controls, nullptr);
        if (!map_buffers(err)) return false;
        int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (control(fd_.get(), VIDIOC_STREAMON, &type) < 0) return fail(err, "starting the camera", errno);
        stop_ = Fd(::eventfd(0, EFD_CLOEXEC));
        if (stop_.get() < 0) return fail(err, "starting the camera", errno);
        thread_ = std::thread([this] { run(); });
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
        std::string missing;
        const auto need = [&](bool ok, const char* what) {
            if (!ok) missing += (missing.empty() ? "" : ", ") + std::string(what);
        };
        // What is automatic goes off before the value: until then it is not taken.
        if (c.exposure) need(set_exposure(*c.exposure), "exposure");
        if (c.gain) {
            set(V4L2_CID_AUTOGAIN, 0);
            need(set_at(V4L2_CID_GAIN, *c.gain), "gain");
        }
        if (c.focus) {
            const bool automatic = *c.focus < 0.0;
            const bool switched = set(V4L2_CID_FOCUS_AUTO, automatic ? 1 : 0);
            need(automatic ? switched : set_at(V4L2_CID_FOCUS_ABSOLUTE, *c.focus), "focus");
        }
        if (c.white_balance) {
            const bool automatic = *c.white_balance <= 0.0;
            const bool switched = set(V4L2_CID_AUTO_WHITE_BALANCE, automatic ? 1 : 0);
            need(automatic ? switched : set(V4L2_CID_WHITE_BALANCE_TEMPERATURE, *c.white_balance), "white balance");
        }
        if (missing.empty()) return true;
        if (err) *err = "the camera would not take: " + missing;
        return false;
    }

private:
    struct Buffer {
        uint8_t* data = nullptr;
        size_t size = 0;
    };

    // ---- Settings ----

    bool query(uint32_t id, v4l2_queryctrl& q) const {
        q = {};
        q.id = id;
        return control(fd_.get(), VIDIOC_QUERYCTRL, &q) == 0 && !(q.flags & V4L2_CTRL_FLAG_DISABLED);
    }

    bool set(uint32_t id, double value) {
        v4l2_queryctrl q;
        if (!query(id, q)) return false;
        const double step = std::max(q.step, 1);
        const double v = std::clamp(value, double(q.minimum), double(q.maximum));
        v4l2_control c{id, int32_t(q.minimum + std::floor((v - q.minimum) / step + 0.5) * step)};
        if (c.value > q.maximum) c.value -= int32_t(step);
        return change(c);
    }

    // Every change goes through here, and the first of each is remembered.
    bool change(v4l2_control c) {
        v4l2_control was{c.id, 0};
        const bool known = control(fd_.get(), VIDIOC_G_CTRL, &was) == 0;
        if (control(fd_.get(), VIDIOC_S_CTRL, &c) < 0) return false;
        const auto same = [&](const v4l2_control& b) { return b.id == c.id; };
        if (known && std::none_of(before_.begin(), before_.end(), same)) before_.push_back(was);
        return true;
    }

    // A camera keeps its settings for the next program. It takes no value while
    // the setting is automatic: so all by hand, the values, then who had them.
    void put_back() {
        const auto automatic = [](uint32_t id) {
            return id == V4L2_CID_EXPOSURE_AUTO || id == V4L2_CID_AUTOGAIN || id == V4L2_CID_FOCUS_AUTO ||
                   id == V4L2_CID_AUTO_WHITE_BALANCE;
        };
        const std::vector<v4l2_control> before = before_;
        for (const v4l2_control& b : before) {
            if (b.id == V4L2_CID_EXPOSURE_AUTO) set_exposure_mode(V4L2_EXPOSURE_MANUAL, V4L2_EXPOSURE_SHUTTER_PRIORITY);
            else if (automatic(b.id)) set(b.id, 0);
        }
        for (const bool modes : {false, true})
            for (v4l2_control b : before)
                if (automatic(b.id) == modes) control(fd_.get(), VIDIOC_S_CTRL, &b);
    }

    bool set_at(uint32_t id, double t) {
        v4l2_queryctrl q;
        return query(id, q) && set(id, q.minimum + std::clamp(t, 0.0, 1.0) * (double(q.maximum) - q.minimum));
    }

    // The first of two modes that this camera's list has.
    bool set_exposure_mode(int32_t best, int32_t next) {
        for (const int32_t v : {best, next}) {
            v4l2_querymenu item{};
            item.id = V4L2_CID_EXPOSURE_AUTO;
            item.index = uint32_t(v);
            v4l2_control c{V4L2_CID_EXPOSURE_AUTO, v};
            if (control(fd_.get(), VIDIOC_QUERYMENU, &item) == 0 && change(c)) return true;
        }
        return false;
    }

    bool set_exposure(double s) {
        v4l2_queryctrl q;
        if (s <= 0.0) {
            // (Most have only the one that leaves an iris they lack alone.)
            if (query(V4L2_CID_EXPOSURE_AUTO_PRIORITY, q)) set(V4L2_CID_EXPOSURE_AUTO_PRIORITY, q.default_value);
            return set_exposure_mode(V4L2_EXPOSURE_AUTO, V4L2_EXPOSURE_APERTURE_PRIORITY);
        }
        set_exposure_mode(V4L2_EXPOSURE_MANUAL, V4L2_EXPOSURE_SHUTTER_PRIORITY);
        set(V4L2_CID_EXPOSURE_AUTO_PRIORITY, 0);  // or it may still send fewer pictures
        return set(V4L2_CID_EXPOSURE_ABSOLUTE, s * 1e4);
    }

    // ---- Opening ----

    bool set_mode(const Native& n, std::string* err) {
        v4l2_format f{};
        f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        f.fmt.pix.width = n.mode.width;
        f.fmt.pix.height = n.mode.height;
        f.fmt.pix.pixelformat = n.format;
        f.fmt.pix.field = V4L2_FIELD_NONE;
        if (control(fd_.get(), VIDIOC_S_FMT, &f) < 0) return fail(err, "setting the camera's mode", errno);
        pix_ = f.fmt.pix;
        if (pix_.pixelformat != n.format || !pix_.width || !pix_.height) {
            if (err) *err = "setting the camera's mode: it took another";
            return false;
        }
        mode_.width = pix_.width;
        mode_.height = pix_.height;
        const uint32_t row = pix_.width * (n.format == V4L2_PIX_FMT_NV12 ? 1 : 2);
        if (!is_jpeg(n.format)) pix_.bytesperline = std::max(pix_.bytesperline, row);

        v4l2_streamparm p{};
        p.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (n.interval.denominator && control(fd_.get(), VIDIOC_G_PARM, &p) == 0 &&
            (p.parm.capture.capability & V4L2_CAP_TIMEPERFRAME)) {
            p.parm.capture.timeperframe = n.interval;
            if (control(fd_.get(), VIDIOC_S_PARM, &p) < 0) return fail(err, "setting the camera's rate", errno);
            if (const double s = seconds(p.parm.capture.timeperframe); s > 0.0) mode_.fps = 1.0 / s;
        }

        const v4l2::Colour colour = v4l2::colour_of(pix_);
        format_.width = pix_.width;
        format_.height = pix_.height;
        format_.full_range = colour.full_range;
        format_.bt709 = colour.bt709;
        if (n.format != V4L2_PIX_FMT_NV12) planes_ = v4l2::Planes(pix_.width, pix_.height);
        return true;
    }

    bool map_buffers(std::string* err) {
        v4l2_requestbuffers r{};
        r.count = kBuffers;
        r.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        r.memory = V4L2_MEMORY_MMAP;
        if (control(fd_.get(), VIDIOC_REQBUFS, &r) < 0) return fail(err, "the camera's buffers", errno);
        for (uint32_t i = 0; i < r.count; ++i) {
            v4l2_buffer b = buffer(i);
            if (control(fd_.get(), VIDIOC_QUERYBUF, &b) < 0) return fail(err, "the camera's buffers", errno);
            void* p = ::mmap(nullptr, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd_.get(), off_t(b.m.offset));
            if (p == MAP_FAILED) return fail(err, "the camera's buffers", errno);
            buffers_.push_back({static_cast<uint8_t*>(p), b.length});
            if (!give_back(i)) return fail(err, "the camera's buffers", errno);
        }
        if (buffers_.size() >= 2) return true;
        if (err) *err = "the camera's buffers: too few";
        return false;
    }

    // ---- The camera's thread ----

    static v4l2_buffer buffer(uint32_t index) {
        v4l2_buffer b{};
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = index;
        return b;
    }

    bool give_back(uint32_t index) {
        v4l2_buffer b = buffer(index);
        if (control(fd_.get(), VIDIOC_QBUF, &b) < 0) return false;
        ++waiting_;
        return true;
    }

    void run() {
        pthread_setname_np(pthread_self(), "bro-camera");
        for (;;) {
            pollfd p[2] = {{fd_.get(), POLLIN, 0}, {stop_.get(), POLLIN, 0}};
            const int n = ::poll(p, 2, 2000);
            if (p[1].revents) return;
            if (n < 0 && errno != EINTR) return stopped(errno);
            if (n == 0) say("no pictures come from the camera");
            if (n <= 0) continue;
            if (const int code = take_newest(); code) return stopped(code);
        }
    }

    // 0, or why there are no more.
    int take_newest() {
        v4l2_buffer newest{};
        bool have = false;
        const uint32_t had = waiting_ - std::exchange(just_back_, 0);
        uint32_t filled = 0;
        for (;;) {
            v4l2_buffer b = buffer(0);
            if (control(fd_.get(), VIDIOC_DQBUF, &b) < 0) {
                if (errno == EAGAIN) break;
                return errno;
            }
            --waiting_;
            ++filled;
            const bool good = !(b.flags & V4L2_BUF_FLAG_ERROR);
            const bool older = !good || have;
            const uint32_t back = good ? newest.index : b.index;
            if (good) newest = b, have = true;
            if (older && !give_back(back)) return errno;
        }
        if (!have) {
            // Woken for nothing: an error it does not name, or a bad picture.
            pollfd p{fd_.get(), POLLIN, 0};
            return ::poll(&p, 1, 0) > 0 && !(p.revents & POLLIN) ? EIO : 0;
        }
        // Every buffer the camera had was full: it has had nowhere to put a picture
        // for who knows how long. The next is worth more than the last.
        if (had > 1 && filled >= had) return give_back(newest.index) ? 0 : errno;
        return deliver(newest);
    }

    int deliver(const v4l2_buffer& b) {
        const uint8_t* data = buffers_[b.index].data;
        const size_t size = std::min<size_t>(b.bytesused, buffers_[b.index].size), stride = pix_.bytesperline;
        const size_t height = pix_.height;
        CameraFrame f = format_;
        const bool as_is = pix_.pixelformat == V4L2_PIX_FMT_NV12;
        bool whole;
        if (as_is) {
            whole = size >= stride * (height + (height + 1) / 2);
            f.y = data;
            f.uv = data + stride * height;
            f.stride = uint32_t(stride);
        } else {
            if (is_jpeg(pix_.pixelformat)) {
                whole = jpeg_.unpack(data, size, planes_);
            } else {
                whole = size >= stride * height;
                if (whole) v4l2::packed_to_nv12(data, stride, pix_.pixelformat == V4L2_PIX_FMT_UYVY, planes_);
            }
            f.y = planes_.y();
            f.uv = planes_.uv();
            f.stride = planes_.stride;
            if (!give_back(b.index)) return errno;
        }
        if (whole) {  // (a camera starting up sends halves)
            f.arrived_ns = steady_ns();
            // The kernel's monotonic clock is the steady clock.
            const bool monotonic = (b.flags & V4L2_BUF_FLAG_TIMESTAMP_MASK) == V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC;
            f.taken_ns = monotonic ? int64_t(b.timestamp.tv_sec) * 1'000'000'000 + int64_t(b.timestamp.tv_usec) * 1000 : 0;
            const int64_t age = f.arrived_ns - f.taken_ns;
            if (age < 0 || age > 1'000'000'000) f.taken_ns = f.arrived_ns;
            count(f);
            fn_(f);
        }
        if (as_is) {
            if (!give_back(b.index)) return errno;
            just_back_ = 1;
        }
        return 0;
    }

    void count(CameraFrame& f) {
        std::lock_guard<std::mutex> lk(m_);
        trouble_.clear();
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

    void say(std::string what) {
        std::lock_guard<std::mutex> lk(m_);
        trouble_ = std::move(what);
    }

    void stopped(int code) {
        // An unplugged camera's buffers fail before the camera says it is gone.
        v4l2_capability cap{};
        if (code == EIO && control(fd_.get(), VIDIOC_QUERYCAP, &cap) < 0) code = errno;
        say(code == ENODEV || code == ENXIO ? "the camera is gone"
                                            : std::string("the camera stopped: ") + std::strerror(code));
    }

    const CameraFn fn_;
    CameraInfo info_;
    CameraMode mode_;
    Fd fd_, stop_;
    std::vector<v4l2_control> before_;  // what settings were before they were changed
    v4l2_pix_format pix_{};
    CameraFrame format_;  // what every picture shares
    std::vector<Buffer> buffers_;
    // The thread's own.
    uint32_t waiting_ = 0;  // buffers the camera has
    uint32_t just_back_ = 0;  // of them, those it did not have while the last call ran
    v4l2::Planes planes_;
    v4l2::JpegUnpacker jpeg_;
    int64_t last_ns_ = 0, since_ns_ = 0;
    uint64_t since_index_ = 0;
    mutable std::mutex m_;
    CameraStats stats_;
    std::string trouble_;
    std::thread thread_;
};

}  // namespace

std::vector<CameraInfo> cameras(std::string* err) {
    std::vector<CameraInfo> out;
    for (Found& f : find_cameras(err)) out.push_back(std::move(f.info));
    return out;
}

std::vector<CameraMode> camera_modes(const std::string& id, std::string* err) {
    Found found;
    if (!pick(id, found, err)) return {};
    return modes_of(native_modes(found.fd.get()));
}

std::unique_ptr<Camera> open_camera(const CameraConfig& config, CameraFn on_frame, std::string* err) {
    Found found;
    if (!pick(config.id, found, err)) return nullptr;
    auto camera = std::make_unique<V4l2Camera>(std::move(on_frame));
    if (!camera->open(std::move(found), config, err)) return nullptr;
    return camera;
}

}  // namespace brovideo
