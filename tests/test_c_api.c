#include "brovideo/brovideo_c.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;

static void check(int cond, const char* msg) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        exit(1);
    }
    ++g_checks;
}

typedef struct release_state {
    int count;
} release_state;

static void on_release(void* ud) {
    release_state* st = (release_state*)ud;
    if (st) st->count++;
}

static void fill_pattern(uint8_t* rgba, uint32_t w, uint32_t h, uint32_t seed) {
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            size_t idx = ((size_t)y * w + x) * 4;
            rgba[idx + 0] = (uint8_t)((x * 3 + seed) & 0xFF);
            rgba[idx + 1] = (uint8_t)((y * 5 + seed) & 0xFF);
            rgba[idx + 2] = (uint8_t)(((x ^ y) + seed) & 0xFF);
            rgba[idx + 3] = 255;
        }
    }
}

static void test_codec_roundtrip(brovideo_codec_t codec, const char* label) {
    /* (NVIDIA's H.264 encoder takes nothing under 145 pixels wide.) */
    const uint32_t w = 256;
    const uint32_t h = 256;
    uint8_t* rgba = (uint8_t*)malloc((size_t)w * h * 4);
    check(rgba != NULL, "allocate test frame");
    fill_pattern(rgba, w, h, 17);

    brovideo_encoder_config_t ecfg;
    brovideo_encoder_config_init(&ecfg);
    ecfg.codec = codec;
    ecfg.width = w;
    ecfg.height = h;
    ecfg.fps = 30;
    ecfg.bitrate_kbps = 4000;
    ecfg.allow_software = true;

    char err[256] = {0};
    brovideo_encoder_t* enc = brovideo_encoder_create(&ecfg, err, sizeof(err));
    if (!enc) {
        fprintf(stderr, "encoder create failed for %s: %s\n", label, err);
    }
    check(enc != NULL, "create encoder");

    brovideo_encoder_info_t info;
    check(brovideo_encoder_info(enc, &info), "query encoder info");
    check(info.description != NULL && info.description[0] != '\0', "encoder info description");

    brovideo_frame_t frame;
    brovideo_frame_init(&frame);
    frame.width = w;
    frame.height = h;
    frame.cpu = rgba;
    frame.cpu_stride = w * 4;
    frame.cpu_format = BROVIDEO_PIXEL_RGBA8;
    frame.pts_ns = 123456789LL;

    brovideo_packet_t* pkt = brovideo_packet_create();
    check(pkt != NULL, "create packet");

    release_state rel = {0};
    check(brovideo_encoder_encode(enc, &frame, true, on_release, &rel, pkt),
          "encode frame");
    check(rel.count == 1, "release callback called exactly once");
    check(brovideo_packet_size(pkt) > 0, "encoded packet non-empty");
    check(brovideo_packet_is_keyframe(pkt), "first packet is keyframe");
    check(brovideo_packet_pts_ns(pkt) == 123456789LL, "packet preserves pts_ns");
    check(brovideo_is_keyframe(codec, brovideo_packet_data(pkt), brovideo_packet_size(pkt)),
          "bitstream keyframe detector agrees");

    brovideo_decoder_config_t dcfg;
    brovideo_decoder_config_init(&dcfg);
    dcfg.codec = codec;
    dcfg.hardware = BROVIDEO_HW_PREFER;
    dcfg.output = BROVIDEO_MEMORY_CPU;

    brovideo_decoder_t* dec = brovideo_decoder_create(&dcfg, err, sizeof(err));
    check(dec != NULL, "create decoder");
    check(brovideo_decoder_codec(dec) == codec, "decoder codec matches");
    check(brovideo_decoder_describe(dec)[0] != '\0', "decoder describe non-empty");

    brovideo_picture_t* pic = brovideo_picture_create();
    check(pic != NULL, "create picture");

    check(brovideo_decoder_decode(dec,
                                  brovideo_packet_data(pkt),
                                  brovideo_packet_size(pkt),
                                  brovideo_packet_pts_ns(pkt),
                                  pic),
          "decode packet");

    /* Hardware codecs may buffer 1 frame; feed one more frame if needed */
    if (!brovideo_picture_ready(pic)) {
        fill_pattern(rgba, w, h, 42);
        frame.pts_ns = 223456789LL;
        release_state rel2 = {0};
        check(brovideo_encoder_encode(enc, &frame, false, on_release, &rel2, pkt),
              "encode second frame");
        check(rel2.count == 1, "second release callback called once");
        check(brovideo_decoder_decode(dec,
                                      brovideo_packet_data(pkt),
                                      brovideo_packet_size(pkt),
                                      brovideo_packet_pts_ns(pkt),
                                      pic),
              "decode second packet");
    }

    check(brovideo_picture_ready(pic), "decoded picture is ready");
    check(brovideo_picture_width(pic) == w, "decoded picture width matches");
    check(brovideo_picture_height(pic) == h, "decoded picture height matches");
    check(brovideo_picture_data(pic) != NULL && brovideo_picture_data_size(pic) > 0,
          "decoded picture has pixel bytes");

    if (codec == BROVIDEO_CODEC_RAW) {
        check(brovideo_picture_format(pic) == BROVIDEO_PIXEL_RGBA8, "Raw picture is RGBA8");
        check(memcmp(brovideo_picture_data(pic), rgba, (size_t)w * h * 4) == 0,
              "Raw round-trip is bit-exact");
    }

    brovideo_picture_destroy(pic);
    brovideo_decoder_destroy(dec);
    brovideo_packet_destroy(pkt);
    brovideo_encoder_destroy(enc);
    free(rgba);
}

int main(void) {
    check(brovideo_version_major() == BROVIDEO_VERSION_MAJOR, "version major matches");
    check(strcmp(brovideo_version_string(), "0.1.0") == 0, "version string");

    brovideo_codec_t parsed = BROVIDEO_CODEC_RAW;
    check(strcmp(brovideo_codec_name(BROVIDEO_CODEC_HEVC), "hevc") == 0, "codec_name hevc");
    check(brovideo_parse_codec("h265", &parsed) && parsed == BROVIDEO_CODEC_HEVC,
          "parse_codec h265 alias");
    check(!brovideo_parse_codec("nope", &parsed), "parse_codec rejects unknown");
    check(strcmp(brovideo_backend_name(BROVIDEO_BACKEND_RAW), "raw") == 0, "backend_name raw");

    check(brovideo_supported(BROVIDEO_CODEC_RAW, BROVIDEO_DIR_ENCODE), "Raw encode supported");
    check(brovideo_supported(BROVIDEO_CODEC_RAW, BROVIDEO_DIR_DECODE), "Raw decode supported");

    size_t cap_n = brovideo_capability_count();
    check(cap_n >= 2, "at least Raw encode+decode capabilities");
    brovideo_capability_t cap;
    check(brovideo_capability_get(0, &cap), "read first capability");

    test_codec_roundtrip(BROVIDEO_CODEC_RAW, "raw");

    if (brovideo_supported(BROVIDEO_CODEC_H264, BROVIDEO_DIR_ENCODE) &&
        brovideo_supported(BROVIDEO_CODEC_H264, BROVIDEO_DIR_DECODE)) {
        test_codec_roundtrip(BROVIDEO_CODEC_H264, "h264");
    }

    printf("brovideo C API test passed (%d checks)\n", g_checks);
    return 0;
}
