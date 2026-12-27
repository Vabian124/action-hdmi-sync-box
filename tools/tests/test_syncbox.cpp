// Runs the real syncbox.cpp on a PC (see run_host_tests.py). A frame is 48 x 27 cells as the ESP32 sends it.
#define protected public
#define private public
#include "syncbox.cpp"

using namespace esphome;
using namespace esphome::syncbox;

int bk_spi_slave_dma_init(UINT32, UINT32) { return 0; }
int bk_spi_slave_dma_xfer(struct spi_message *) { return 0; }

static int g_failed = 0;
#define CHECK(c) do { if (!(c)) { printf("  FAILED line %d: %s\n", __LINE__, #c); g_failed++; } } while (0)

struct Rig {
  SyncBox box;
  SyncBoxLight strip;
  light::LightState state;
  GPIOPin pin;
  uint32_t fed = 0;
  Rig() {
    g_strip.clear(); g_power.clear(); g_timers.clear(); g_udp_out.clear(); g_udp_out_us.clear(); g_udp_in.clear();
    g_power_now = true;
    box.set_enable_pin(&pin);
    box.set_sides(8, 12, 8, 0);
    box.set_start_corner(3);
    box.set_clockwise(false);
    box.set_frame_size(4416);
    box.set_grid(48, 27);
    box.set_depth(2);
    box.set_smoothing(0.2f);
    box.set_saturation(1.0f);
    box.set_light(&strip);
    strip.set_parent(&box);
    box.set_udp_raw(19446);
  }
  // boot as ESPHome does: all setups, slow Wi-Fi, only then the first loop
  void boot(bool on, bool video) {
    box.setup();
    strip.setup();
    strip.setup_state(&state);
    if (on && video) { strip.effect_active_ = true; box.set_mode(MODE_VIDEO); }
    state.current_values.on = on;
    strip.update_state(&state);
    state.next_write = true;
    g_us += 1500000;
  }
  void frame(uint8_t lr, uint8_t lg, uint8_t lb, uint8_t rr, uint8_t rg, uint8_t rb) {
    uint8_t *f = box.frame_buf_;
    memset(f, 0, 4416);
    const uint8_t h[16] = {'S', 'B', 'G', '2', 48, 27, (uint8_t) ~48, (uint8_t) ~27, 0, 0, 0, 1, 0x5A, 0xA5, 0xC3, 0x3C};
    memcpy(f, h, 16);
    uint32_t sum = 0;
    for (int i = 0; i < 48 * 27; i++) {
      const bool left = i % 48 < 24;
      uint8_t *p = f + 16 + i * 3;
      p[0] = left ? lr : rr; p[1] = left ? lg : rg; p[2] = left ? lb : rb;
      sum += p[0] + p[1] + p[2];
    }
    f[9] = sum; f[10] = sum >> 8;
    box.frame_ready_ = true;
    box.frames_total_++;
  }
  void grey(uint8_t v) { frame(v, v, v, v, v, v); }
  void run(uint32_t ms) {  // main loop once a millisecond
    const uint64_t end = g_us + ms * 1000ull;
    while (g_us < end) {
      const uint64_t t = g_us;
      for (auto it = g_timers.begin(); it != g_timers.end();)
        if (it->second.at <= g_us) { auto f = it->second.f; it = g_timers.erase(it); f(); } else ++it;
      box.loop();
      if (state.next_write) { state.next_write = false; strip.write_state(&state); }
      if (g_us < t + 1000) g_us = t + 1000;
    }
  }
  void video(uint32_t frames, uint32_t every_ms, std::function<void(uint32_t)> draw) {
    for (uint32_t i = 0; i < frames; i++) { draw(i); run(every_ms); }
  }
};
static int peak(const Write &w) { return *std::max_element(w.rgb.begin(), w.rgb.end()); }
static Color at(const Write &w, int i) { return Color(w.rgb[i * 3], w.rgb[i * 3 + 1], w.rgb[i * 3 + 2]); }

static void test_boot() {
  printf("start-up: strip unpowered until its first black frame\n");
  Rig r;
  const uint64_t t0 = g_us;
  r.boot(true, true);
  for (auto &p : g_power) CHECK(!p.second);
  CHECK(!g_power_now);
  r.run(100);
  CHECK(g_power_now);
  CHECK(g_strip.size() >= 2);
  uint64_t on = 0;
  for (auto &p : g_power) if (p.second) { on = p.first; break; }
  printf("  power on %.1f s after start, first data %.1f ms later\n", (on - t0) / 1e6, (g_strip[0].us - on) / 1e3);
  CHECK(g_strip[0].us - on <= 2100);
  for (auto &w : g_strip) CHECK(peak(w) == 0);
  r.box.on_shutdown();
  CHECK(!g_power_now);

  Rig off;
  off.boot(false, false);
  off.run(3000);
  for (auto &p : g_power) CHECK(!p.second);

  Rig lamp;  // plain colour restored: comes up, after black
  lamp.boot(true, false);
  lamp.run(100);
  CHECK(peak(g_strip[0]) == 0 && peak(g_strip[1]) == 0 && peak(g_strip.back()) == 255);
}

