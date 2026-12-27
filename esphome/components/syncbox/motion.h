#pragma once
// Pure calculations of the video path, without ESPHome or the SDK, so tools/tests can run them on a PC.

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace esphome::syncbox {

// One strip write with temporal dithering. in: 1/256 of a level (0..65280), err: carried error in 1/4 of a level,
// br: brightness * 65536 (at most 65536). fine = the frame goes out twice, evenly spaced: steps of 1/4 level, else 1/2.
inline void dither_frame(const uint16_t *in, int8_t *err, uint8_t *out, size_t n, uint32_t br, bool fine) {
  for (size_t i = 0; i < n; i++) {
    const uint32_t p = (uint32_t) in[i] * br;  // 1/2^24 of a level; 65280 * 65536 still fits
    const int32_t v = fine ? (int32_t) ((p + (1u << 21)) >> 22) : (int32_t) (((p + (1u << 22)) >> 23) << 1);
    const int32_t acc = v + err[i];
    int32_t o = (acc + 2) >> 2;
    o = o < 0 ? 0 : (o > 255 ? 255 : o);
    err[i] = (int8_t) (acc - o * 4);
    out[i] = (uint8_t) o;
  }
}

}  // namespace esphome::syncbox
