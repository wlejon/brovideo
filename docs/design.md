| `test_v4l2_unpack` | Linux with a system libjpeg | JPEG 4:2:2, 4:2:0, 4:4:4, 4:4:0 and grey to NV12, with and without Huffman tables, halves and broken ones; YUYV and UYVY; colour range and matrix from the format's fields; `--time` for 1080p |
# brovideo Design

`brovideo` encodes and decodes video through native OS APIs: frames (dmabuf + acquire fence, D3D11 texture, or CPU RGBA8/BGRA8/NV12/P010) in, packets out; packets in, pictures (CPU memory, DRM PRIME dmabuf, or D3D11 texture) out. It is a C++20 static (and optional shared) library with C++20 and pure-C11 APIs and no dependencies beyond the platform: `libva`/`libdrm` + `brodmabuf` and, for cameras that send MJPEG, libjpeg-turbo on Linux, Media Foundation + D3D11 on Windows, and VideoToolbox on macOS. `ffmpeg` is never linked; tests invoke it on `PATH` only as an external oracle.

`brovideo` is transport-agnostic. Consumers (`broremote`, `bro`'s `VideoEncoder`, etc.) own codec choice, keyframe cadence, sessions, and flow control.

## Repository Layout

```
include/brovideo/
  codec.h       Codec, Direction, Backend, Capability, capability probe
  frame.h       Frame (encoder input), Packet, Picture / GpuPicture (decoder output)
  encoder.h     ColorSpace, EncoderConfig, EncoderInfo, Encoder, create_encoder
  decoder.h     Hardware, DecoderConfig, Decoder, create_decoder
  bitstream.h   is_keyframe(codec, packet)
  camera.h      cameras, their modes and controls, frames as they arrive
  brovideo.h    C++20 umbrella header
  brovideo_c.h  pure-C11 ABI header
src/
  factory.cpp   names, per-(codec, direction) lazy probe, factory, Encoder base
  backend.h     BackendOps interface and backend declarations
  bitstream.cpp keyframe detection (H.264 IDR, HEVC IRAP, AV1 seq hdr + key frame, Raw intra)
  damage.h/.cpp shared ROI damage boost policy and BoostBudget rate tracker
  brovideo_c.cpp C11 ABI wrapper
  raw/          built-in Raw codec (docs/raw.md)
  vaapi/        Linux VA-API encoder + decoder (va_device, va_source, va_vpp,
                va_encoder, va_h264, va_hevc, va_av1, va_decoder, va_dec_h264,
                va_dec_hevc, va_dec_hevc_parse, va_dec_av1)
  mf/           Windows Media Foundation encoder + decoder (mf_util, mf_encoder,
                mf_decoder, mf_probe)
  vt/           macOS VideoToolbox encoder + decoder (vt_codec.h, vt_encoder, vt_decoder)
tests/          test_raw, test_bitstream_fuzz, test_c_api, brovideo_c_headers_check (all);
                test_vaapi, test_vaapi_decode (Linux); test_mf, test_mf_encode (Windows);
                test_text_quality (Linux/Windows); tests/fixtures/ (VA-API streams)
```

### Build Targets & Options

- **Targets**: `brovideo` (`brovideo::brovideo`, static library) and optional `brovideo_shared` (`brovideo::shared`, when `BROVIDEO_BUILD_SHARED=ON`).
- **Options**: `BROVIDEO_BUILD_TESTS` (on top-level), `BROVIDEO_BUILD_SHARED` (off), `BROVIDEO_INSTALL` (on top-level; installs CMake config + relocatable `brovideo.pc`), `BROVIDEO_WITH_VAAPI` (auto on Linux when `libva`, `libva-drm`, `libdrm` are found; resolves `brodmabuf` via `find_package` or `cmake/bro_deps.cmake`), `BROVIDEO_WITH_MF` (on Windows), `BROVIDEO_WITH_VT` (on macOS).
- **MSVC CRT**: Top-level MSVC builds link the CRT statically (`/MT` / `/MTd`); embedded builds inherit the parent project's CRT.

## Public API Summary

```cpp
enum class Codec : uint8_t { Raw = 0, H264 = 1, HEVC = 2, AV1 = 3 };  // stable wire values
enum class Direction : uint8_t { Encode, Decode };
enum class Backend : uint8_t { Raw, VaApi, MediaFoundation, VulkanVideo, VideoToolbox };
struct Capability { Codec codec; Direction direction; Backend backend; bool hardware;
                    uint32_t max_width, max_height; std::string device; };
const std::vector<Capability>& capabilities();  // probed once, hardware first
std::vector<Codec> codecs(Direction);           // Raw first
bool supported(Codec, Direction);
const Capability* best(Codec, Direction);
std::string unavailable_reason(Codec, Direction);

enum class ColorSpace : uint8_t { Bt709, Bt2100Pq };  // Bt2100Pq: HDR10 P010, AV1/HEVC, MF
struct EncoderConfig { Codec codec; ColorSpace color = Bt709; uint32_t width, height, fps = 60, bitrate_kbps = 20000;
                       bool allow_software = true;
                       H264Profile h264_profile = Any; };  // or ConstrainedBaseline
class Encoder {
    bool encode(const Frame&, bool force_keyframe, const std::function<void()>& release,
                Packet& out, std::string* err);
    bool encode_repeat(bool force_keyframe, Packet& out, std::string* err);
    bool can_repeat() const noexcept;
    void request_keyframe() noexcept;           // thread-safe; next encode is a keyframe
    bool reconfigure(const EncoderConfig&, std::string* err);  // bitrate / fps / size, not codec
    bool set_bitrate(uint32_t kbps, std::string* err);         // without a keyframe (MF, VideoToolbox, VA-API)
    const EncoderConfig& config() const;
    virtual EncoderInfo info() const;
};
std::unique_ptr<Encoder> create_encoder(const EncoderConfig&, std::string* err);

enum class Hardware : uint8_t { Prefer, Require, Forbid };
struct DecoderConfig { Codec codec; Hardware hardware = Prefer; PictureMemory output = Cpu; };
class Decoder {
    virtual bool decode(std::span<const uint8_t> packet, int64_t pts_ns, Picture& out, std::string* err);
    virtual std::string describe() const;
    virtual bool hardware() const;
    Codec codec() const;
};
std::unique_ptr<Decoder> create_decoder(const DecoderConfig&, std::string* err);
```

### API Contract

- **Stream shape**: Low-latency I/P only, each predicted frame referencing only the previous picture, no B-frames, no reordering, one packet per `encode()`, constant bitrate. Keyframes carry parameter sets in-band (Annex B for H.264/HEVC, temporal unit of OBUs with sequence header for AV1) so decoding can start at any keyframe.
- **Release callback**: `encode()` calls `release` exactly once (guaranteed by the `Encoder` base class even on error) as soon as the frame memory is no longer read (for dmabufs, after the acquire fence signals and the GPU copy finishes, before encoding completes). `Frame` borrows all fds and pointers.
- **Keyframes**: Emitted on the first frame, after `reconfigure()`, after an encode failure, when `force_keyframe` is true, or after `request_keyframe()`.
- **Reconfigure**: Changes bitrate, fps, or size from the next frame (which becomes a keyframe). Cannot change `codec`. Returning `false` leaves the encoder unchanged so the caller can recreate it.
- **Repeats**: `encode_repeat()` re-encodes the last picture from the encoder's internal copy (supported by Raw, VA-API, Media Foundation, and VideoToolbox) with the last frame's `pts_ns`. A predicted repeat refines a soft frame after a large scene change (`test_vaapi` measures 18 dB rising to 50 dB over ~25 HEVC repeats at 20 Mbit/s). A keyframe repeat serves a joining decoder without needing a new frame. `can_repeat()` is `false` before the first frame, after failure, or after `reconfigure()`.
- **Lost sync**: `decode()` returns `false` on bad bitstreams or lost sync (predicted frame before any keyframe or after an error) and accepts only a keyframe afterward. `out.ready` is `false` when the decoder consumed the packet without producing a picture yet. `pts_ns` passes through to the output `Picture`.
- **Pictures**: CPU pictures are `PixelFormat::RGBA8` (Raw) or `PixelFormat::NV12` (all other codecs). GPU output returns `PictureMemory::D3D11` (Media Foundation DXVA texture slice) or `PictureMemory::Dmabuf` (VA-API exported DRM PRIME NV12) via `GpuPicture` with a `keepalive` handle; unsupported combinations fall back to `PictureMemory::Cpu`, so callers inspect `Picture::memory`. Decoders crop conformance windows where possible; AV1 has no crop signal (VCN 4 pads 1080 lines to 1082), so consumers crop to the intended size.
- **Honest lazy probe**: Each `(Codec, Direction)` pair is probed once per process on first use. A codec is listed only if it actually works on the host (VA-API: entrypoint + VideoProc present; Media Foundation: real keyframe decode succeeds). `capabilities()` probes all pairs (~15 ms per VA node; several seconds on Windows). `unavailable_reason()` reports why a codec is missing.

### Damage-Aware Encoding

`Frame::damage_known` and `Frame::damage` (rects in frame pixels; known + empty means unchanged) are optional hints. Every pixel is encoded either way.

- **Problem**: With a short CBR HRD buffer, a large change pushes QP near its coarsest. If small updates immediately follow (e.g., a 20 Hz progress line), each frame stays soft with no idle gap for repeats. On halo (1080p, 20 Mbit/s), a rewritten line after a window opens lands at 20.7 dB (HEVC), 19.0 dB (H.264), and 22.8 dB (AV1).
- **VA-API ROI boost**: When the driver reports `roi_rc_qp_delta_support`, VA-API applies `VAEncMiscParameterTypeROI` QP deltas: `-30` QP steps for damage <= 2% of frame area, tapering linearly to `0` at 40%. Rects align outward to the codec QP block (16 px H.264, 64 px HEVC/AV1; radeonsi rounds region origins up) and merge to the driver's region limit.
- **Rate budget**: `damage_boost()` and `BoostBudget` (`src/damage.h`) track packet bytes against the target bitrate and taper the boost while overshooting (up to 0.5 s of budget, zero past that), keeping sustained small updates within bitrate while boosting bursts in full. Keyframes and repeats are not boosted.
- **Measured impact (VA-API, 1080p 20 Mbit/s)**:
  - Line after window open: 48.1 dB (HEVC), 36.8 dB (H.264), 45.7 dB (AV1).
  - 16 lines at 20 Hz: 42.4 / 34.6 / 54.8 dB (vs 37.2 / 33.8 / 50.2 dB without boost).
  - Window open packet size: unchanged (~220 kB vs 680-940 kB with a whole-frame `max_qp` cap).
- **Media Foundation**: Ignores damage hints; NVENC rate control already lands those lines at 54-60 dB (emitting 0.7-1.1 MB for a large change).

### Environment Variables

| Variable | Effect |
|---|---|
| `BROVIDEO_HARDWARE=0` | Treat `Hardware::Prefer` as `Hardware::Forbid` (software decode) |
| `BROVIDEO_VAAPI_DEVICE` | Override VA-API render node (e.g. `/dev/dri/renderD129`) |
| `BROVIDEO_VAAPI_DEBUG=1` | Log VA-API backend diagnostics |
| `BROVIDEO_TEST_CODEC` | Restrict hardware encode tests to one codec (`h264`, `hevc`, `av1`) |

## Adding a Backend

Implement `detail::BackendOps` (`src/backend.h`): `probe(codec, direction)`, `create_encoder`, and `create_decoder`. Add sources and a `BROVIDEO_HAVE_*` macro in `CMakeLists.txt`, declare the backend in `src/backend.h`, and add one entry to `backends()` in `src/factory.cpp`. The factory sorts capabilities hardware-first. `Backend::VulkanVideo` is reserved for a future Vulkan Video backend.

## Backends

### VA-API (Linux: Encode + Decode)

- **Input path**: Waits on `acquire_fence_fd` via `brodmabuf::SyncFile` (1 s timeout), imports dmabuf via DRM PRIME 2 with modifier (`XRGB8888`, `ARGB8888`, `XBGR8888`, `ABGR8888`; multi-plane buffers share one object for DCC metadata), runs VideoProc to an internal NV12 surface (BT.709 limited range, scaled to visible size), waits for the copy, calls `release`, then encodes. CPU frames (`RGBA8`/`BGRA8`) copy into a VA surface and use the same VideoProc pass. Imported dmabuf surfaces are destroyed per frame so caller buffers are never pinned.
- **Colour & chroma**: RGB input is tagged BT.709 (tagging sRGB causes radeonsi to apply a transfer conversion lifting mid-tones by ~5 code values). Chroma is centre-sited (`chroma_sample_loc_type = 1`, +1.3 dB RGB PSNR over point-sampling) with BT.709 limited-range VUI.
- **Device selection**: One `VADisplay` per encoder, opened on the first frame from the dmabuf's exporting driver (`/proc/self/fdinfo` `exp_name`), else the first render node supporting the codec + VideoProc, or `$BROVIDEO_VAAPI_DEVICE`. Probing opens each node once per process (~15 ms).
- **Rate control & sequence**: I/P only (two alternating reconstructed surfaces), CBR with 50 ms HRD buffer (~3 frames at 60 fps; keeps big desktop changes around ~110 kB vs ~450 kB with a 500 ms buffer), and `disable_bit_stuffing` enabled (avoids wasted bandwidth and a VCN 4 firmware ENC 1.24 ring hang on AV1 padding OBUs > ~35 KB).
  - H.264: High (fallback Main / Constrained Baseline), 8-bit `frame_num` and POC type 0 wrapping.
  - HEVC: Main, `IDR_W_RADL` + `TRAIL_R`, explicit 1-entry short-term RPS, surface alignment via `VASurfaceAttribAlignmentSize` (64x16 on radeonsi) with SPS crop.
  - AV1: Profile 0, slot 0 holds previous frame; VCN 4 encodes at surface alignment (1366x770 -> 1408x784, 1080 -> 1082) with visible size only in `render_size`. Because radeonsi reads only the first OBU of a packed header buffer, the encoder prepends the temporal delimiter OBU directly to the output packet.
- **Packed headers**: Written for sequence (SPS/VPS with `max_num_reorder_frames=0`, `max_dec_frame_buffering=1`), picture (PPS), and slice when supported. Required on radeonsi (Mesa 26) to avoid `nal_unit_type = 0` slices and missing parameter sets.
- **Reconfigure**: Bitrate changes keep the session and emit new sequence/RC parameters on the next forced keyframe; size or fps changes reopen the session on the next frame.
- **Decoder**: `va_decoder.cpp` + `va_dec_{h264,hevc,av1}.cpp` decode elementary streams on VA-API surfaces to `PictureMemory::Cpu` (NV12) or `PictureMemory::Dmabuf` (exported DRM PRIME NV12).
- **Measured encode latency** (halo: Radeon 8060S, VCN 4.0.5, Mesa radeonsi, dmabuf to packet, mean / p99):
  - 1920x1080: H.264 2.9 / 4.5 ms, HEVC 2.9 / 4.2 ms, AV1 2.7 / 3.9 ms.
  - 2560x1440: 4.4-4.5 / 7 ms.

### Media Foundation (Windows: Encode + Decode)

- **Encoder (`mf_encoder.cpp`)**: Hardware MFTs (NVENC, AMF, QSV) backed by D3D11 for H.264, HEVC, and AV1, supporting async (`IMFMediaEventGenerator`) or sync MFTs, CPU (`RGBA8`/`BGRA8`/`NV12`/`P010`) and D3D11 texture input, low-latency CBR, in-band parameter sets, `encode_repeat()`, keyframe forcing, reconfigure, and HDR10 (`ColorSpace::Bt2100Pq`, P010 BT.2020 PQ for HEVC/AV1).
- **Decoder (`mf_decoder.cpp`)**: System synchronous decoder MFTs (`msmpeg2vdec` for H.264; HEVC/AV1 Video Extensions where installed). When `MF_SA_D3D11_AWARE` and hardware is allowed, attaches a multithread-protected D3D11 device via `IMFDXGIDeviceManager` for DXVA; falls back to software unless `Hardware::Require`.
  - **Output**: CPU mode reads DXVA slices back via a staging texture (or `IMF2DBuffer` in software); `PictureMemory::D3D11` hands over the texture slice directly with `keepalive`. Minimum display aperture is applied (e.g., 1080 lines from a 1088-line surface).
  - **Low latency**: Sets `CODECAPI_AVLowLatencyMode` and `MF_LOW_LATENCY`, handles `MF_E_TRANSFORM_STREAM_CHANGE` on first keyframe and resolution changes, and feeds an access unit / temporal delimiter when an MFT holds a picture waiting for the next AU start (avoiding drain, which terminates some MFTs).
  - **Sync & probe**: Checks `is_keyframe()` before feeding to catch lost sync (MFTs otherwise conceal); flushes MFT on error. `mf_probe.cpp` validates each codec in hardware (`<adapter> (D3D11)`) and software (`CPU`) by decoding an embedded 192x192 flat-grey keyframe (~0.6 s total for all three).
- **Measured decode latency** (RTX 4090, Windows 11, 1920x1080 to CPU NV12): H.264 1.9-2.3 ms HW / 3.6 ms SW; HEVC 1.4-1.6 ms HW / 4.1 ms SW.

### VideoToolbox (macOS: Encode + Decode)

Enabled when `BROVIDEO_WITH_VT=ON` (`src/vt/vt_encoder.cpp`, `src/vt/vt_decoder.cpp`). Uses `VideoToolbox`, `CoreMedia`, and `CoreVideo` for hardware or software H.264 and HEVC low-latency encoding (including `encode_repeat()`) and decoding with Annex B framing and in-band parameter sets.

## Cameras

`camera.h` is separate from the codecs: `cameras()`, `camera_modes(id)` and `open_camera(config, on_frame)`. It is made for tracking a face with as little delay as the camera allows.

- **Frames** come as NV12 on the camera's own thread, valid during the call. Each call gets the newest there is, so a slow caller misses pictures and never sees an old one. `camera_to_rgba` converts any rectangle, so a crop costs only its own pixels.
- **Time**: `taken_ns` is the camera driver's stamp and `arrived_ns` when the unpacked picture was here, both on `std::chrono::steady_clock`. A stamp in the future or over a second old is not believed and `arrived_ns` stands in for it.
- **Mode**: `choose_camera_mode` (`src/camera.cpp`) takes the size first (larger before smaller), then the rate, then the wire that costs least to unpack.
- **Controls**: exposure in seconds, gain and focus over the camera's range, white balance in kelvin. Closing the camera puts back what was changed, since a camera keeps its settings for the next program; one killed outright cannot. A fixed short exposure keeps a dim room from blurring the pictures and halving their rate.
- **Media Foundation (`mf_camera.cpp`)**: an asynchronous `IMFSourceReader` with `MF_LOW_LATENCY`, always asked for the next picture, since it queues what is not; a second thread hands over the newest. On a 32 fps virtual camera, a caller that takes 60 ms gets pictures 16 ms old. The reader's converter unpacks MJPEG and YUY2. Exposure is a power of two of a second there (`IAMCameraControl`).
- **AVFoundation (`avf_camera.mm`)**: an `AVCaptureSession` whose video output, while its call is busy, keeps the picture that came first and drops the newer ones; so its call only takes pictures in, and a second queue hands over the newest. On a MacBook's 30 fps camera a picture is about 62 ms old when it comes, and about 80 ms on average for a caller that takes 60 ms or 100; the first few seconds after a program first opens the camera can be 40 ms slower. NV12 in the camera's own range where it makes NV12. A format that takes a range of rates is listed at its ends and at the usual rates between. Stamps are on the host clock, which stands still while the machine sleeps and the steady clock does not, so each is carried over by the difference read at that moment. macOS lets a program hand exposure, focus and white balance back to the camera and set none of them, nor gain: `set_controls` returns false for a value. `open_camera` waits for the user's answer when macOS has to ask for the camera, so it belongs off the main thread; an `.app` needs `NSCameraUsageDescription`.
- **V4L2 (`v4l2/v4l2_camera.cpp`, Linux)**: four mapped buffers and a thread that waits in `poll`. It takes the newest filled buffer and gives older ones straight back. When a slow caller let every buffer fill, all are given back and the next picture is waited for: the camera had been dropping pictures, so the newest of those would be old. NV12 goes through as it is, YUYV, UYVY and MJPEG are unpacked (`v4l2_unpack.cpp`); a node's other formats are not listed. MJPEG is libjpeg-turbo's: bro's (`broimage_jpeg_turbo`) or the system's, and without one those modes are not listed. A stamp counts only if the driver says it is monotonic. `id` is the `/dev/v4l/by-id` link, else `by-path`, else the node. Cameras under `/sys/devices/virtual` (v4l2loopback) and vivid are listed last. Multi-planar nodes (phones, some boards) are not read.

Measured on an Elgato Facecam (USB, RTX 4090 machine): 60.0 fps with none late, uncompressed and MJPEG alike. From taken to here 20 ms at 1080p and 9 ms at 720p, uncompressed; MJPEG is no sooner (21 and 10). A caller that takes 60 ms gets 720p pictures 16 ms old.

A system with no camera backend builds with `cameras()` empty and says so in `err`.

`test_camera --list` prints the cameras and their modes; `test_camera --watch NAME 1920x1080@60 8` runs one for five seconds at an 8 ms exposure (a fifth argument: ms to hold each picture) and prints its rate, gaps and delay.

## Test Suite

| Test | Platforms | Coverage |
|---|---|---|
| `test_camera` | All | Mode choice, NV12 to RGBA in both ranges and matrices, crops from odd pixels; opens no camera |
| `test_raw` | All | Raw round-trip (odd sizes, padded strides, BGRA, single-run unchanged frames), hostile packets, `Encoder` contract (`release` once, keyframes, reconfigure), factory/probe, `is_keyframe` |
| `test_bitstream_fuzz` | All | Adversarial/fuzz testing of `is_keyframe`, Raw codec bounds, and (on VA-API builds) H.264/HEVC/AV1 VLD parsers via a mock `DecodeSession` without GPU |
| `test_c_api` & `brovideo_c_headers_check` | All | Strict C11 header check (`-std=c11 -Wall -Wextra -Werror`) and C11 API round-trip (probe, Raw encode/decode, errors, teardown) |
| `test_vaapi` | Linux (exit 77 if no VA encoder) | 300-frame CPU sequence past `frame_num`/POC wrap with ffmpeg oracle, BGRA, odd crops, bitrate/size reconfigure, GBM dmabufs with `sync_file` fences and modifiers (incl. DCC), `release` timing, luma PSNR >= 35 dB, RGB within 5 dB of 4:2:0 ceiling, 1080p/1440p latency |
| `test_vaapi_decode` | Linux (exit 77 if no VA decoder) | Decodes `tests/fixtures/halo_vaapi.{h264,hevc}` and ffmpeg streams to CPU NV12 and DRM PRIME dmabuf; checks dimensions, frame counters, pts, PSNR |
| `test_text_quality` | Linux / Windows (exit 77 if no HW encoder or ffmpeg) | 1080p 20 Mbit/s desktop text rewrite scenarios with/without damage hints; checks sharpness (45 dB target), bitrate compliance, and VA-API >= 32 dB / +10 dB gain after window open |
| `test_mf` | Windows | Decodes `tests/fixtures/halo_vaapi.{h264,hevc}` (always) and ffmpeg H.264/HEVC/AV1 dynamic-resolution streams (when ffmpeg present) in HW/SW and D3D11 output; checks PSNR, pts, lost sync, garbage resilience, 1080p decode time |
| `test_mf_encode` | Windows (exit 77 if no HW MFT) | Encodes test patterns across available MF hardware codecs (keyframes, reconfigure, HDR10 where supported) and verifies decoded quality |
