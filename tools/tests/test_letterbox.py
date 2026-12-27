"""Black bar detection of the ESP32 (lbox_update() straight out of capture.c) with subtitles, on this computer.
    pip install ziglang && python tools/tests/test_letterbox.py"""
import os
import re
import subprocess
import sys
import tempfile

here = os.path.dirname(os.path.abspath(__file__))
src = open(os.path.join(here, "..", "..", "esp32", "main", "capture.c"), encoding="utf-8").read()
body = re.search(r"#define LBOX_ONE_SIDE_US.*?\n}\n", src, re.S).group(0)
TEST = r"""
#include <cstdint>
#include <cstdio>
#include <cstring>
#define PLAN_MAX 1300
#define ESP_LOGI(...)
static int64_t now_us = 1000000;
static int64_t esp_timer_get_time() { return now_us; }
static uint32_t s_lb_vstart = 40, s_lb_vlines = 1080, s_lb_code = 12, s_lb_top = 40, s_lb_bot = 1119;
static bool s_blk_mode = true;
static uint8_t s_blk_k[PLAN_MAX];
static uint16_t s_ln_max[PLAN_MAX];
static struct { int lbox = 1; } g_params;
static void lbox_map_rows(uint32_t a, uint32_t b) { s_lb_top = a; s_lb_bot = b; }
%s
static int bad = 0;
#define CHECK(c) do { if (!(c)) { printf("FAILED line %%d: %%s (picture %%u..%%u)\n", __LINE__, #c, s_lb_top, s_lb_bot); bad++; } } while (0)
static void play(float s, int top, int bot, bool sub_low, bool sub_high) {
  for (int i = 0; i < (int) (s * 60); i++) {
    memset(s_ln_max, 0, sizeof(s_ln_max));
    for (int l = top; l <= bot; l++) s_ln_max[l] = 100;
    if (sub_low) for (int l = 1030; l < 1070; l++) s_ln_max[l] = 200;
    if (sub_high) for (int l = 70; l < 110; l++) s_ln_max[l] = 200;
    lbox_update();
    now_us += 16667;
  }
}
int main() {
  play(2, 180, 980, false, false);
  CHECK(s_lb_top > 178 && s_lb_top < 184 && s_lb_bot > 976 && s_lb_bot < 982);
  const uint32_t t = s_lb_top, b = s_lb_bot;
  for (int i = 0; i < 20; i++) { play(4, 180, 980, true, false); CHECK(s_lb_top == t && s_lb_bot == b); play(0.3f, 180, 980, false, false); }
  play(4, 180, 980, false, true);
  CHECK(s_lb_top == t && s_lb_bot == b);
  play(0.05f, 40, 1119, false, false);          // full picture: both bars light up, at once
  CHECK(s_lb_top == 40 && s_lb_bot == 1119);
  play(3, 180, 980, false, false);
  play(9, 180, 1119, false, false);             // only the bottom stays lit: a real picture after 10 s
  CHECK(s_lb_bot == b);
  play(2, 180, 1119, false, false);
  CHECK(s_lb_bot > 1115);
  printf(bad ? "%%d FAILED\n" : "all good\n", bad);
  return bad != 0;
}
""" % body
with tempfile.TemporaryDirectory() as tmp:
    cpp, exe = os.path.join(tmp, "t.cpp"), os.path.join(tmp, "t.exe")
    open(cpp, "w", encoding="utf-8").write(TEST)
    cxx = [os.environ["CXX"]] if "CXX" in os.environ else [sys.executable, "-m", "ziglang", "c++"]
    subprocess.run(cxx + ["-std=c++20", "-Wno-everything", cpp, "-o", exe], check=True)
    sys.exit(subprocess.run([exe]).returncode)
