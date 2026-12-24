#include "v4l2_unpack.h"

#include <algorithm>
#include <cstring>

#if defined(BROVIDEO_HAVE_JPEG)
#include <csetjmp>
#include <cstdio>

#include <jpeglib.h>
#include <jerror.h>
#endif

namespace brovideo::v4l2 {

Colour colour_of(const v4l2_pix_format& f) {
    const bool jpeg = f.pixelformat == V4L2_PIX_FMT_MJPEG || f.pixelformat == V4L2_PIX_FMT_JPEG;
    uint32_t matrix = f.ycbcr_enc, range = f.quantization;
    if (matrix == V4L2_YCBCR_ENC_DEFAULT) matrix = jpeg ? V4L2_YCBCR_ENC_601 : V4L2_MAP_YCBCR_ENC_DEFAULT(f.colorspace);
    if (range == V4L2_QUANTIZATION_DEFAULT)
        range = jpeg ? V4L2_QUANTIZATION_FULL_RANGE : V4L2_MAP_QUANTIZATION_DEFAULT(false, f.colorspace, matrix);
    return {range == V4L2_QUANTIZATION_FULL_RANGE, matrix == V4L2_YCBCR_ENC_709 || matrix == V4L2_YCBCR_ENC_XV709};
}

Planes::Planes(uint32_t w, uint32_t h)
    : width(w), height(h), stride((w + 63) & ~63u), rows((h + 63) & ~63u), bytes_(size_t(stride) * rows * 3 / 2) {}

void packed_to_nv12(const uint8_t* in, size_t in_stride, bool luma_second, Planes& out) {
    const uint32_t pairs = (out.width + 1) / 2;
    const uint32_t l = luma_second ? 1 : 0, c = luma_second ? 0 : 1;
    for (uint32_t row = 0; row < out.height; ++row) {
        const uint8_t* s = in + size_t(row) * in_stride;
        uint8_t* __restrict y = out.y() + size_t(row) * out.stride;
        for (uint32_t i = 0; i < pairs * 2; ++i) y[i] = s[2 * i + l];
        if (row & 1) continue;
        const uint8_t* below = row + 1 < out.height ? s + in_stride : s;
        uint8_t* __restrict uv = out.uv() + size_t(row / 2) * out.stride;
        for (uint32_t i = 0; i < pairs * 2; ++i) uv[i] = uint8_t((s[2 * i + c] + below[2 * i + c] + 1) >> 1);
    }
}

#if defined(BROVIDEO_HAVE_JPEG)

struct JpegUnpacker::State {
    jpeg_decompress_struct jpeg{};
    jpeg_error_mgr errors{};
    std::jmp_buf out{};
    bool half = false;
    std::vector<uint8_t> chroma;  // one row of blocks of Cb, then of Cr

    static State& of(j_common_ptr c) { return *static_cast<State*>(c->client_data); }

