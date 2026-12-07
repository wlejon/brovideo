# brovideo

Hardware video encode and decode as a dependency-free C++20 library using only
native OS APIs: VA-API on Linux, Media Foundation on Windows, and VideoToolbox
on macOS (no ffmpeg, no GPL). Frames (dmabuf + acquire fence, or CPU RGBA/BGRA)
encode to H.264 / HEVC / AV1; packets decode to CPU NV12, DRM PRIME dmabuf, or
D3D11 textures.

Part of the **[bro ecosystem](https://github.com/wlejon/bro/blob/main/docs/ecosystem.md)**
as the codec layer for `broremote` and `bro`'s `VideoEncoder` (AV1), as well as
future `<video>` and screen recording in `bro`. Consumers keep their own codec,
keyframe, and scheduling policy.

## Status

| Part | State |
|------|-------|
| Core API: codecs, capability probe, Encoder (keyframe, reconfigure), Decoder (pts, CPU/GPU) | done |
| Raw codec (CPU RGBA, run-length + XOR-delta), everywhere | done |
| VA-API encoder (Linux): H.264, HEVC, AV1; dmabuf or CPU input | done, tested on radeonsi (VCN 4) |
| VA-API decoder (Linux): H.264, HEVC, AV1; CPU NV12 or DRM PRIME dmabuf output | done, tested on radeonsi (VCN 4) |
| Media Foundation encoder (Windows): H.264, HEVC, AV1; hardware MFT (D3D11); HDR10 (P010 BT.2020 PQ for HEVC/AV1) | done, tested on an RTX 4090 |
| Media Foundation decoder (Windows): H.264, HEVC, AV1; D3D11 or software | done, tested on an RTX 4090 |
| VideoToolbox encoder & decoder (macOS): H.264, HEVC; hardware or software (`BROVIDEO_WITH_VT`) | done |
| Vulkan Video | not yet (backend slot present) |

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
# Linux (needs libva, libva-drm, libdrm; brodmabuf is fetched automatically)
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build
```

```powershell
# Windows (Visual Studio 2022)
cmake -B build
cmake --build build --config Release
ctest --test-dir build -C Release
```

- **Options**: `BROVIDEO_BUILD_TESTS` (on top-level), `BROVIDEO_WITH_VAAPI`
  (Linux, on when `libva` is found), `BROVIDEO_WITH_MF` (Windows, on),
  `BROVIDEO_WITH_VT` (macOS, on), `BROVIDEO_BUILD_SHARED` (off),
  `BROVIDEO_INSTALL` (on top-level).
- **Dependencies**: [brodmabuf](https://github.com/wlejon/brodmabuf) is
  resolved via `bro_dependency()` (`cmake/bro_deps.cmake`): existing target,
  `../brodmabuf`, or fetched from `main`
  (`-DFETCHCONTENT_SOURCE_DIR_BRODMABUF=<path>` overrides).
- **Testing & env**: Tests use `ffmpeg` on `PATH` as an oracle (never linked).
  Env vars: `BROVIDEO_HARDWARE=0` (software decode),
  `BROVIDEO_VAAPI_DEVICE=/dev/dri/renderD129`, `BROVIDEO_VAAPI_DEBUG=1`.

## Embedding & Packaging

Exposes C++20 (`brovideo/brovideo.h`) and pure-C11 (`brovideo/brovideo_c.h`)
APIs, CMake config (`find_package(brovideo CONFIG REQUIRED)`), and relocatable
`pkg-config` (`brovideo.pc`):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4
cmake --install build --prefix /opt/brovideo
```

## Documentation

- [Design & Backends](docs/design.md) — API contract, backends, and driver workarounds.
- [Raw Codec Format](docs/raw.md) — wire packet format for the built-in Raw codec.
- [Embedding & Packaging](docs/embedding.md) — CMake, `pkg-config`, and [examples/](examples/).

## License

[MIT](LICENSE)
