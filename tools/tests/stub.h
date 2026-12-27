#pragma once
// The few parts of ESPHome, Arduino and the Beken SDK that syncbox.cpp uses, with a simulated clock, strip and network.
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <sys/types.h>
#include <vector>

inline uint64_t g_us = 5000000;
inline uint32_t micros() { return (uint32_t) g_us; }
inline uint32_t millis() { return (uint32_t) (g_us / 1000); }
inline void delayMicroseconds(uint32_t u) { g_us += u; }

typedef uint32_t UINT32;
typedef int OSStatus;
typedef void *beken_thread_t;
#define kNoErr 0
#define SPI_CPHA 1
#define SPI_CPOL 2
#define SERIAL_6N1 0
#define REG_READ(x) 0xFFFFFFFFu
struct spi_message { uint8_t *send_buf; uint32_t send_len; uint8_t *recv_buf; uint32_t recv_len; };
template<typename... A> int rtos_create_thread(A...) { return 0; }

struct sockaddr { int port; };
struct sockaddr_storage { int port; char ip[32]; };
typedef int socklen_t;
#define SOCK_DGRAM 2
#define IPPROTO_IP 0

// strip: what the serial line carried, with the state of the power pin
struct Write { uint64_t us; bool power; std::vector<uint8_t> rgb; };
inline std::vector<Write> g_strip;
inline std::vector<std::pair<uint64_t, bool>> g_power;
inline bool g_power_now = true;  // P24 floats low = powered, until the firmware drives it
struct SerialStub {
  void begin(uint32_t, int) {}
  void write(const uint8_t *d, size_t n) {
    Write w{g_us, g_power_now, {}};
    for (size_t i = 0; i + 24 <= n; i += 24) {
      uint8_t v[3] = {0, 0, 0};
      for (int c = 0; c < 3; c++)
        for (int b = 0; b < 8; b++)
          v[c] = (uint8_t) (v[c] << 1 | (d[i + c * 8 + b] == 0x20));
      w.rgb.insert(w.rgb.end(), {v[1], v[2], v[0]});  // wire order B, R, G
    }
    g_strip.push_back(w);
    g_us += 800;
  }
};
inline SerialStub Serial2;

inline std::vector<std::vector<uint8_t>> g_udp_out;
inline std::vector<uint64_t> g_udp_out_us;
inline std::vector<std::vector<uint8_t>> g_udp_in;

#define VERSION_CODE(a, b, c) ((a) << 16 | (b) << 8 | (c))
#define ESPHOME_VERSION_CODE VERSION_CODE(2026, 12, 2)
#define ESP_LOGI(t, ...) ((void) (t), (void) snprintf(nullptr, 0, __VA_ARGS__))
#define ESP_LOGW ESP_LOGI
#define ESP_LOGE ESP_LOGI
#define ESP_LOGCONFIG ESP_LOGI
#define LOG_PIN(a, b)
#define YESNO(b) ((b) ? "YES" : "NO")

