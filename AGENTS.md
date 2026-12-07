# brovideo — Agent Guide

## Role & API Surface
- **Role**: Native-OS hardware video encode/decode library in C++20 (plus pure-C11 ABI `<brovideo/brovideo_c.h>`): Linux VA-API (H.264/HEVC/AV1), Windows Media Foundation (H.264/HEVC/AV1 + HDR10 P010), macOS VideoToolbox (H.264/HEVC), and portable Raw codec everywhere. Zero ffmpeg/GPL dependencies.
- **Namespace**: `brovideo` (C++20 umbrella `<brovideo/brovideo.h>`, C11 `<brovideo/brovideo_c.h>`).
- **JS API status**: C++/C11-only — no `<name>_api` target or Bronze bindings.
- **Consumers**: `broremote` and `bro` (`VideoEncoder` for AV1).

## Build & Test
```bash
# Linux / macOS (Ninja)
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure

# Windows (MSVC / Visual Studio 2022)
cmake -B build
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release --output-on-failure
```
- Portable tests (`test_raw`, `test_c_api`, plus compile-checked `brovideo_c_headers_check`) run everywhere; hardware tests (`test_vaapi`, `test_vaapi_decode`, `test_mf`, `test_mf_encode`, `test_text_quality`) exit `77` (skipped) when hardware codecs or `ffmpeg` oracle are absent.
- Runtime env vars: `BROVIDEO_HARDWARE=0`, `BROVIDEO_VAAPI_DEVICE=/dev/dri/renderD*`, `BROVIDEO_VAAPI_DEBUG=1`, `BROVIDEO_TEST_CODEC`.

## CMake Targets & Options
- **Targets**: `brovideo` (alias `brovideo::brovideo`, static library) and optional `brovideo_shared` (alias `brovideo::shared`, when `BROVIDEO_BUILD_SHARED=ON`).
- **Options**:
  - `BROVIDEO_BUILD_TESTS` (`ON` top-level / `OFF` embedded) — build ctest suite.
  - `BROVIDEO_BUILD_SHARED` (`OFF`) — build `brovideo_shared` exposing the C11 API.
  - `BROVIDEO_INSTALL` (`ON` top-level / `OFF` embedded) — install CMake config + `brovideo.pc`.
  - `BROVIDEO_WITH_VAAPI` (Linux, auto `ON` when `libva`, `libva-drm`, `libdrm` found).
  - `BROVIDEO_WITH_MF` (Windows, `ON`).
  - `BROVIDEO_WITH_VT` (macOS, `ON`).

## Dependencies
- Linux (`BROVIDEO_WITH_VAAPI=ON`): resolves `brodmabuf` (`GITHUB wlejon/brodmabuf`) via `find_package(brodmabuf)` or `cmake/bro_deps.cmake` (existing target → sibling `../brodmabuf` → GitHub `main` head; no git submodules or commit pins); system `libva`, `libva-drm`, `libdrm` (plus `libgbm`, `Vulkan` for `brodmabuf`).
- Windows: `mfplat`, `mfuuid`, `d3d11`, `dxgi`, `ole32`, `oleaut32`.
- macOS: `VideoToolbox`, `CoreMedia`, `CoreVideo`, `CoreFoundation`.

## Directory Map
- `include/brovideo/` — C++20 headers (`brovideo.h`, `codec.h`, `frame.h`, `encoder.h`, `decoder.h`, `bitstream.h`) and pure-C11 `brovideo_c.h`.
- `src/` — `factory.cpp`, `bitstream.cpp`, `damage.*`, `brovideo_c.cpp`, `raw/`, `vaapi/`, `mf/`, `vt/`.
- `tests/` — unit/API/hardware tests and recorded VA-API fixtures (`tests/fixtures/`).
- `examples/` — `c_roundtrip/` and `cpp_roundtrip/`.
- `docs/` — `design.md`, `embedding.md`, `raw.md`.

## Invariants
- Keep every source and documentation file strictly under 1,000 lines; decompose oversized files.
- Edit sibling dependencies in `../brodmabuf`, never inside a build tree's `_deps/<name>-src`.
- Never link ffmpeg or GPL codecs; `ffmpeg` is strictly a test-time CLI oracle on `PATH`.
- Keep `<brovideo/brovideo_c.h>` valid strict C11 (`-std=c11 -Wall -Wextra -Werror`).
- Preserve the `Encoder::encode()` contract: call `release` exactly once on every path (including failure), produce I/P low-latency streams with in-band parameter sets, and probe capabilities honestly.
