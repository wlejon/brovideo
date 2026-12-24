#pragma once
// What a V4L2 camera sends, made NV12: packed 4:2:2 and MJPEG, and what the
// format's fields say of its colours. None of it needs a camera.

#include <linux/videodev2.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace brovideo::v4l2 {

struct Colour {
    bool full_range = false;
    bool bt709 = false;
};

// Uncompressed: the fields, or V4L2's defaults for its colour space. A JPEG is
// full-range BT.601 whatever the colour space, unless a field itself says not.
[[nodiscard]] Colour colour_of(const v4l2_pix_format& format);

// NV12 planes to unpack into, with room to spare for a decoder's whole blocks.
class Planes {
public:
    Planes() = default;
    Planes(uint32_t width, uint32_t height);
    uint32_t width = 0, height = 0;    // the picture
    uint32_t stride = 0, rows = 0;     // the room there is, multiples of 64
    [[nodiscard]] uint8_t* y() { return bytes_.data(); }
    [[nodiscard]] uint8_t* uv() { return bytes_.data() + size_t(stride) * rows; }

private:
    std::vector<uint8_t> bytes_;
};

// YUYV, or UYVY with `luma_second`. NV12 has a colour for every second row:
// each is the mean of the two it stands for.
void packed_to_nv12(const uint8_t* in, size_t in_stride, bool luma_second, Planes& out);

// JPEGs to NV12 without a detour through RGB. Takes the ones USB cameras send,
// which leave out the Huffman tables when those are the standard's own.
class JpegUnpacker {
public:
    JpegUnpacker();
    ~JpegUnpacker();
    JpegUnpacker(const JpegUnpacker&) = delete;
    JpegUnpacker& operator=(const JpegUnpacker&) = delete;
    [[nodiscard]] static bool available() noexcept;  // built with a JPEG decoder
    // False for half a picture, a broken one, or one that does not fit `out`.
    bool unpack(const uint8_t* data, size_t size, Planes& out, std::string* err = nullptr);

private:
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace brovideo::v4l2
