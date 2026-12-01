# brovideo

Hardware video encode and decode as a dependency-free C++20 library: frames
(a dmabuf with its acquire fence, or CPU RGBA/BGRA) in, H.264 / HEVC / AV1
packets out; packets in, pictures (CPU NV12, exported DRM PRIME dmabuf, or a
D3D11 texture) out. Codecs are reached only through the platform's own APIs:
VA-API on Linux, Media Foundation on Windows, VideoToolbox on macOS. No ffmpeg, no GPL.

In the [bro ecosystem](https://github.com/wlejon/bro/blob/main/docs/ecosystem.md)
brovideo is the codec layer of broremote (remote desktop), and is meant for
bro's `<video>`, `VideoEncoder` and screen recording later. It knows nothing
about where the video goes: consumers keep their own policy (which codec,
when to ask for a keyframe, when to encode).

[docs/design.md](docs/design.md) is the design, the API contract, the
backends and their driver workarounds; [docs/raw.md](docs/raw.md) is the Raw
codec's packet format.

## Status

| Part | State |
|------|-------|
| API: codecs, capability probe, Encoder (keyframe request, reconfigure), Decoder (pts, CPU or GPU pictures) | done |
| Raw codec (CPU RGBA, run-length + XOR-delta), everywhere | done |
| VA-API encoder (Linux): H.264, HEVC, AV1; dmabuf or CPU input | done, tested on radeonsi (VCN 4) |
| VA-API decoder (Linux): H.264, HEVC, AV1; CPU NV12 or DRM PRIME dmabuf output | done, tested on radeonsi (VCN 4) |
| Media Foundation encoder (Windows): H.264, HEVC, AV1; hardware MFT (D3D11); HDR10 (10-bit BT.2020 PQ from P010 frames) for HEVC and AV1 | done, tested on an RTX 4090 |
| Media Foundation decoder (Windows): H.264, HEVC, AV1; D3D11 or software | done, tested on an RTX 4090 |
| VideoToolbox encoder & decoder (macOS): H.264, HEVC; hardware or software (`BROVIDEO_WITH_VT`) | done |
| Vulkan Video | not yet (the backend slot is there) |

```cpp
#include <brovideo/brovideo.h>

brovideo::EncoderConfig ec;
ec.codec = brovideo::Codec::HEVC;
ec.width = 1920;
ec.height = 1080;
std::string err;
auto enc = brovideo::create_encoder(ec, &err);          // null with err when nothing here can
brovideo::Packet pkt;
enc->encode(frame, /*force_keyframe=*/false, [&] { /* frame memory free */ }, pkt, &err);

auto dec = brovideo::create_decoder({brovideo::Codec::HEVC}, &err);
brovideo::Picture pic;
dec->decode(pkt.data, pkt.pts_ns, pic, &err);           // pic.ready: NV12 in pic.data
```

## Building

Windows (Visual Studio 2022; one build dir, the config picked at build time):
```bash
cmake -B build
cmake --build build --config Release
ctest --test-dir build -C Release
```

Linux (needs libva, libva-drm and libdrm for the VA-API encoder; it also uses
[brodmabuf](https://github.com/wlejon/brodmabuf), fetched at configure):
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build
```

Options: `BROVIDEO_BUILD_TESTS` (on), `BROVIDEO_WITH_VAAPI` (on on Linux when
libva is found), `BROVIDEO_WITH_MF` (on on Windows), `BROVIDEO_WITH_VT` (on on macOS). A plain `git clone` is
enough: brodmabuf is a `bro_dependency()` pin in `CMakeLists.txt`
(`cmake/bro_deps.cmake`), resolved as an existing `brodmabuf` target, then a
working tree at `../brodmabuf`, then the head of its main branch, fetched at configure
(override with `-DFETCHCONTENT_SOURCE_DIR_BRODMABUF=<path>`).

Tests use ffmpeg as an oracle when it is on PATH (never linked).
Environment: `BROVIDEO_HARDWARE=0` decodes in software,
`BROVIDEO_VAAPI_DEVICE=/dev/dri/renderD129` picks the VA-API node,
`BROVIDEO_VAAPI_DEBUG=1` logs the VA-API backend.

## Embedding & Packaging

`brovideo` exposes both a C++20 API (`brovideo/brovideo.h`) and a pure-C11 API (`brovideo/brovideo_c.h`), and installs CMake config files (`find_package(brovideo CONFIG REQUIRED)`), a relocatable `pkg-config` file (`brovideo.pc`), and an optional shared library (`-DBROVIDEO_BUILD_SHARED=ON`):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4
cmake --install build --prefix /opt/brovideo
```

See [`docs/embedding.md`](docs/embedding.md) and [`examples/`](examples/).

MIT licensed.
