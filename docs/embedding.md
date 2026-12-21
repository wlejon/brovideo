# Embedding brovideo

`brovideo` provides a C++20 API (`include/brovideo/brovideo.h`) and a pure-C11 API (`include/brovideo/brovideo_c.h`) over native OS codecs (VideoToolbox on macOS, Media Foundation on Windows, VA-API on Linux, plus the built-in Raw CPU codec everywhere).

## Installing

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBROVIDEO_BUILD_TESTS=OFF
cmake --build build --parallel 4
cmake --install build --prefix /opt/brovideo
```

| Option | Default | Description |
|---|---|---|
| `BROVIDEO_BUILD_TESTS` | `ON` (top-level) | Build the test executables |
| `BROVIDEO_BUILD_SHARED` | `OFF` | Also build the shared library (`brovideo::shared`) |
| `BROVIDEO_INSTALL` | `ON` (top-level) | Install headers, libraries, `brovideoConfig.cmake`, and `brovideo.pc` |
| `BROVIDEO_WITH_VAAPI` | Auto (Linux) | Enable VA-API backend |
| `BROVIDEO_WITH_MF` | `ON` (Windows) | Enable Media Foundation backend |
| `BROVIDEO_WITH_VT` | `ON` (macOS) | Enable VideoToolbox backend |

## Consuming via CMake (`find_package`)

### C11 / FFI Consumers

```cmake
find_package(brovideo CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE brovideo::brovideo) # or brovideo::shared
```

Include `"brovideo/brovideo_c.h"` from C11, C++, Rust `bindgen`, Zig `@cImport`, Go `cgo`, or similar FFI tools.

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

- [examples/c_roundtrip](../examples/c_roundtrip/): pure-C11 encode and decode round-trip.
- [examples/cpp_roundtrip](../examples/cpp_roundtrip/): C++20 encode and decode round-trip.
