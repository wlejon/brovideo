// What a V4L2 camera sends, made NV12: packed 4:2:2, JPEGs of every sampling
// cameras use (with and without their Huffman tables), and the colours the
// format's fields mean. Opens no camera.
//
//   test_v4l2_unpack --time    also how long a 1080p picture takes

#include "check.h"
#include "v4l2/v4l2_unpack.h"

#include <cstdio>

#include <jpeglib.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace brovideo::v4l2;

namespace {

// A smooth picture: what chroma halving may do to it is within a step or two.
int luma(uint32_t x, uint32_t y) { return 40 + int((x * 3 + y * 2) % 160); }
int cb(uint32_t x, uint32_t) { return 60 + int(x / 4 % 120); }
int cr(uint32_t, uint32_t y) { return 70 + int(y / 4 % 110); }

struct Off {
    int luma = 0, chroma = 0;  // the furthest any is from what it should be
};

Off off(Planes& p, bool grey = false) {
    Off o;
    for (uint32_t y = 0; y < p.height; ++y)
        for (uint32_t x = 0; x < p.width; ++x)
            o.luma = std::max(o.luma, std::abs(p.y()[size_t(y) * p.stride + x] - luma(x, y)));
    for (uint32_t y = 0; y < p.height; y += 2)
        for (uint32_t x = 0; x < p.width; x += 2) {
            const uint8_t* uv = p.uv() + size_t(y / 2) * p.stride + x;
            o.chroma = std::max(o.chroma, std::abs(uv[0] - (grey ? 128 : cb(x, y))));
            o.chroma = std::max(o.chroma, std::abs(uv[1] - (grey ? 128 : cr(x, y))));
        }
    return o;
}

std::vector<uint8_t> jpeg_of(uint32_t w, uint32_t h, int across, int down, bool grey, int quality) {
    jpeg_compress_struct c{};
    jpeg_error_mgr e{};
    c.err = jpeg_std_error(&e);
    jpeg_create_compress(&c);
    unsigned char* out = nullptr;
    unsigned long size = 0;
    jpeg_mem_dest(&c, &out, &size);
    c.image_width = w;
    c.image_height = h;
    c.input_components = grey ? 1 : 3;
    c.in_color_space = grey ? JCS_GRAYSCALE : JCS_YCbCr;
    jpeg_set_defaults(&c);
    jpeg_set_quality(&c, quality, TRUE);
    if (!grey) c.comp_info[0].h_samp_factor = across, c.comp_info[0].v_samp_factor = down;
    jpeg_start_compress(&c, TRUE);
    std::vector<uint8_t> row(size_t(w) * 3);
    while (c.next_scanline < h) {
        for (uint32_t x = 0; x < w; ++x) {
            if (grey) {
                row[x] = uint8_t(luma(x, c.next_scanline));
                continue;
            }
            row[3 * x] = uint8_t(luma(x, c.next_scanline));
            row[3 * x + 1] = uint8_t(cb(x, c.next_scanline));
            row[3 * x + 2] = uint8_t(cr(x, c.next_scanline));
        }
        JSAMPROW r = row.data();
        jpeg_write_scanlines(&c, &r, 1);
    }
    jpeg_finish_compress(&c);
    std::vector<uint8_t> bytes(out, out + size);
    jpeg_destroy_compress(&c);
    std::free(out);
    return bytes;
}

// As UVC cameras send them: no DHT segment, the standard's tables being meant.
std::vector<uint8_t> without_tables(const std::vector<uint8_t>& in) {
    std::vector<uint8_t> out(in.begin(), in.begin() + 2);
    size_t at = 2;
    while (at + 4 <= in.size() && in[at] == 0xFF && in[at + 1] != 0xDA) {
        const size_t n = 2 + (size_t(in[at + 2]) << 8 | in[at + 3]);
        if (in[at + 1] != 0xC4) out.insert(out.end(), in.begin() + long(at), in.begin() + long(at + n));
        at += n;
    }
    out.insert(out.end(), in.begin() + long(at), in.end());
    return out;
}

void test_jpeg() {
    check::phase("jpeg");
    JpegUnpacker u;
    std::string err;
    const struct {
        int across, down;
        bool grey;
    } kinds[] = {{2, 1, false}, {2, 2, false}, {1, 1, false}, {1, 2, false}, {1, 1, true}};
    for (const auto& k : kinds)
        for (const auto& [w, h] : {std::pair{640u, 480u}, std::pair{1920u, 1080u}, std::pair{322u, 242u}}) {
            const auto whole = jpeg_of(w, h, k.across, k.down, k.grey, 97);
            for (const auto& bytes : {whole, without_tables(whole)}) {
                Planes p(w, h);
                CHECK_EQ(u.unpack(bytes.data(), bytes.size(), p, &err), true);
                const Off o = off(p, k.grey);
                CHECK_EQ(o.luma <= 12, true);
                CHECK_EQ(o.chroma <= 8, true);
            }
            CHECK_EQ(without_tables(whole).size() < whole.size(), true);
        }

    // Half a picture, none, another size, rubbish: each refused, and the next
    // good one read all the same.
    const auto good = jpeg_of(640, 480, 2, 1, false, 90);
    Planes p(640, 480), other(1280, 720);
    CHECK_EQ(u.unpack(good.data(), good.size() / 2, p, &err), false);
    CHECK_EQ(u.unpack(good.data(), 0, p, &err), false);
    CHECK_EQ(u.unpack(good.data(), good.size(), other, &err), false);
    std::vector<uint8_t> noise(5000);
    for (size_t i = 0; i < noise.size(); ++i) noise[i] = uint8_t(i * 197 >> 3);
    CHECK_EQ(u.unpack(noise.data(), noise.size(), p, &err), false);
    CHECK_EQ(err.empty(), false);
    auto padded = good;
    padded.resize(good.size() + 4096);  // a camera's buffer runs on past the end
    CHECK_EQ(u.unpack(padded.data(), padded.size(), p, &err), true);
    CHECK_EQ(off(p).luma <= 20, true);
    // Broken bytes anywhere may give a wrong picture, never a wrong write.
    for (size_t i = 0; i < 400; ++i) {
        auto bad = good;
        for (size_t j = 0; j < 4; ++j) bad[(i * 7919 + j * 104729) % bad.size()] = uint8_t(i * 31 + j * 77);
        (void)u.unpack(bad.data(), bad.size(), p);
    }
    CHECK_EQ(u.unpack(good.data(), good.size(), p, &err), true);
}

void test_packed() {
    check::phase("packed");
    for (const bool luma_second : {false, true})
        for (const auto& [w, h] : {std::pair{640u, 480u}, std::pair{6u, 3u}}) {
            const size_t stride = w * 2 + 32;
            std::vector<uint8_t> in(stride * h, 0xEE);
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) {
                    uint8_t* s = in.data() + y * stride + 2 * x;
                    s[luma_second] = uint8_t(luma(x, y));
                    s[!luma_second] = uint8_t(x & 1 ? cr(x, y) : cb(x, y));
                }
            Planes p(w, h);
            packed_to_nv12(in.data(), stride, luma_second, p);
            const Off o = off(p);
            CHECK_EQ(o.luma, 0);
            CHECK_EQ(o.chroma <= 1, true);
        }
}

