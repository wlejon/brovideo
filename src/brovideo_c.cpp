#include "brovideo/brovideo_c.h"
#include "brovideo/brovideo.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace {

size_t copy_str(const std::string& src, char* dst, size_t cap) {
    if (dst && cap > 0) {
        size_t n = std::min(src.size(), cap - 1);
        if (n > 0) std::memcpy(dst, src.data(), n);
        dst[n] = '\0';
    }
    return src.size();
}

brovideo::Codec to_cpp_codec(brovideo_codec_t c) {
    return static_cast<brovideo::Codec>(c);
}

brovideo::Direction to_cpp_dir(brovideo_direction_t d) {
    return static_cast<brovideo::Direction>(d);
}

brovideo::PixelFormat to_cpp_pixel(brovideo_pixel_format_t p) {
    return static_cast<brovideo::PixelFormat>(p);
}

brovideo::PictureMemory to_cpp_mem(brovideo_picture_memory_t m) {
    return static_cast<brovideo::PictureMemory>(m);
}

brovideo::Hardware to_cpp_hw(brovideo_hardware_t h) {
    return static_cast<brovideo::Hardware>(h);
}

brovideo::EncoderConfig to_cpp_ecfg(const brovideo_encoder_config_t& c) {
    brovideo::EncoderConfig out;
    out.codec = to_cpp_codec(c.codec);
    out.width = c.width;
    out.height = c.height;
    out.fps = c.fps;
    out.bitrate_kbps = c.bitrate_kbps;
    out.allow_software = c.allow_software;
    return out;
}

} // namespace

struct brovideo_packet_t {
    brovideo::Packet packet;
};

struct brovideo_picture_t {
    brovideo::Picture picture;
};

struct brovideo_encoder_t {
    std::unique_ptr<brovideo::Encoder> encoder;
    std::string last_error;
    std::string cached_description;
};

struct brovideo_decoder_t {
    std::unique_ptr<brovideo::Decoder> decoder;
    std::string last_error;
    std::string cached_description;
};

