#include "brovideo/brovideo_c.h"

#include <stdio.h>
#include <stdlib.h>

static void release_frame(void* ud) {
    (void)ud;
}

int main(void) {
    brovideo_codec_t codec = BROVIDEO_CODEC_H264;
    if (!brovideo_supported(codec, BROVIDEO_DIR_ENCODE) ||
        !brovideo_supported(codec, BROVIDEO_DIR_DECODE)) {
        codec = BROVIDEO_CODEC_RAW;
    }

    const uint32_t w = 64, h = 64;
    uint8_t* rgba = (uint8_t*)calloc((size_t)w * h * 4, 1);
    for (uint32_t i = 0; i < w * h; ++i) {
        rgba[i * 4 + 0] = (uint8_t)(i & 0xFF);
        rgba[i * 4 + 1] = 128;
        rgba[i * 4 + 2] = 64;
        rgba[i * 4 + 3] = 255;
    }

    brovideo_encoder_config_t ecfg;
    brovideo_encoder_config_init(&ecfg);
    ecfg.codec = codec;
    ecfg.width = w;
    ecfg.height = h;
    ecfg.fps = 30;
    ecfg.bitrate_kbps = 2000;

    char err[256] = {0};
    brovideo_encoder_t* enc = brovideo_encoder_create(&ecfg, err, sizeof(err));
    if (!enc) {
        fprintf(stderr, "encoder error: %s\n", err);
        free(rgba);
        return 1;
    }

    brovideo_encoder_info_t info;
    brovideo_encoder_info(enc, &info);
    printf("brovideo %s | codec=%s | encoder=%s\n",
           brovideo_version_string(),
           brovideo_codec_name(codec),
           info.description ? info.description : "(unknown)");

    brovideo_frame_t frame;
    brovideo_frame_init(&frame);
    frame.width = w;
    frame.height = h;
    frame.cpu = rgba;
    frame.cpu_stride = w * 4;
    frame.pts_ns = 1000;

    brovideo_packet_t* pkt = brovideo_packet_create();
    if (!brovideo_encoder_encode(enc, &frame, true, release_frame, NULL, pkt)) {
        fprintf(stderr, "encode error: %s\n", brovideo_encoder_last_error(enc));
        brovideo_packet_destroy(pkt);
        brovideo_encoder_destroy(enc);
        free(rgba);
        return 1;
    }
    printf("encoded packet: %zu bytes (keyframe=%d)\n",
           brovideo_packet_size(pkt), (int)brovideo_packet_is_keyframe(pkt));

    brovideo_decoder_config_t dcfg;
    brovideo_decoder_config_init(&dcfg);
    dcfg.codec = codec;
    brovideo_decoder_t* dec = brovideo_decoder_create(&dcfg, err, sizeof(err));
    if (!dec) {
        fprintf(stderr, "decoder error: %s\n", err);
        brovideo_packet_destroy(pkt);
        brovideo_encoder_destroy(enc);
        free(rgba);
        return 1;
    }

    brovideo_picture_t* pic = brovideo_picture_create();
    if (!brovideo_decoder_decode(dec,
                                   brovideo_packet_data(pkt),
                                   brovideo_packet_size(pkt),
                                   brovideo_packet_pts_ns(pkt),
                                   pic)) {
        fprintf(stderr, "decode error: %s\n", brovideo_decoder_last_error(dec));
        brovideo_picture_destroy(pic);
        brovideo_decoder_destroy(dec);
        brovideo_packet_destroy(pkt);
        brovideo_encoder_destroy(enc);
        free(rgba);
        return 1;
    }
    printf("decoded picture ready=%d (%ux%u, %zu bytes)\n",
           (int)brovideo_picture_ready(pic),
           brovideo_picture_width(pic),
           brovideo_picture_height(pic),
           brovideo_picture_data_size(pic));

    brovideo_picture_destroy(pic);
    brovideo_decoder_destroy(dec);
    brovideo_packet_destroy(pkt);
    brovideo_encoder_destroy(enc);
    free(rgba);
    return 0;
}