    // libjpeg leaves by longjmp: nothing with a destructor may live in here.
    bool decode(const uint8_t* data, size_t size, Planes& planes);
};

JpegUnpacker::JpegUnpacker() : s_(std::make_unique<State>()) {
    s_->jpeg.err = jpeg_std_error(&s_->errors);
    s_->jpeg.client_data = s_.get();
    s_->errors.error_exit = [](j_common_ptr c) { std::longjmp(State::of(c).out, 1); };
    s_->errors.output_message = [](j_common_ptr) {};
    // Cameras pad between markers, which is only a warning; an early end is
    // half a picture, the rest of it grey.
    s_->errors.emit_message = [](j_common_ptr c, int level) {
        if (level < 0 && (c->err->msg_code == JWRN_HIT_MARKER || c->err->msg_code == JWRN_JPEG_EOF))
            State::of(c).half = true;
    };
    if (setjmp(s_->out) == 0) jpeg_create_decompress(&s_->jpeg);
}

JpegUnpacker::~JpegUnpacker() { jpeg_destroy_decompress(&s_->jpeg); }

bool JpegUnpacker::available() noexcept { return true; }

bool JpegUnpacker::State::decode(const uint8_t* data, size_t size, Planes& p) {
    if (setjmp(out) != 0) {
        jpeg_abort_decompress(&jpeg);
        return false;
    }
    half = false;
    errors.msg_code = 0;
    jpeg_mem_src(&jpeg, data, static_cast<unsigned long>(size));
    jpeg_read_header(&jpeg, TRUE);
    const jpeg_component_info* c = jpeg.comp_info;
    const bool grey = jpeg.num_components == 1;
    bool fits = jpeg.image_width >= p.width && jpeg.image_height >= p.height && jpeg.image_width <= p.stride &&
                jpeg.image_height <= p.rows && jpeg.data_precision == 8 && c[0].v_samp_factor <= 2;
    // Luma at full size, and each colour once for one or two pixels each way.
    int across = 1, down = 1;
    if (!grey) {
        fits = fits && jpeg.num_components == 3 && jpeg.jpeg_color_space == JCS_YCbCr && c[1].h_samp_factor == 1 &&
               c[1].v_samp_factor == 1 && c[2].h_samp_factor == 1 && c[2].v_samp_factor == 1;
        across = c[0].h_samp_factor;
        down = c[0].v_samp_factor;
        fits = fits && across <= 2 && down <= 2;
    }
    if (!fits) {
        jpeg_abort_decompress(&jpeg);
        return false;
    }
    jpeg.raw_data_out = TRUE;
    jpeg.out_color_space = jpeg.jpeg_color_space;
    jpeg_start_decompress(&jpeg);

    JSAMPROW y[16], cb[8], cr[8];
    JSAMPARRAY rows[3] = {y, cb, cr};
    for (int i = 0; i < 8; ++i) {
        cb[i] = chroma.data() + size_t(i) * p.stride;
        cr[i] = cb[i] + size_t(8) * p.stride;
    }
    const JDIMENSION step = JDIMENSION((grey ? c[0].v_samp_factor : down) * 8);
    const uint32_t pairs = (p.width + 1) / 2;
    while (jpeg.output_scanline < jpeg.output_height) {
        const uint32_t top = jpeg.output_scanline;
        for (JDIMENSION i = 0; i < step; ++i) y[i] = p.y() + size_t(top + i) * p.stride;
        if (jpeg_read_raw_data(&jpeg, rows, step) == 0) break;
        if (grey) continue;
        for (uint32_t i = 0; i < step / 2; ++i) {
            const uint8_t* __restrict u0 = cb[down == 2 ? i : 2 * i];
            const uint8_t* __restrict v0 = cr[down == 2 ? i : 2 * i];
            const uint8_t* __restrict u1 = cb[down == 2 ? i : 2 * i + 1];
            const uint8_t* __restrict v1 = cr[down == 2 ? i : 2 * i + 1];
            uint8_t* __restrict uv = p.uv() + size_t(top / 2 + i) * p.stride;
            if (across == 2 && down == 2) {
                for (uint32_t x = 0; x < pairs; ++x) uv[2 * x] = u0[x], uv[2 * x + 1] = v0[x];
            } else if (across == 2) {
                for (uint32_t x = 0; x < pairs; ++x) {
                    uv[2 * x] = uint8_t((u0[x] + u1[x] + 1) >> 1);
                    uv[2 * x + 1] = uint8_t((v0[x] + v1[x] + 1) >> 1);
                }
            } else {
                for (uint32_t x = 0; x < pairs; ++x) {
                    uv[2 * x] = uint8_t((u0[2 * x] + u0[2 * x + 1] + u1[2 * x] + u1[2 * x + 1] + 2) >> 2);
                    uv[2 * x + 1] = uint8_t((v0[2 * x] + v0[2 * x + 1] + v1[2 * x] + v1[2 * x + 1] + 2) >> 2);
                }
            }
        }
    }
    if (grey) std::memset(p.uv(), 128, size_t(p.stride) * (p.rows / 2));
    jpeg_finish_decompress(&jpeg);
    return !half;
}

bool JpegUnpacker::unpack(const uint8_t* data, size_t size, Planes& out, std::string* err) {
    s_->chroma.resize(size_t(out.stride) * 16);
    if (s_->decode(data, size, out)) return true;
    if (err) {
        char text[JMSG_LENGTH_MAX] = "a JPEG of a kind not read here";
        if (s_->errors.msg_code) s_->errors.format_message(reinterpret_cast<j_common_ptr>(&s_->jpeg), text);
        *err = text;
    }
    return false;
}

#else

struct JpegUnpacker::State {};
JpegUnpacker::JpegUnpacker() = default;
JpegUnpacker::~JpegUnpacker() = default;
bool JpegUnpacker::available() noexcept { return false; }
bool JpegUnpacker::unpack(const uint8_t*, size_t, Planes&, std::string* err) {
    if (err) *err = "this build reads no JPEG";
    return false;
}

#endif

}  // namespace brovideo::v4l2
