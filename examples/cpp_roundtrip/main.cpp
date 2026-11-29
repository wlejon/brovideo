#include "brovideo/brovideo.h"

#include <iostream>
#include <string>
#include <vector>

int main() {
    brovideo::Codec codec = brovideo::Codec::H264;
    if (!brovideo::supported(codec, brovideo::Direction::Encode) ||
        !brovideo::supported(codec, brovideo::Direction::Decode)) {
        codec = brovideo::Codec::Raw;
    }

    const uint32_t w = 64, h = 64;
    std::vector<uint8_t> rgba(w * h * 4, 255);
    for (uint32_t i = 0; i < w * h; ++i) {
        rgba[i * 4 + 0] = static_cast<uint8_t>(i & 0xFF);
        rgba[i * 4 + 1] = 128;
        rgba[i * 4 + 2] = 64;
    }

    brovideo::EncoderConfig ec;
    ec.codec = codec;
    ec.width = w;
    ec.height = h;
    ec.fps = 30;
    ec.bitrate_kbps = 2000;

    std::string err;
    auto enc = brovideo::create_encoder(ec, &err);
    if (!enc) {
        std::cerr << "encoder error: " << err << "\n";
        return 1;
    }

    brovideo::Frame frame;
    frame.width = w;
    frame.height = h;
    frame.cpu = rgba.data();
    frame.cpu_stride = w * 4;
    frame.pts_ns = 2000;

    brovideo::Packet pkt;
    if (!enc->encode(frame, true, nullptr, pkt, &err)) {
        std::cerr << "encode error: " << err << "\n";
        return 1;
    }
    std::cout << "codec=" << brovideo::codec_name(codec)
              << " encoder=" << enc->info().description
              << " packetBytes=" << pkt.data.size() << "\n";

    auto dec = brovideo::create_decoder({codec}, &err);
    if (!dec) {
        std::cerr << "decoder error: " << err << "\n";
        return 1;
    }

    brovideo::Picture pic;
    if (!dec->decode(pkt.data, pkt.pts_ns, pic, &err)) {
        std::cerr << "decode error: " << err << "\n";
        return 1;
    }
    std::cout << "decoded ready=" << pic.ready
              << " size=" << pic.width << "x" << pic.height << "\n";
    return 0;
}
