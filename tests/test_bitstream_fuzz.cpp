// Adversarial & fuzz tests for brovideo bitstream parsers, Raw codec bounds,
// and (on Linux VA-API builds) the H.264 / HEVC / AV1 VLD parsers via a mock
// DecodeSession (no hardware GPU required).
#include "brovideo/bitstream.h"
#include "brovideo/brovideo.h"
#include "check.h"

#if defined(BROVIDEO_HAVE_VAAPI)
#include "vaapi/va_bitreader.h"
#include "vaapi/va_dec_hevc_parse.h"
#include "vaapi/va_decoder.h"
#endif

#include <atomic>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace brovideo;

namespace {

uint64_t xorshift64(uint64_t& state) noexcept {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

void test_keyframe_and_raw_bounds() {
    check::phase("keyframe & raw bounds");

    // Extreme encoder dimensions must be rejected cleanly before allocation/overflow.
    {
        EncoderConfig huge;
        huge.codec = Codec::Raw;
        huge.width = 100000;
        huge.height = 100000;
        std::string err;
        CHECK(create_encoder(huge, &err) == nullptr);

        EncoderConfig ok_cfg;
        ok_cfg.codec = Codec::Raw;
        ok_cfg.width = 16;
        ok_cfg.height = 16;
        auto enc = create_encoder(ok_cfg, &err);
        CHECK(enc != nullptr);
        if (enc) {
            CHECK(!enc->reconfigure(huge, &err));
            // Stride smaller than width * 4 must fail and still invoke release exactly once.
            std::vector<uint8_t> pixels(16 * 16 * 4, 0xAA);
            Frame bad;
            bad.width = 16;
            bad.height = 16;
            bad.cpu = pixels.data();
            bad.cpu_stride = 16;  // < 64
            bad.cpu_format = PixelFormat::RGBA8;
            int released = 0;
            Packet pkt;
            CHECK(!enc->encode(bad, true, [&] { ++released; }, pkt, &err));
            CHECK(released == 1);
        }
    }

    // Fuzz is_keyframe across all codecs and RawDecoder on random/truncated inputs.
    auto dec = create_decoder(DecoderConfig{Codec::Raw, Hardware::Forbid, PictureMemory::Cpu}, nullptr);
    CHECK(dec != nullptr);
    uint64_t rng = 0x123456789abcdef0ULL;
    for (int iter = 0; iter < 3000; ++iter) {
        const size_t len = size_t(xorshift64(rng) % 256);
        std::vector<uint8_t> buf(len);
        for (size_t i = 0; i < len; ++i) buf[i] = uint8_t(xorshift64(rng) & 0xffu);
        for (Codec c : {Codec::Raw, Codec::H264, Codec::HEVC, Codec::AV1}) {
            (void)is_keyframe(c, buf);
        }
        if (dec) {
            Picture pic;
            std::string err;
            (void)dec->decode(buf, iter, pic, &err);
        }
    }
}

void test_raw_concurrency() {
    check::phase("raw concurrent encode/decode");
    constexpr int kThreads = 4;
    std::vector<std::thread> threads;
    std::atomic<int> ok_count{0};
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            EncoderConfig cfg;
            cfg.codec = Codec::Raw;
            cfg.width = 32;
            cfg.height = 16;
            auto enc = create_encoder(cfg, nullptr);
            auto dec = create_decoder(DecoderConfig{Codec::Raw, Hardware::Forbid, PictureMemory::Cpu}, nullptr);
            if (!enc || !dec) return;
            std::vector<uint8_t> px(32 * 16 * 4, uint8_t(t * 37));
            for (int f = 0; f < 25; ++f) {
                px[(f * 13) % px.size()] ^= uint8_t(f + 1);
                Frame frame;
                frame.width = 32;
                frame.height = 16;
                frame.cpu = px.data();
                frame.cpu_format = PixelFormat::RGBA8;
                Packet pkt;
                int rel = 0;
                if (!enc->encode(frame, f == 0, [&] { ++rel; }, pkt, nullptr)) return;
                if (rel != 1) return;
                (void)is_keyframe(Codec::Raw, pkt.data);
                Picture pic;
                if (!dec->decode(pkt.data, f, pic, nullptr) || !pic.ready) return;
            }
            ok_count.fetch_add(1, std::memory_order_relaxed);
        });
    }
    for (auto& th : threads) th.join();
    CHECK(ok_count.load() == kThreads);
}

#if defined(BROVIDEO_HAVE_VAAPI)