extern "C" {

BROVIDEO_API const char* brovideo_version_string(void) {
    return "0.1.0";
}

BROVIDEO_API int brovideo_version_major(void) { return BROVIDEO_VERSION_MAJOR; }
BROVIDEO_API int brovideo_version_minor(void) { return BROVIDEO_VERSION_MINOR; }
BROVIDEO_API int brovideo_version_patch(void) { return BROVIDEO_VERSION_PATCH; }

BROVIDEO_API void brovideo_encoder_config_init(brovideo_encoder_config_t* cfg) {
    if (!cfg) return;
    cfg->codec = BROVIDEO_CODEC_H264;
    cfg->width = 0;
    cfg->height = 0;
    cfg->fps = 60;
    cfg->bitrate_kbps = 20000;
    cfg->allow_software = true;
}

BROVIDEO_API void brovideo_decoder_config_init(brovideo_decoder_config_t* cfg) {
    if (!cfg) return;
    cfg->codec = BROVIDEO_CODEC_H264;
    cfg->hardware = BROVIDEO_HW_PREFER;
    cfg->output = BROVIDEO_MEMORY_CPU;
}

BROVIDEO_API void brovideo_frame_init(brovideo_frame_t* frame) {
    if (!frame) return;
    std::memset(frame, 0, sizeof(*frame));
    for (int i = 0; i < 4; ++i) frame->planes[i].fd = -1;
    frame->acquire_fence_fd = -1;
    frame->cpu_format = BROVIDEO_PIXEL_RGBA8;
}

BROVIDEO_API const char* brovideo_codec_name(brovideo_codec_t codec) {
    return brovideo::codec_name(to_cpp_codec(codec));
}

BROVIDEO_API bool brovideo_parse_codec(const char* name, brovideo_codec_t* out) {
    if (!name || !out) return false;
    auto parsed = brovideo::parse_codec(std::string_view(name));
    if (!parsed) return false;
    *out = static_cast<brovideo_codec_t>(*parsed);
    return true;
}

BROVIDEO_API const char* brovideo_backend_name(brovideo_backend_t backend) {
    return brovideo::backend_name(static_cast<brovideo::Backend>(backend));
}

BROVIDEO_API bool brovideo_is_keyframe(brovideo_codec_t codec, const uint8_t* data, size_t size) {
    if (!data && size > 0) return false;
    return brovideo::is_keyframe(to_cpp_codec(codec),
                                 std::span<const uint8_t>(data, size));
}

BROVIDEO_API bool brovideo_supported(brovideo_codec_t codec, brovideo_direction_t direction) {
    try {
        return brovideo::supported(to_cpp_codec(codec), to_cpp_dir(direction));
    } catch (...) {
        return false;
    }
}

BROVIDEO_API size_t brovideo_capability_count(void) {
    try {
        return brovideo::capabilities().size();
    } catch (...) {
        return 0;
    }
}

BROVIDEO_API bool brovideo_capability_get(size_t index, brovideo_capability_t* out) {
    if (!out) return false;
    try {
        const auto& caps = brovideo::capabilities();
        if (index >= caps.size()) return false;
        const auto& c = caps[index];
        out->codec = static_cast<brovideo_codec_t>(c.codec);
        out->direction = static_cast<brovideo_direction_t>(c.direction);
        out->backend = static_cast<brovideo_backend_t>(c.backend);
        out->hardware = c.hardware;
        out->max_width = c.max_width;
        out->max_height = c.max_height;
        out->device = c.device.c_str();
        return true;
    } catch (...) {
        return false;
    }
}

BROVIDEO_API size_t brovideo_unavailable_reason(brovideo_codec_t codec,
                                               brovideo_direction_t direction,
                                               char* buf, size_t cap) {
    try {
        std::string why = brovideo::unavailable_reason(to_cpp_codec(codec), to_cpp_dir(direction));
        return copy_str(why, buf, cap);
    } catch (...) {
        if (buf && cap > 0) buf[0] = '\0';
        return 0;
    }
}

BROVIDEO_API brovideo_packet_t* brovideo_packet_create(void) {
    try {
        return new brovideo_packet_t();
    } catch (...) {
        return nullptr;
    }
}

BROVIDEO_API void brovideo_packet_destroy(brovideo_packet_t* pkt) {
    delete pkt;
}

BROVIDEO_API const uint8_t* brovideo_packet_data(const brovideo_packet_t* pkt) {
    if (!pkt || pkt->packet.data.empty()) return nullptr;
    return pkt->packet.data.data();
}

BROVIDEO_API size_t brovideo_packet_size(const brovideo_packet_t* pkt) {
    return pkt ? pkt->packet.data.size() : 0;
}

BROVIDEO_API bool brovideo_packet_is_keyframe(const brovideo_packet_t* pkt) {
    return pkt ? pkt->packet.keyframe : false;
}

BROVIDEO_API int64_t brovideo_packet_pts_ns(const brovideo_packet_t* pkt) {
    return pkt ? pkt->packet.pts_ns : 0;
}

BROVIDEO_API brovideo_picture_t* brovideo_picture_create(void) {
    try {
        return new brovideo_picture_t();
    } catch (...) {
        return nullptr;
    }
}

BROVIDEO_API void brovideo_picture_destroy(brovideo_picture_t* pic) {
    delete pic;
}

BROVIDEO_API bool brovideo_picture_ready(const brovideo_picture_t* pic) {
    return pic ? pic->picture.ready : false;
}

BROVIDEO_API uint32_t brovideo_picture_width(const brovideo_picture_t* pic) {
    return pic ? pic->picture.width : 0;
}

BROVIDEO_API uint32_t brovideo_picture_height(const brovideo_picture_t* pic) {
    return pic ? pic->picture.height : 0;
}

BROVIDEO_API brovideo_pixel_format_t brovideo_picture_format(const brovideo_picture_t* pic) {
    return pic ? static_cast<brovideo_pixel_format_t>(pic->picture.format) : BROVIDEO_PIXEL_RGBA8;
}

BROVIDEO_API brovideo_picture_memory_t brovideo_picture_memory(const brovideo_picture_t* pic) {
    return pic ? static_cast<brovideo_picture_memory_t>(pic->picture.memory) : BROVIDEO_MEMORY_CPU;
}

BROVIDEO_API uint32_t brovideo_picture_stride(const brovideo_picture_t* pic) {
    return pic ? pic->picture.stride : 0;
}

BROVIDEO_API uint32_t brovideo_picture_uv_offset(const brovideo_picture_t* pic) {
    return pic ? pic->picture.uv_offset : 0;
}

BROVIDEO_API const uint8_t* brovideo_picture_data(const brovideo_picture_t* pic) {
    if (!pic || pic->picture.data.empty()) return nullptr;
    return pic->picture.data.data();
}

BROVIDEO_API size_t brovideo_picture_data_size(const brovideo_picture_t* pic) {
    return pic ? pic->picture.data.size() : 0;
}

BROVIDEO_API int64_t brovideo_picture_pts_ns(const brovideo_picture_t* pic) {
    return pic ? pic->picture.pts_ns : 0;
}

BROVIDEO_API void* brovideo_picture_d3d11_device(const brovideo_picture_t* pic) {
    return pic ? pic->picture.gpu.device : nullptr;
}

BROVIDEO_API void* brovideo_picture_d3d11_texture(const brovideo_picture_t* pic) {
    return pic ? pic->picture.gpu.texture : nullptr;
}

BROVIDEO_API uint32_t brovideo_picture_d3d11_subresource(const brovideo_picture_t* pic) {
    return pic ? pic->picture.gpu.subresource : 0;
}

BROVIDEO_API uint32_t brovideo_picture_dmabuf_plane_count(const brovideo_picture_t* pic) {
    return pic ? pic->picture.gpu.plane_count : 0;
}

BROVIDEO_API bool brovideo_picture_dmabuf_plane(const brovideo_picture_t* pic,
                                                uint32_t index,
                                                brovideo_dmabuf_plane_t* out) {
    if (!pic || !out || index >= pic->picture.gpu.plane_count || index >= 4) return false;
    out->fd = pic->picture.gpu.planes[index].fd;
    out->offset = pic->picture.gpu.planes[index].offset;
    out->pitch = pic->picture.gpu.planes[index].pitch;
    return true;
}

BROVIDEO_API uint32_t brovideo_picture_dmabuf_drm_format(const brovideo_picture_t* pic) {
    return pic ? pic->picture.gpu.drm_format : 0;
}

BROVIDEO_API uint64_t brovideo_picture_dmabuf_modifier(const brovideo_picture_t* pic) {
    return pic ? pic->picture.gpu.modifier : 0;
}

BROVIDEO_API brovideo_encoder_t* brovideo_encoder_create(const brovideo_encoder_config_t* cfg,
                                                         char* err_buf, size_t err_cap) {
    if (!cfg) {
        copy_str("null encoder config", err_buf, err_cap);
        return nullptr;
    }
    try {
        std::string err;
        auto enc = brovideo::create_encoder(to_cpp_ecfg(*cfg), &err);
        if (!enc) {
            copy_str(err, err_buf, err_cap);
            return nullptr;
        }
        auto handle = std::make_unique<brovideo_encoder_t>();
        handle->encoder = std::move(enc);
        copy_str(std::string{}, err_buf, err_cap);
        return handle.release();
    } catch (const std::exception& e) {
        copy_str(e.what(), err_buf, err_cap);
        return nullptr;
    } catch (...) {
        copy_str("unknown exception creating encoder", err_buf, err_cap);
        return nullptr;
    }
}

BROVIDEO_API void brovideo_encoder_destroy(brovideo_encoder_t* enc) {
    delete enc;
}

BROVIDEO_API const char* brovideo_encoder_last_error(const brovideo_encoder_t* enc) {
    return enc ? enc->last_error.c_str() : "";
}

BROVIDEO_API bool brovideo_encoder_encode(brovideo_encoder_t* enc,
                                          const brovideo_frame_t* frame,
                                          bool force_keyframe,
                                          brovideo_release_fn release_cb,
                                          void* release_userdata,
                                          brovideo_packet_t* out_pkt) {
    bool released = false;
    auto release_once = [&]() noexcept {
        if (!released) {
            released = true;
            if (release_cb) release_cb(release_userdata);
        }
    };
    if (!enc || !enc->encoder || !frame || !out_pkt) {
        release_once();
        if (enc) enc->last_error = "invalid argument";
        return false;
    }
    try {
        brovideo::Frame f;
        f.width = frame->width;
        f.height = frame->height;
        f.drm_format = frame->drm_format;
        f.modifier = frame->modifier;
        f.plane_count = std::min<uint32_t>(frame->plane_count, 4u);
        for (uint32_t i = 0; i < f.plane_count; ++i) {
            f.planes[i].fd = frame->planes[i].fd;
            f.planes[i].offset = frame->planes[i].offset;
            f.planes[i].pitch = frame->planes[i].pitch;
        }
        f.acquire_fence_fd = frame->acquire_fence_fd;
        f.cpu = frame->cpu;
        f.cpu_stride = frame->cpu_stride;
        f.cpu_format = to_cpp_pixel(frame->cpu_format);
        f.d3d11 = frame->d3d11;
        f.pts_ns = frame->pts_ns;
        f.damage_known = frame->damage_known;
        if (frame->damage && frame->damage_count > 0) {
            f.damage.reserve(frame->damage_count);
            for (size_t i = 0; i < frame->damage_count; ++i) {
                f.damage.push_back({frame->damage[i].x, frame->damage[i].y,
                                    frame->damage[i].width, frame->damage[i].height});
            }
        }
        enc->last_error.clear();
        std::function<void()> rel;
        if (release_cb) {
            rel = [&] { release_once(); };
        }
        return enc->encoder->encode(f, force_keyframe, rel, out_pkt->packet, &enc->last_error);
    } catch (const std::exception& e) {
        release_once();
        enc->last_error = e.what();
        return false;
    } catch (...) {
        release_once();
        enc->last_error = "unknown exception encoding frame";
        return false;
    }
}

BROVIDEO_API bool brovideo_encoder_encode_repeat(brovideo_encoder_t* enc,
                                                 bool force_keyframe,
                                                 brovideo_packet_t* out_pkt) {
    if (!enc || !enc->encoder || !out_pkt) {
        if (enc) enc->last_error = "invalid argument";
        return false;
    }
    try {
        enc->last_error.clear();
        return enc->encoder->encode_repeat(force_keyframe, out_pkt->packet, &enc->last_error);
    } catch (const std::exception& e) {
        enc->last_error = e.what();
        return false;
    } catch (...) {
        enc->last_error = "unknown exception encoding repeat";
        return false;
    }
}

BROVIDEO_API bool brovideo_encoder_can_repeat(const brovideo_encoder_t* enc) {
    return (enc && enc->encoder) ? enc->encoder->can_repeat() : false;
}

BROVIDEO_API void brovideo_encoder_request_keyframe(brovideo_encoder_t* enc) {
    if (enc && enc->encoder) enc->encoder->request_keyframe();
}

BROVIDEO_API bool brovideo_encoder_reconfigure(brovideo_encoder_t* enc,
                                               const brovideo_encoder_config_t* cfg) {
    if (!enc || !enc->encoder || !cfg) {
        if (enc) enc->last_error = "invalid argument";
        return false;
    }
    try {
        enc->last_error.clear();
        return enc->encoder->reconfigure(to_cpp_ecfg(*cfg), &enc->last_error);
    } catch (const std::exception& e) {
        enc->last_error = e.what();
        return false;
    } catch (...) {
        enc->last_error = "unknown exception reconfiguring encoder";
        return false;
    }
}

BROVIDEO_API bool brovideo_encoder_info(brovideo_encoder_t* enc, brovideo_encoder_info_t* out) {
    if (!enc || !enc->encoder || !out) return false;
    try {
        auto info = enc->encoder->info();
        enc->cached_description = std::move(info.description);
        out->backend = static_cast<brovideo_backend_t>(info.backend);
        out->hardware = info.hardware;
        out->description = enc->cached_description.c_str();
        return true;
    } catch (...) {
        return false;
    }
}

BROVIDEO_API brovideo_decoder_t* brovideo_decoder_create(const brovideo_decoder_config_t* cfg,
                                                         char* err_buf, size_t err_cap) {
    if (!cfg) {
        copy_str("null decoder config", err_buf, err_cap);
        return nullptr;
    }
    try {
        brovideo::DecoderConfig dcfg;
        dcfg.codec = to_cpp_codec(cfg->codec);
        dcfg.hardware = to_cpp_hw(cfg->hardware);
        dcfg.output = to_cpp_mem(cfg->output);
        std::string err;
        auto dec = brovideo::create_decoder(dcfg, &err);
        if (!dec) {
            copy_str(err, err_buf, err_cap);
            return nullptr;
        }
        auto handle = std::make_unique<brovideo_decoder_t>();
        handle->decoder = std::move(dec);
        copy_str(std::string{}, err_buf, err_cap);
        return handle.release();
    } catch (const std::exception& e) {
        copy_str(e.what(), err_buf, err_cap);
        return nullptr;
    } catch (...) {
        copy_str("unknown exception creating decoder", err_buf, err_cap);
        return nullptr;
    }
}

BROVIDEO_API void brovideo_decoder_destroy(brovideo_decoder_t* dec) {
    delete dec;
}

BROVIDEO_API const char* brovideo_decoder_last_error(const brovideo_decoder_t* dec) {
    return dec ? dec->last_error.c_str() : "";
}

BROVIDEO_API bool brovideo_decoder_decode(brovideo_decoder_t* dec,
                                          const uint8_t* data, size_t size,
                                          int64_t pts_ns,
                                          brovideo_picture_t* out_pic) {
    if (!dec || !dec->decoder || !out_pic || (!data && size > 0)) {
        if (dec) dec->last_error = "invalid argument";
        return false;
    }
    try {
        dec->last_error.clear();
        return dec->decoder->decode(std::span<const uint8_t>(data, size), pts_ns,
                                    out_pic->picture, &dec->last_error);
    } catch (const std::exception& e) {
        dec->last_error = e.what();
        return false;
    } catch (...) {
        dec->last_error = "unknown exception decoding packet";
        return false;
    }
}

BROVIDEO_API const char* brovideo_decoder_describe(brovideo_decoder_t* dec) {
    if (!dec || !dec->decoder) return "";
    try {
        dec->cached_description = dec->decoder->describe();
        return dec->cached_description.c_str();
    } catch (...) {
        return "";
    }
}

BROVIDEO_API bool brovideo_decoder_is_hardware(const brovideo_decoder_t* dec) {
    if (!dec || !dec->decoder) return false;
    return dec->decoder->hardware();
}

BROVIDEO_API brovideo_codec_t brovideo_decoder_codec(const brovideo_decoder_t* dec) {
    if (!dec || !dec->decoder) return BROVIDEO_CODEC_RAW;
    return static_cast<brovideo_codec_t>(dec->decoder->codec());
}

} // extern "C"
