#pragma once
// The backends the factory (factory.cpp) knows, and the one shape each one
// has. Raw is built in everywhere; an optional backend is compiled in behind
// its BROVIDEO_HAVE_* definition and declares itself here. Adding a backend
// (VA-API decode, Vulkan Video, VideoToolbox) is: its sources, its
// BROVIDEO_HAVE_* in CMakeLists.txt, one entry below, and one line in
// factory.cpp's list. Nothing else changes.

#include "brovideo/decoder.h"
#include "brovideo/encoder.h"

#include <memory>
#include <string>
#include <vector>

namespace brovideo::detail {

// What a backend can do of one codec in one direction. Both empty: it does
// not implement it.
struct ProbeResult {
    std::vector<Capability> caps;  // best first
    std::string missing;           // why it cannot be done here, where it is implemented
};

struct BackendOps {
    Backend backend = Backend::Raw;
    // What the backend can do of this codec and direction on this machine,
    // and nothing else (a driver's session takes up to a second to open).
    // Called once per process for each by the factory, which keeps the result.
    ProbeResult (*probe)(Codec, Direction) = nullptr;
    // Makes an encoder / decoder for one of the capabilities the probe
    // reported (null for a backend that does not encode / decode).
    std::unique_ptr<Encoder> (*create_encoder)(const EncoderConfig&, const Capability&, std::string* err) = nullptr;
    std::unique_ptr<Decoder> (*create_decoder)(const DecoderConfig&, const Capability&, std::string* err) = nullptr;
};

const BackendOps& raw_backend();
#if defined(BROVIDEO_HAVE_VAAPI)
const BackendOps& vaapi_backend();  // src/vaapi: encode
#endif
#if defined(BROVIDEO_HAVE_MF)
const BackendOps& mf_backend();  // src/mf: decode
#endif
#if defined(BROVIDEO_HAVE_VT)
const BackendOps& vt_backend();  // src/vt: encode + decode (macOS VideoToolbox)
#endif

}  // namespace brovideo::detail