class MockDecodeSession final : public vaapi::DecodeSession {
public:
    int acquire_surface(uint32_t coded_w, uint32_t coded_h, VASurfaceID& out_id, std::string* err) override {
        if (coded_w == 0 || coded_h == 0 || coded_w > 16384 || coded_h > 16384) {
            if (err) *err = "mock invalid surface dims";
            return -1;
        }
        if (coded_w != width_ || coded_h != height_) {
            width_ = coded_w;
            height_ = coded_h;
            ++gen_;
            for (int& r : refs_) r = 0;
        }
        for (int i = 0; i < 20; ++i) {
            const int idx = (next_ + i) % 20;
            if (refs_[idx] == 0) {
                next_ = (idx + 1) % 20;
                out_id = VASurfaceID(100 + idx);
                return idx;
            }
        }
        if (err) *err = "mock pool exhausted";
        return -1;
    }
    void ref_surface(int idx) override {
        if (idx >= 0 && idx < 20) ++refs_[idx];
    }
    void unref_surface(int idx) override {
        if (idx >= 0 && idx < 20 && refs_[idx] > 0) --refs_[idx];
    }
    VASurfaceID surface_id(int idx) const override {
        return (idx >= 0 && idx < 20) ? VASurfaceID(100 + idx) : VA_INVALID_SURFACE;
    }
    uint64_t pool_generation() const override { return gen_; }
    bool submit_picture(VASurfaceID, const std::function<bool(vaapi::BufferList&, std::string*)>&,
                        std::string*) override {
        // Do not call into libva: validate parser + DPB + parameter building only.
        return true;
    }

private:
    int refs_[20]{};
    int next_ = 0;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint64_t gen_ = 0;
};

std::vector<uint8_t> read_fixture(const char* name) {
#if defined(BROVIDEO_FIXTURE_DIR)
    std::ifstream in(std::string(BROVIDEO_FIXTURE_DIR) + "/" + name, std::ios::binary);
    if (!in) return {};
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
#else
    (void)name;
    return {};
#endif
}

