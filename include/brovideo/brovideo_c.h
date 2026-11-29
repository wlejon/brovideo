#ifndef BROVIDEO_BROVIDEO_C_H
#define BROVIDEO_BROVIDEO_C_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#  if defined(BROVIDEO_BUILDING_SHARED)
#    define BROVIDEO_API __declspec(dllexport)
#  elif defined(BROVIDEO_SHARED)
#    define BROVIDEO_API __declspec(dllimport)
#  else
#    define BROVIDEO_API
#  endif
#elif defined(BROVIDEO_BUILDING_SHARED) || defined(BROVIDEO_SHARED)
#  define BROVIDEO_API __attribute__((visibility("default")))
#else
#  define BROVIDEO_API
#endif

#define BROVIDEO_VERSION_MAJOR 0
#define BROVIDEO_VERSION_MINOR 1
#define BROVIDEO_VERSION_PATCH 0

#ifdef __cplusplus
extern "C" {
#endif

BROVIDEO_API const char* brovideo_version_string(void);
BROVIDEO_API int brovideo_version_major(void);
BROVIDEO_API int brovideo_version_minor(void);
BROVIDEO_API int brovideo_version_patch(void);

typedef enum brovideo_codec_t {
    BROVIDEO_CODEC_RAW  = 0,
    BROVIDEO_CODEC_H264 = 1,
    BROVIDEO_CODEC_HEVC = 2,
    BROVIDEO_CODEC_AV1  = 3
} brovideo_codec_t;

typedef enum brovideo_direction_t {
    BROVIDEO_DIR_ENCODE = 0,
    BROVIDEO_DIR_DECODE = 1
} brovideo_direction_t;

typedef enum brovideo_backend_t {
    BROVIDEO_BACKEND_RAW              = 0,
    BROVIDEO_BACKEND_VAAPI            = 1,
    BROVIDEO_BACKEND_MEDIA_FOUNDATION = 2,
    BROVIDEO_BACKEND_VULKAN_VIDEO     = 3,
    BROVIDEO_BACKEND_VIDEO_TOOLBOX    = 4
} brovideo_backend_t;

typedef enum brovideo_pixel_format_t {
    BROVIDEO_PIXEL_RGBA8 = 0,
    BROVIDEO_PIXEL_NV12  = 1,
    BROVIDEO_PIXEL_BGRA8 = 2
} brovideo_pixel_format_t;

typedef enum brovideo_picture_memory_t {
    BROVIDEO_MEMORY_CPU    = 0,
    BROVIDEO_MEMORY_D3D11  = 1,
    BROVIDEO_MEMORY_DMABUF = 2
} brovideo_picture_memory_t;

typedef enum brovideo_hardware_t {
    BROVIDEO_HW_PREFER  = 0,
    BROVIDEO_HW_REQUIRE = 1,
    BROVIDEO_HW_FORBID  = 2
} brovideo_hardware_t;

typedef struct brovideo_capability_t {
    brovideo_codec_t codec;
    brovideo_direction_t direction;
    brovideo_backend_t backend;
    bool hardware;
    uint32_t max_width;
    uint32_t max_height;
    const char* device;
} brovideo_capability_t;

typedef struct brovideo_rect_t {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
} brovideo_rect_t;

typedef struct brovideo_dmabuf_plane_t {
    int fd;
    uint32_t offset;
    uint32_t pitch;
} brovideo_dmabuf_plane_t;

typedef struct brovideo_frame_t {
    uint32_t width;
    uint32_t height;
    uint32_t drm_format;
    uint64_t modifier;
    uint32_t plane_count;
    brovideo_dmabuf_plane_t planes[4];
    int acquire_fence_fd;
    const uint8_t* cpu;
    uint32_t cpu_stride;
    brovideo_pixel_format_t cpu_format;
    void* d3d11;
    int64_t pts_ns;
    bool damage_known;
    const brovideo_rect_t* damage;
    size_t damage_count;
} brovideo_frame_t;

typedef struct brovideo_encoder_config_t {
    brovideo_codec_t codec;
    uint32_t width;
    uint32_t height;
    uint32_t fps;
    uint32_t bitrate_kbps;
    bool allow_software;
} brovideo_encoder_config_t;

typedef struct brovideo_encoder_info_t {
    brovideo_backend_t backend;
    bool hardware;
    const char* description;
} brovideo_encoder_info_t;

typedef struct brovideo_decoder_config_t {
    brovideo_codec_t codec;
    brovideo_hardware_t hardware;
    brovideo_picture_memory_t output;
} brovideo_decoder_config_t;

typedef void (*brovideo_release_fn)(void* userdata);

typedef struct brovideo_packet_t brovideo_packet_t;
typedef struct brovideo_picture_t brovideo_picture_t;
typedef struct brovideo_encoder_t brovideo_encoder_t;
typedef struct brovideo_decoder_t brovideo_decoder_t;

/* Config / struct initialization helpers */
BROVIDEO_API void brovideo_encoder_config_init(brovideo_encoder_config_t* cfg);
BROVIDEO_API void brovideo_decoder_config_init(brovideo_decoder_config_t* cfg);
BROVIDEO_API void brovideo_frame_init(brovideo_frame_t* frame);

/* Codec, probe & bitstream utilities */
BROVIDEO_API const char* brovideo_codec_name(brovideo_codec_t codec);
BROVIDEO_API bool brovideo_parse_codec(const char* name, brovideo_codec_t* out);
BROVIDEO_API const char* brovideo_backend_name(brovideo_backend_t backend);
BROVIDEO_API bool brovideo_is_keyframe(brovideo_codec_t codec, const uint8_t* data, size_t size);

BROVIDEO_API bool brovideo_supported(brovideo_codec_t codec, brovideo_direction_t direction);
BROVIDEO_API size_t brovideo_capability_count(void);
BROVIDEO_API bool brovideo_capability_get(size_t index, brovideo_capability_t* out);
BROVIDEO_API size_t brovideo_unavailable_reason(brovideo_codec_t codec,
                                               brovideo_direction_t direction,
                                               char* buf, size_t cap);

/* Packet handle */
BROVIDEO_API brovideo_packet_t* brovideo_packet_create(void);
BROVIDEO_API void brovideo_packet_destroy(brovideo_packet_t* pkt);
BROVIDEO_API const uint8_t* brovideo_packet_data(const brovideo_packet_t* pkt);
BROVIDEO_API size_t brovideo_packet_size(const brovideo_packet_t* pkt);
BROVIDEO_API bool brovideo_packet_is_keyframe(const brovideo_packet_t* pkt);
BROVIDEO_API int64_t brovideo_packet_pts_ns(const brovideo_packet_t* pkt);

/* Picture handle */
BROVIDEO_API brovideo_picture_t* brovideo_picture_create(void);
BROVIDEO_API void brovideo_picture_destroy(brovideo_picture_t* pic);
BROVIDEO_API bool brovideo_picture_ready(const brovideo_picture_t* pic);
BROVIDEO_API uint32_t brovideo_picture_width(const brovideo_picture_t* pic);
BROVIDEO_API uint32_t brovideo_picture_height(const brovideo_picture_t* pic);
BROVIDEO_API brovideo_pixel_format_t brovideo_picture_format(const brovideo_picture_t* pic);
BROVIDEO_API brovideo_picture_memory_t brovideo_picture_memory(const brovideo_picture_t* pic);
BROVIDEO_API uint32_t brovideo_picture_stride(const brovideo_picture_t* pic);
BROVIDEO_API uint32_t brovideo_picture_uv_offset(const brovideo_picture_t* pic);
BROVIDEO_API const uint8_t* brovideo_picture_data(const brovideo_picture_t* pic);
BROVIDEO_API size_t brovideo_picture_data_size(const brovideo_picture_t* pic);
BROVIDEO_API int64_t brovideo_picture_pts_ns(const brovideo_picture_t* pic);

BROVIDEO_API void* brovideo_picture_d3d11_device(const brovideo_picture_t* pic);
BROVIDEO_API void* brovideo_picture_d3d11_texture(const brovideo_picture_t* pic);
BROVIDEO_API uint32_t brovideo_picture_d3d11_subresource(const brovideo_picture_t* pic);
BROVIDEO_API uint32_t brovideo_picture_dmabuf_plane_count(const brovideo_picture_t* pic);
BROVIDEO_API bool brovideo_picture_dmabuf_plane(const brovideo_picture_t* pic,
                                                uint32_t index,
                                                brovideo_dmabuf_plane_t* out);
BROVIDEO_API uint32_t brovideo_picture_dmabuf_drm_format(const brovideo_picture_t* pic);
BROVIDEO_API uint64_t brovideo_picture_dmabuf_modifier(const brovideo_picture_t* pic);

/* Encoder handle */
BROVIDEO_API brovideo_encoder_t* brovideo_encoder_create(const brovideo_encoder_config_t* cfg,
                                                         char* err_buf, size_t err_cap);
BROVIDEO_API void brovideo_encoder_destroy(brovideo_encoder_t* enc);
BROVIDEO_API const char* brovideo_encoder_last_error(const brovideo_encoder_t* enc);
BROVIDEO_API bool brovideo_encoder_encode(brovideo_encoder_t* enc,
                                          const brovideo_frame_t* frame,
                                          bool force_keyframe,
                                          brovideo_release_fn release_cb,
                                          void* release_userdata,
                                          brovideo_packet_t* out_pkt);
BROVIDEO_API bool brovideo_encoder_encode_repeat(brovideo_encoder_t* enc,
                                                 bool force_keyframe,
                                                 brovideo_packet_t* out_pkt);
BROVIDEO_API bool brovideo_encoder_can_repeat(const brovideo_encoder_t* enc);
BROVIDEO_API void brovideo_encoder_request_keyframe(brovideo_encoder_t* enc);
BROVIDEO_API bool brovideo_encoder_reconfigure(brovideo_encoder_t* enc,
                                               const brovideo_encoder_config_t* cfg);
BROVIDEO_API bool brovideo_encoder_info(brovideo_encoder_t* enc, brovideo_encoder_info_t* out);

/* Decoder handle */
BROVIDEO_API brovideo_decoder_t* brovideo_decoder_create(const brovideo_decoder_config_t* cfg,
                                                         char* err_buf, size_t err_cap);
BROVIDEO_API void brovideo_decoder_destroy(brovideo_decoder_t* dec);
BROVIDEO_API const char* brovideo_decoder_last_error(const brovideo_decoder_t* dec);
BROVIDEO_API bool brovideo_decoder_decode(brovideo_decoder_t* dec,
                                          const uint8_t* data, size_t size,
                                          int64_t pts_ns,
                                          brovideo_picture_t* out_pic);
BROVIDEO_API const char* brovideo_decoder_describe(brovideo_decoder_t* dec);
BROVIDEO_API bool brovideo_decoder_is_hardware(const brovideo_decoder_t* dec);
BROVIDEO_API brovideo_codec_t brovideo_decoder_codec(const brovideo_decoder_t* dec);

#ifdef __cplusplus
}
#endif

#endif /* BROVIDEO_BROVIDEO_C_H */
