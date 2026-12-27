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

// Share of the new colour per frame. `smoothing` is what stays after 1/60 s, so the slider feels the same at 24, 30,
// 50 and 60 frames per second (at 60 it is exactly 1 - smoothing, as before).
inline float smooth_alpha(float smoothing, uint32_t dt_us) {
  if (smoothing <= 0.0f)
    return 1.0f;
  return 1.0f - powf(smoothing, (float) dt_us / 16667.0f);
}

// Scene cut: the section colours jumped, measured against how bright they are. sens 0 = off, 10 = most sensitive.
inline bool is_scene_cut(const float *prev, const float *now, size_t sections, float sens) {
  if (sens <= 0.0f || sections == 0)
    return false;
  float diff = 0.0f, a = 0.0f, b = 0.0f;
  for (size_t s = 0; s < sections; s++) {
    float d = 0.0f, ma = 0.0f, mb = 0.0f;
    for (size_t c = s * 3; c < s * 3 + 3; c++) {
      const float x = fabsf(now[c] - prev[c]);
      d = x > d ? x : d;
      ma = prev[c] > ma ? prev[c] : ma;
      mb = now[c] > mb ? now[c] : mb;
    }
    diff += d;
    a += ma;
    b += mb;
  }
  const float n = (float) sections;
  return diff > 6.0f * n && diff > (0.8f - 0.065f * sens) * ((a > b ? a : b) + 16.0f * n);
}

// Sections along the top edge for a 16:9 TV: the strip has 10 cm between its sections and its length is fixed, so a
// bigger TV takes more sections at the top and leaves fewer at the sides. Always leaves equal sides.
inline uint8_t top_sections_for(float inches, uint8_t total) {
  if (total < 3)
    return total;
  int top = 2 * (int) (inches * 0.8716f * 2.54f / 10.0f / 2.0f + 0.5f);
  if ((total - top) & 1)
    top++;
  const int most = total - 2;
  if (top > most)
    top = most;
  if (top < 1)
    top = (total & 1) ? 1 : 2;
  return (uint8_t) top;
}

}  // namespace esphome::syncbox
