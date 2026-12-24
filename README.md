# brovideo

C++20 and pure-C11 hardware video encode/decode library built directly on native OS APIs: VA-API on Linux, Media Foundation on Windows, and VideoToolbox on macOS (no ffmpeg, no GPL). Frames (dmabuf + acquire fence, D3D11 texture, or CPU RGBA8/BGRA8/NV12/P010) encode to H.264, HEVC, or AV1; packets decode to CPU NV12, DRM PRIME dmabuf, or D3D11 textures.

Part of the [bro ecosystem](https://github.com/wlejon/bro/blob/main/docs/ecosystem.md), providing the codec layer for `broremote` and `bro`'s `VideoEncoder` (AV1). Consumers control codec selection, keyframe cadence, and scheduling.

## Status

| Component | State |
|---|---|
| Core API: codecs, capability probe, `Encoder` (keyframe, repeat, reconfigure), `Decoder` (pts, CPU/GPU) | Done |
| Raw codec (CPU RGBA8, run-length + XOR-delta), all platforms | Done |
| VA-API encoder (Linux): H.264, HEVC, AV1; dmabuf or CPU input | Done (tested on radeonsi VCN 4) |
| VA-API decoder (Linux): H.264, HEVC, AV1; CPU NV12 or DRM PRIME dmabuf output | Done (tested on radeonsi VCN 4) |
| Media Foundation encoder (Windows): H.264, HEVC, AV1; hardware MFT (D3D11), HDR10 P010 BT.2020 PQ (HEVC/AV1) | Done (tested on RTX 4090) |
| Media Foundation decoder (Windows): H.264, HEVC, AV1; D3D11 or software | Done (tested on RTX 4090) |
| VideoToolbox encoder & decoder (macOS): H.264, HEVC; hardware or software (`BROVIDEO_WITH_VT`) | Done |
| Cameras (Windows, Media Foundation): modes, controls, NV12 frames stamped with when they were taken | Done (tested on a virtual camera only) |
| Cameras (macOS, AVFoundation): modes, NV12 frames stamped with when they were taken; macOS lets no program set exposure, gain, focus or white balance by value | Done (modes read from a real camera; pictures not yet tested) |
| Cameras (Linux, V4L2): modes, controls, NV12 frames stamped with when they were taken; MJPEG through libjpeg-turbo | Done (tested on the kernel's virtual camera, vivid, and, for MJPEG and exposure, a simulated one; no real camera yet) |
| Vulkan Video | Not implemented (`Backend::VulkanVideo` reserved) |

## Quick Start

```cpp
#include <brovideo/brovideo.h>

brovideo::EncoderConfig ec;
ec.codec = brovideo::Codec::HEVC;
ec.width = 1920;
ec.height = 1080;
std::string err;
auto enc = brovideo::create_encoder(ec, &err);          // null with err when unsupported
brovideo::Packet pkt;
enc->encode(frame, /*force_keyframe=*/false, [&] { /* frame memory free */ }, pkt, &err);

auto dec = brovideo::create_decoder({brovideo::Codec::HEVC}, &err);
brovideo::Picture pic;
dec->decode(pkt.data, pkt.pts_ns, pic, &err);           // pic.ready: NV12 in pic.data
```

## Building

```bash
# Linux / macOS (Ninja)
# Linux needs libva, libva-drm, libdrm, and libjpeg-turbo for MJPEG cameras; brodmabuf is fetched automatically.
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

```powershell
# Windows (Visual Studio 2022)
cmake -B build
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release --output-on-failure
```

### CMake Options

| Option | Default | Description |
|---|---|---|
| `BROVIDEO_BUILD_TESTS` | `ON` (top-level) | Build the CTest suite |
| `BROVIDEO_BUILD_SHARED` | `OFF` | Build `brovideo_shared` (`brovideo::shared`) exposing the C11 API |
| `BROVIDEO_INSTALL` | `ON` (top-level) | Install headers, libraries, CMake config, and `brovideo.pc` |
| `BROVIDEO_WITH_VAAPI` | Auto on Linux | Build VA-API backend (enabled when `libva`, `libva-drm`, `libdrm` are found) |
| `BROVIDEO_WITH_MF` | `ON` on Windows | Build Media Foundation backend |
| `BROVIDEO_WITH_VT` | `ON` on macOS | Build VideoToolbox backend |

- **Dependencies**: On Linux with VA-API enabled, [brodmabuf](https://github.com/wlejon/brodmabuf) is resolved via `find_package(brodmabuf)` or `bro_dependency()` (`cmake/bro_deps.cmake`): existing target, `../brodmabuf`, or fetched from `main` (`-DFETCHCONTENT_SOURCE_DIR_BRODMABUF=<path>` overrides).
- **Testing & environment variables**: Hardware tests invoke `ffmpeg` on `PATH` as an external oracle (never linked) and exit `77` (skipped) when hardware codecs or `ffmpeg` are absent.
  - `BROVIDEO_HARDWARE=0`: treat `Hardware::Prefer` as `Hardware::Forbid` (software decode).
  - `BROVIDEO_VAAPI_DEVICE=/dev/dri/renderD129`: force VA-API render node.
  - `BROVIDEO_VAAPI_DEBUG=1`: log VA-API backend diagnostics.
  - `BROVIDEO_TEST_CODEC=h264|hevc|av1`: restrict hardware encode tests to one codec.

## Embedding & Packaging

Exposes C++20 (`brovideo/brovideo.h`) and pure-C11 (`brovideo/brovideo_c.h`) APIs, a CMake package (`find_package(brovideo CONFIG REQUIRED)`), and a relocatable `pkg-config` file (`brovideo.pc`):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
cmake --install build --prefix /opt/brovideo
```

## Documentation

- [Design & Backends](docs/design.md): API contract, backends, and driver workarounds.
- [Raw Codec Format](docs/raw.md): wire packet format for `Codec::Raw`.
- [Embedding & Packaging](docs/embedding.md): CMake, `pkg-config`, and [examples/](examples/).

## License

[MIT](LICENSE)
