# The Raw Codec

`Codec::Raw` (value `0`) carries RGBA8 pixels, run-length coded, with XOR-delta predicted frames between keyframes so keyframe and sync handling behave like a real video codec. It is built in on every platform and runs on the CPU for testing and fallback (not intended for production video streaming).

## Packet Format

One packet encodes one picture:

```
packet := u8 kind                 -- 0 intra (keyframe), 1 delta (predicted)
          varint width, varint height
          token*                  -- until width * height pixels are covered
token  := varint t                -- n = (t >> 1) + 1 pixels
          t & 1 = 1: u8[4] pixel  -- that pixel repeated n times
          t & 1 = 0: u8[4 * n]    -- n literal pixels
```

- `varint` is unsigned LEB128.
- Each pixel is 4 bytes in `R, G, B, A` order (the encoder swizzles `BGRA8` input to `RGBA8`).
- In a delta packet, each pixel is XORed with the same pixel from the previous picture so unchanged areas become runs of zero.

## Validation & Error Handling

A packet is rejected as malformed if any of the following hold:
- `kind` is neither `0` nor `1`.
- `width` or `height` is `0` or exceeds `16384`.
- `width * height` exceeds `8192 * 8192` pixels.
- A delta packet arrives without a previous reference picture of the same dimensions (lost sync).
- A token runs past `width * height`, the packet is truncated, or trailing bytes remain after the picture.

After any decode error, the decoder drops its reference picture so only a keyframe can decode next.

## Encoder & Decoder Rules

- **Encoder**: accepts CPU frames only (`PixelFormat::RGBA8` or `PixelFormat::BGRA8`), matching the configured width and height (no scaling), with `cpu_stride == 0` or `cpu_stride >= width * 4`. Produces a keyframe on the first frame, after `reconfigure()` or a failure, or when forced/requested. Supports `encode_repeat()`.
- **Decoder**: outputs `PixelFormat::RGBA8` in `PictureMemory::Cpu` with `stride = width * 4`.