static void test_gap() {
  printf("a gap in the video does not make the strip blink\n");
  for (uint32_t gap : {40, 50, 60, 100, 300}) {
    Rig r;
    r.boot(true, true);
    r.video(120, 16, [&](uint32_t) { r.grey(200); });
    const size_t from = g_strip.size();
    r.run(gap);
    r.video(60, 16, [&](uint32_t) { r.grey(200); });
    int low = 255, high = 0;
    for (size_t i = from; i < g_strip.size(); i++) { low = std::min(low, peak(g_strip[i])); high = std::max(high, peak(g_strip[i])); }
    printf("  %3u ms: strip stays between %d and %d\n", gap, low, high);
    CHECK(high - low <= 1);
  }
}

static void test_fade_and_satellite() {
  printf("signal lost: fade to black, smoothed lamp follows all the way\n");
  Rig r;
  r.box.add_satellite("lamp", "10.0.0.1", 1, SAT_AVERAGE, 1, 1.0f, 30, 500, 1.0f);
  r.box.add_satellite("sides", "10.0.0.2", 11, SAT_SIDES, 1, 1.0f, 20, 0, 1.0f);
  r.box.set_refresh_interval(0);
  r.boot(true, true);
  r.video(240, 16, [&](uint32_t) { r.frame(200, 0, 0, 0, 0, 200); });
  // "sides" packet: left red, right blue; sequence numbers without holes
  int last = -1;
  size_t n = 0;
  for (auto &p : g_udp_out) if (p[114] == 11) {
    CHECK(p.size() == 126 + 12);
    CHECK(last < 0 || p[111] == (uint8_t) (last + 1));
    last = p[111];
    n++;
  }
  auto last_of = [](uint8_t uni) { for (size_t i = g_udp_out.size(); i-- > 0;) if (g_udp_out[i][114] == uni) return g_udp_out[i]; return std::vector<uint8_t>(200); };
  const auto s = last_of(11);
  printf("  left #%02X%02X%02X right #%02X%02X%02X, %zu packets in 3.8 s\n", s[126], s[127], s[128], s[132], s[133], s[134], n);
  CHECK(s[126] > 190 && s[128] == 0 && s[132] == 0 && s[134] > 190);
  const size_t from = g_strip.size(), pk = g_udp_out.size();
  r.run(6000);
  int prev = 255, steps = 0;
  uint64_t first_drop = 0, black = 0;
  for (size_t i = from; i < g_strip.size(); i++) {
    const int p = peak(g_strip[i]);
    CHECK(p <= prev + 1);
    if (p < prev - 1 && !first_drop) first_drop = g_strip[i].us;
    if (p < prev) steps++;
    if (p == 0 && !black) black = g_strip[i].us;
    prev = p;
  }
  printf("  fade took %.0f ms in %d steps\n", (black - first_drop) / 1e3, steps);
  CHECK(prev == 0 && steps > 10);
  CHECK(last_of(1)[126] <= 1 && last_of(1)[128] <= 1);
  CHECK(!r.box.sat_settling_);
  const size_t quiet = g_udp_out.size();
  r.run(2000);
  CHECK(g_udp_out.size() == quiet);  // settled: silence again
  CHECK(quiet > pk);
}

static void test_cut() {
  printf("scene cut at heavy smoothing\n");
  auto after = [](float sens) {
    Rig r;
    r.box.set_smoothing(0.9f);
    r.box.set_cut_sensitivity(sens);
    r.boot(true, true);
    r.video(240, 16, [&](uint32_t) { r.grey(40); });
    r.grey(220);
    r.run(4);
    return peak(g_strip.back());
  };
  const int with = after(5), without = after(0);
  printf("  first frame after the cut: %d with detection, %d without (new scene is 220)\n", with, without);
  CHECK(with >= 218 && without < 80);
  Rig r;  // a pan is not a cut
  r.box.set_smoothing(0.9f);
  r.boot(true, true);
  r.video(100, 16, [&](uint32_t) { r.grey(100); });
  r.grey(130);
  r.run(4);
  CHECK(peak(g_strip.back()) < 110);
}