namespace esphome {
using std::clamp;
struct Color {
  union { uint8_t r; uint8_t red; };
  union { uint8_t g; uint8_t green; };
  union { uint8_t b; uint8_t blue; };
  uint8_t w;
  constexpr Color() : r(0), g(0), b(0), w(0) {}
  constexpr Color(uint8_t r, uint8_t g, uint8_t b) : r(r), g(g), b(b), w(0) {}
  static const Color BLACK;
};
inline const Color Color::BLACK{};
namespace setup_priority { constexpr float BUS = 1000, HARDWARE = 800; }
struct GPIOPin {
  void setup() {}
  void digital_write(bool on) { g_power_now = on; g_power.emplace_back(g_us, on); }
};
struct Timer { uint64_t at; std::function<void()> f; };
inline std::map<std::string, Timer> g_timers;
struct Component {
  virtual ~Component() = default;
  virtual void setup() {}
  virtual void loop() {}
  virtual void on_shutdown() {}
  virtual void dump_config() {}
  virtual float get_setup_priority() const { return 0; }
  void set_timeout(const std::string &n, uint32_t ms, std::function<void()> f) { g_timers[n] = {g_us + ms * 1000ull, f}; }
  void enable_loop_soon_any_context() {}
  void status_set_warning() {}
  void mark_failed() {}
};
struct InterruptLock { InterruptLock() {} };
template<typename T> struct RAMAllocator { T *allocate(size_t n) { return new T[n]; } };
struct AppStub { void wake_loop_threadsafe() {} };
inline AppStub App;
inline void get_mac_address_raw(uint8_t *m) { memset(m, 0x42, 6); }
inline bool g_net = true;
namespace network { inline bool is_connected() { return g_net; } }
namespace socket {
struct Socket {
  int port = 0;
  int setblocking(bool) { return 0; }
  int bind(const struct sockaddr *, socklen_t) { return 0; }
  ssize_t read(void *b, size_t n) {
    if (g_udp_in.empty()) { errno = EAGAIN; return -1; }
    auto p = g_udp_in.front();
    g_udp_in.erase(g_udp_in.begin());
    n = std::min(n, p.size());
    memcpy(b, p.data(), n);
    return (ssize_t) n;
  }
  ssize_t sendto(const void *b, size_t n, int, const struct sockaddr *, socklen_t) {
    g_udp_out.emplace_back((const uint8_t *) b, (const uint8_t *) b + n);
    g_udp_out_us.push_back(g_us);
    return (ssize_t) n;
  }
};
inline std::unique_ptr<Socket> socket_ip(int, int) { return std::make_unique<Socket>(); }
inline std::unique_ptr<Socket> socket_ip_loop_monitored(int, int) { return std::make_unique<Socket>(); }
inline socklen_t set_sockaddr(struct sockaddr *, socklen_t, const std::string &, uint16_t) { return 8; }
inline socklen_t set_sockaddr_any(struct sockaddr *, socklen_t, uint16_t) { return 8; }
}  // namespace socket
namespace light {
enum class ColorMode { RGB };
struct LightTraits { void set_supported_color_modes(std::initializer_list<ColorMode>) {} };
struct LightColorValues {
  bool on = false;
  float brightness = 1;
  Color c{255, 255, 255};
  bool is_on() const { return on; }
  float get_state() const { return on ? 1 : 0; }
  float get_brightness() const { return brightness; }
};
struct LightState { LightColorValues current_values; bool next_write = false; };
struct ESPColorCorrection { float level = 1; };
struct ChannelColors { uint8_t r, g, b; };
struct CorrectedBufferColorAccessor {
  uint8_t *color_data; uint8_t *effect_data; ChannelColors cc; const ESPColorCorrection *corr;
};
struct AddressableLight : Component {
  struct Ref {
    AddressableLight *l; int i;
    void operator=(Color c) {
      uint8_t *p = l->accessor_->color_data + i * 3;
      const float k = l->correction_.level;
      p[0] = (uint8_t) (c.r * k + 0.5f); p[1] = (uint8_t) (c.g * k + 0.5f); p[2] = (uint8_t) (c.b * k + 0.5f);
    }
  };
  virtual int32_t size() const = 0;
  virtual LightTraits get_traits() = 0;
  virtual void clear_effect_data() = 0;
  virtual void write_state(LightState *) = 0;
  Ref operator[](int i) { return {this, i}; }
  void setup_state(LightState *s) { state_parent_ = s; }
  void update_state(LightState *s) {
    correction_.level = s->current_values.get_brightness() * s->current_values.get_state();
    if (effect_active_) return;
    for (int i = 0; i < size(); i++) (*this)[i] = s->current_values.c;
    schedule_show();
  }
  void schedule_show() { state_parent_->next_write = true; }
  void mark_shown_() {}
  CorrectedBufferColorAccessor *accessor_ = nullptr;
  ESPColorCorrection correction_;
  LightState *state_parent_ = nullptr;
  bool effect_active_ = false;
};
struct AddressableLightEffect {
  AddressableLightEffect(const char *) {}
  virtual ~AddressableLightEffect() = default;
  virtual void start() {}
  virtual void stop() {}
  virtual void apply() {}
  virtual void apply(AddressableLight &, const Color &) = 0;
};
}  // namespace light
}  // namespace esphome