void fuzz_va_parsers() {
    check::phase("VA-API H.264/HEVC/AV1 parser fuzzing");

    // 1. Direct BitReader & HEVC RPS edge cases (extreme Exp-Golomb / signed deltas).
    {
        const uint8_t zeros[16]{};
        vaapi::BitReader r(zeros, true);
        (void)r.ue();
        CHECK(!r.ok());

        // Extreme delta_minus1 in HEVC ST-RPS must be rejected without signed overflow UB.
        const uint8_t bad_rps[] = {0x40, 0x00, 0x01, 0xff, 0xff, 0xff};
        vaapi::BitReader rr(bad_rps, false);
        vaapi::hevc::StRps st{};
        CHECK(!vaapi::hevc::parse_st_rps(rr, 0, 0, nullptr, st));

        // Non-zero trailing alignment bits must fail cleanly without hanging in align_byte / hevc_byte_alignment.
        const uint8_t bad_align[] = {0xff};
        vaapi::BitReader r_align(bad_align, false);
        (void)r_align.u(3);
        r_align.align_byte();
        CHECK(!r_align.ok());

        vaapi::BitReader r_hevc_align(bad_align, false);
        (void)r_hevc_align.u(3);
        r_hevc_align.hevc_byte_alignment();
        CHECK(!r_hevc_align.ok());
    }

    // 1b. H.264 interlaced / field-coded SPS (frame_mbs_only_flag=0) must be rejected explicitly.
    {
        // Minimal Annex-B Baseline SPS (profile_idc=66, level=30, sps_id=0,
        // log2_max_frame_num_minus4=0, poc_type=0, log2_max_poc_lsb_minus4=0,
        // max_num_ref_frames=1, gaps=0, pic_w_mbs_minus1=1, pic_h_map_units_minus1=1):
        // After profile/constraint/level (0x42, 0x00, 0x1e):
        //   ue(0)=1, ue(0)=1, ue(0)=1, ue(0)=1, ue(1)=010, flag(0)=0, ue(1)=010, ue(1)=010
        //   -> bits: 1111 010 0 010 010 (14 bits)
        //   Progressive: frame_mbs_only_flag=1, direct_8x8=0, crop=0, vui=0, rbsp_stop=1
        //     bits: 11110100 01001010 00100000 -> 0xF4, 0x4A, 0x20
        //   Interlaced:  frame_mbs_only_flag=0, mbaff=0, direct_8x8=0, crop=0, vui=0, rbsp_stop=1
        //     bits: 11110100 01001000 00010000 -> 0xF4, 0x48, 0x10
        const uint8_t interlaced_sps[] = {0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1e, 0xf4, 0x48, 0x10};
        const uint8_t progressive_sps[] = {0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1e, 0xf4, 0x4a, 0x20};
        // Minimal PPS (pps_id=0, sps_id=0, entropy=0, pic_order_present=0, slice_groups=0,
        // l0=0, l1=0, weighted=0, bipred=0, qp=0, qs=0, chroma_qp=0, deblock=0, cip=0, red=0, stop=1)
        const uint8_t pps0[] = {0x00, 0x00, 0x00, 0x01, 0x68, 0xce, 0x38, 0x80};
        auto dec = vaapi::make_h264_decoder();
        MockDecodeSession session;
        vaapi::DecodedUnit unit;
        std::string err;
        // Progressive SPS + PPS parse cleanly.
        CHECK(dec->decode_packet(progressive_sps, session, unit, &err));
        CHECK(!unit.has_output);
        CHECK(dec->decode_packet(pps0, session, unit, &err));
        // Replacing sps_id=0 with an interlaced SPS must fail AND invalidate stale sps_[0].
        err.clear();
        CHECK(!dec->decode_packet(interlaced_sps, session, unit, &err));
        CHECK(err.find("interlaced") != std::string::npos);
        err.clear();
        CHECK(!dec->decode_packet(pps0, session, unit, &err));
        dec->reset();
    }

    // 2. Mutated real fixtures + random NAL/OBU fuzzing across H.264, HEVC, AV1 parsers.
    auto run_codec_fuzz = [](std::unique_ptr<vaapi::DecodeCodec> codec, const std::vector<uint8_t>& seed,
                             bool annexb, uint64_t seed_rng) {
        MockDecodeSession session;
        vaapi::DecodedUnit unit;
        std::string err;
        uint64_t rng = seed_rng;

        if (!seed.empty()) {
            // Whole fixture and prefix truncations
            (void)codec->decode_packet(seed, session, unit, &err);
            for (size_t cut = 0; cut < std::min<size_t>(seed.size(), 512); cut += 7) {
                (void)codec->decode_packet(std::span<const uint8_t>(seed.data(), cut), session, unit, &err);
            }
            // Bit-flip mutations of real fixture
            for (int iter = 0; iter < 500; ++iter) {
                std::vector<uint8_t> mut(seed.begin(),
                                         seed.begin() + std::ptrdiff_t(std::min<size_t>(seed.size(), 2048)));
                const size_t flips = 1 + size_t(xorshift64(rng) % 8);
                for (size_t f = 0; f < flips; ++f) {
                    mut[size_t(xorshift64(rng) % mut.size())] ^= uint8_t(1u << (xorshift64(rng) & 7u));
                }
                (void)codec->decode_packet(mut, session, unit, &err);
                if ((iter & 31) == 0) codec->reset();
            }
        }

        // Completely random NAL / OBU packets
        for (int iter = 0; iter < 1500; ++iter) {
            const size_t len = 1 + size_t(xorshift64(rng) % 192);
            std::vector<uint8_t> pkt;
            pkt.reserve(len + 16);
            if (annexb) {
                const int nals = 1 + int(xorshift64(rng) % 4);
                for (int k = 0; k < nals; ++k) {
                    pkt.push_back(0);
                    pkt.push_back(0);
                    pkt.push_back(0);
                    pkt.push_back(1);
                    const size_t nlen = 1 + size_t(xorshift64(rng) % 48);
                    for (size_t i = 0; i < nlen; ++i) pkt.push_back(uint8_t(xorshift64(rng) & 0xffu));
                }
            } else {
                for (size_t i = 0; i < len; ++i) pkt.push_back(uint8_t(xorshift64(rng) & 0xffu));
            }
            (void)codec->decode_packet(pkt, session, unit, &err);
            if ((iter & 63) == 0) codec->reset();
        }
        // Release surfaces before session exits scope; also validates reset() clears session_.
        codec->reset();
    };

    const auto h264_seed = read_fixture("halo_vaapi.h264");
    const auto hevc_seed = read_fixture("halo_vaapi.hevc");

    // Run all three parsers concurrently on separate threads to also exercise TSan!
    std::thread t_h264([&] { run_codec_fuzz(vaapi::make_h264_decoder(), h264_seed, true, 0x1111222233334444ULL); });
    std::thread t_hevc([&] { run_codec_fuzz(vaapi::make_hevc_decoder(), hevc_seed, true, 0x5555666677778888ULL); });
    std::thread t_av1([&] { run_codec_fuzz(vaapi::make_av1_decoder(), {}, false, 0x9999aaaabbbbccccULL); });
    t_h264.join();
    t_hevc.join();
    t_av1.join();
}

#endif  // BROVIDEO_HAVE_VAAPI

}  // namespace

int main() {
    test_keyframe_and_raw_bounds();
    test_raw_concurrency();
#if defined(BROVIDEO_HAVE_VAAPI)
    fuzz_va_parsers();
#endif
    return check::finish();
}