static void test_network() {
  printf("network input takes over from HDMI and gives it back\n");
  Rig r;
  r.boot(true, true);
  r.video(120, 16, [&](uint32_t) { r.grey(100); });
  std::vector<uint8_t> p(84);
  for (int i = 0; i < 28; i++) p[i * 3 + 1] = (uint8_t) (i * 8);
  g_udp_in.push_back(std::vector<uint8_t>(50, 255));  // wrong size
  r.video(1, 16, [&](uint32_t) { r.grey(100); });
  CHECK(!r.box.is_network_input());
  r.video(60, 16, [&](uint32_t) { r.grey(100); g_udp_in.push_back(p); });
  CHECK(r.box.is_network_input());
  const Color c = at(g_strip.back(), 27);
  CHECK(c.r == 0 && abs(c.g - 216) <= 1 && at(g_strip.back(), 0).g == 0);
  r.video(100, 16, [&](uint32_t) { r.grey(100); });
  CHECK(!r.box.is_network_input() && abs(peak(g_strip.back()) - 100) <= 1);
  Rig off;  // also without any HDMI signal; afterwards black
  off.boot(true, true);
  off.video(60, 16, [&](uint32_t) { g_udp_in.push_back(p); });
  CHECK(peak(g_strip.back()) >= 215);
  off.run(3000);
  CHECK(peak(g_strip.back()) == 0);
}

static void test_layout() {
  printf("TV size and strip direction while running\n");
  for (int total : {28, 27, 40})
    for (int in = 20; in <= 120; in++) {
      const int t = top_sections_for((float) in, (uint8_t) total);
      CHECK(t >= 1 && t <= total - 2 && (total - t) % 2 == 0);
    }
  Rig r;
  r.boot(true, true);
  for (auto want : {std::pair<int, int>{43, 10}, {55, 12}, {65, 14}, {75, 16}}) {
    r.box.set_tv_size((float) want.first);
    printf("  %d inch: %d/%d/%d\n", want.first, r.box.sides_[0], r.box.sides_[1], r.box.sides_[2]);
    CHECK(r.box.sides_[1] == want.second && r.box.total_segments() == 28 && r.box.sides_[0] == r.box.sides_[2]);
  }
  r.box.set_tv_size(55);
  auto show = [&]() { r.video(120, 16, [&](uint32_t) { r.frame(200, 0, 0, 0, 0, 200); }); return g_strip.back(); };
  Write w = show();  // starts bottom right: first section blue, last red
  CHECK(at(w, 0).b > 190 && at(w, 27).r > 190);
  r.box.set_mirrored(true);
  w = show();
  CHECK(at(w, 0).r > 190 && at(w, 27).b > 190);
  r.box.set_mirrored(false);
  r.box.set_show_layout(true);
  w = show();
  CHECK(at(w, 0).r == 200 && at(w, 0).g == 200 && at(w, 1).b == 200 && at(w, 10).g == 200 && at(w, 27).r == 200 && at(w, 27).g == 0);
  r.box.set_show_layout(false);
  w = show();
  CHECK(at(w, 0).b > 190 && at(w, 0).r == 0);
}

static void test_dither() {
  printf("whole-number dithering against the old floating point version\n");
  uint32_t rnd = 1;
  int worst = 0;
  for (int k = 0; k < 20000; k++) {
    rnd = rnd * 1103515245u + 12345u;
    const uint16_t in = (uint16_t) ((rnd >> 8) % 65281);
    const float br = (float) ((rnd >> 4) & 255) / 255.0f, q = (k & 1) ? 4.0f : 2.0f;
    int8_t err = 0;
    float ferr = 0;
    int a = 0, b = 0;
    for (int i = 0; i < 8; i++) {
      uint8_t o;
      dither_frame(&in, &err, &o, 1, (uint32_t) (br * 65536.0f + 0.5f), k & 1);
      a += o;
      float v = floorf(in / 256.0f * br * q + 0.5f) / q, acc = v + ferr;
      int f = std::clamp((int) floorf(acc + 0.5f), 0, 255);
      ferr = acc - f;
      b += f;
    }
    worst = std::max(worst, abs(a - b));
  }
  printf("  largest difference over 8 writes: %d steps (1 step of 1/4 level = 2)\n", worst);
  CHECK(worst <= 4);
}

static void test_smoothing() {
  printf("smoothing feels the same at every frame rate\n");
  for (float s : {0.2f, 0.6f, 0.9f}) {
    float left[3];
    const int fps[3] = {24, 30, 60};
    for (int k = 0; k < 3; k++) {
      left[k] = 1;
      for (int i = 0; i < fps[k] / 2; i++) left[k] *= 1 - smooth_alpha(s, 1000000 / fps[k]);
    }
    CHECK(fabsf(left[0] - left[2]) < 0.003f && fabsf(left[1] - left[2]) < 0.003f);
    CHECK(fabsf(smooth_alpha(s, 16667) - (1 - s)) < 0.0001f);
  }
}

int main() {
  test_boot(); test_gap(); test_fade_and_satellite(); test_cut(); test_network(); test_layout(); test_dither(); test_smoothing();
  printf(g_failed ? "%d FAILED\n" : "all good\n", g_failed);
  return g_failed != 0;
}
