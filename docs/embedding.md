# Embedding brovideo

`brovideo` provides both a C++20 API (`include/brovideo/brovideo.h`) and a pure-C11 API (`include/brovideo/brovideo_c.h`) over native OS codecs only (VideoToolbox on macOS, Media Foundation on Windows, VA-API on Linux, plus the built-in Raw CPU codec everywhere).

## Installing

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBROVIDEO_BUILD_TESTS=OFF
cmake --build build -j 4
cmake --install build --prefix /opt/brovideo
```

CMake options:
- `BROVIDEO_BUILD_TESTS` (default `ON` when top-level): build the test executables.
- `BROVIDEO_BUILD_SHARED` (default `OFF`): also build a shared library (`brovideo::shared`).
- `BROVIDEO_INSTALL` (default `ON` when top-level): install headers, libraries, `brovideoConfig.cmake`, and `brovideo.pc`.
- `BROVIDEO_WITH_VAAPI` / `BROVIDEO_WITH_MF` / `BROVIDEO_WITH_VT`: platform backend toggles.

## Consuming via CMake (`find_package`)

### C11 / FFI Consumers

```cmake
find_package(brovideo CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE brovideo::brovideo) # or brovideo::shared
```

Include `"brovideo/brovideo_c.h"` from C11, C++, Rust `bindgen`, Zig `@cImport`, Go `cgo`, etc.

### C++20 Consumers

```cmake
find_package(brovideo CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE brovideo::brovideo)
target_compile_features(my_app PRIVATE cxx_std_20)
```

Include `<brovideo/brovideo.h>`.

## Consuming via `pkg-config`

`brovideo.pc` uses relocatable `${pcfiledir}` paths:

```bash
cc -std=c11 main.c $(PKG_CONFIG_PATH=/opt/brovideo/lib/pkgconfig pkg-config --cflags --libs --static brovideo) -o app
```

## Standalone Examples

- [examples/c_roundtrip](../examples/c_roundtrip/) — pure-C11 encode + decode round-trip
- [examples/cpp_roundtrip](../examples/cpp_roundtrip/) — C++20 encode + decode round-trip