void test_colour() {
    check::phase("colour");
    const auto of = [](uint32_t format, uint32_t space, uint32_t matrix, uint32_t range) {
        v4l2_pix_format f{};
        f.pixelformat = format;
        f.colorspace = space;
        f.ycbcr_enc = matrix;
        f.quantization = range;
        const Colour c = colour_of(f);
        return std::string(c.full_range ? "full " : "limited ") + (c.bt709 ? "709" : "601");
    };
    const uint32_t yuyv = V4L2_PIX_FMT_YUYV, mjpeg = V4L2_PIX_FMT_MJPEG;
    CHECK_EQ(of(yuyv, V4L2_COLORSPACE_SRGB, 0, 0), std::string("limited 601"));  // what most webcams say
    CHECK_EQ(of(yuyv, V4L2_COLORSPACE_REC709, 0, 0), std::string("limited 709"));
    CHECK_EQ(of(yuyv, V4L2_COLORSPACE_JPEG, 0, 0), std::string("full 601"));
    CHECK_EQ(of(yuyv, V4L2_COLORSPACE_SRGB, V4L2_YCBCR_ENC_709, V4L2_QUANTIZATION_FULL_RANGE), std::string("full 709"));
    CHECK_EQ(of(mjpeg, V4L2_COLORSPACE_SRGB, 0, 0), std::string("full 601"));
    CHECK_EQ(of(mjpeg, V4L2_COLORSPACE_REC709, 0, 0), std::string("full 601"));
    CHECK_EQ(of(mjpeg, V4L2_COLORSPACE_SRGB, V4L2_YCBCR_ENC_709, V4L2_QUANTIZATION_LIM_RANGE), std::string("limited 709"));
}

void time_them() {
    const auto ms = [](auto&& f) {
        const auto t = std::chrono::steady_clock::now();
        for (int i = 0; i < 200; ++i) f();
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count() / 200;
    };
    Planes p(1920, 1080);
    JpegUnpacker u;
    for (const int down : {1, 2}) {
        const auto j = jpeg_of(1920, 1080, 2, down, false, 90);
        std::printf("1080p JPEG 4:2:%d, %zu kB: %.2f ms\n", down == 1 ? 2 : 0, j.size() / 1000,
                    ms([&] { (void)u.unpack(j.data(), j.size(), p); }));
    }
    const std::vector<uint8_t> packed(size_t(1920) * 1080 * 2, 99);
    std::printf("1080p YUYV: %.2f ms\n", ms([&] { packed_to_nv12(packed.data(), 3840, false, p); }));
}

}  // namespace

int main(int argc, char** argv) {
    test_packed();
    test_colour();
    if (JpegUnpacker::available()) test_jpeg();
    if (argc > 1 && !std::strcmp(argv[1], "--time")) time_them();
    return check::finish();
}
