// Board layer: everything that differs between the M5Stack Dial and the Waveshare
// ESP32-S3-Knob-Touch-LCD-1.8. main.cpp lays everything out in 240x240 coordinates and
// reads input through hw:: only, so the counter logic is the same on both. On the knob,
// hw::Canvas multiplies every coordinate by 1.5 and swaps in bigger fonts, so screens
// are drawn at the panel's full 360x360 (not stretched afterwards).
//
//                 M5Stack Dial                    Waveshare 1.8" knob
//   screen        GC9A01 240x240 (M5GFX)          ST77916 360x360 QSPI, drawn natively
//   knob          quadrature, 4 counts/click      two switch lines, 1 pulse/click
//   front button  BtnA (gray strip)               none: double-tap = click, a long-press
//                                                 the page doesn't use = hold (main.cpp)
//   power         HOLD latch pin (GPIO46)         slide switch; "sleep" = deep sleep,
//                                                 turn the knob to wake
//   sound         buzzer                          DRV2605 haptic motor
#pragma once
#include <Arduino.h>
#include <driver/gpio.h>

#if defined(BOARD_WAVESHARE_KNOB)
// =====================================================================================
//                              Waveshare ESP32-S3 knob
// =====================================================================================
#include <M5GFX.h>          // only for M5Canvas (sprites) and the fonts; no M5GFX display
#include <Wire.h>
#include <esp_lcd_panel_io.h>
#include <driver/spi_master.h>
#include <driver/ledc.h>
#include <esp_sleep.h>
#include <esp_timer.h>
#include <esp_heap_caps.h>
#include "ws_lcd_init.h"
#include "fontpack.h"

#define HW_BOARD_ID      "waveshare-knob"
#define HW_HAS_BUTTON    0
#define HW_KEEP_CANVAS   1      // canvas lives in PSRAM, never freed for Wi-Fi
#define HW_HAS_ANIM      1
#define HW_FONT_SCALE    15     // font packs are drawn at 1.5x here
#define HW_HAS_BATTERY   1      // the battery level can be read
#define HW_BTN_CLICK     "double-tap"
#define HW_CLICK_SHORT   "2-tap"
#define HW_PICK_OPEN     "tap: open"
#define HW_BTN_HOLD      "Long-press"
#define HW_SOUND_LABEL   "Haptics"
#define HW_WAKE_HINT     "Turn the knob to wake"

namespace hw {

static const int W = 240, H = 240;          // what main.cpp draws
static const int PW = 360, PH = 360;        // the panel
static const int ENC_DIV = 1, ENC_DIR = 1;
static const bool ROTATE_180 = true;        // screen and touch: which way up the knob sits

// ---- pins (from Waveshare's schematic)
static const int PIN_LCD_CS = 14, PIN_LCD_CLK = 13, PIN_LCD_D0 = 15, PIN_LCD_D1 = 16,
                 PIN_LCD_D2 = 17, PIN_LCD_D3 = 18, PIN_LCD_RST = 21, PIN_LCD_BL = 47;
static const int PIN_TP_SDA = 11, PIN_TP_SCL = 12, PIN_TP_INT = 9, PIN_TP_RST = 10;
static const int PIN_ENC_A = 8, PIN_ENC_B = 7;   // A pulses on a right turn, B on a left turn
static const int PIN_BATT = 1;                   // ADC through a 10k/10k divider
static const uint8_t TP_ADDR = 0x15, HAPTIC_ADDR = 0x5A;

// ---------------------------------------------------------------- display
static esp_lcd_panel_io_handle_t lcdIo = nullptr;
static const int STRIP = 24;                     // panel rows per transfer (even, multiple of 3)
static uint16_t* strip[2] = {nullptr, nullptr};  // internal DMA memory

static inline uint32_t lcdCmd(uint8_t c, bool color = false) {
  return ((uint32_t)(color ? 0x32 : 0x02) << 24) | ((uint32_t)c << 8);
}
static void lcdParam(uint8_t c, const uint8_t* d, size_t n) {
  esp_lcd_panel_io_tx_param(lcdIo, lcdCmd(c), d, n);
}
static void lcdWindow(int x0, int y0, int x1, int y1) {   // inclusive
  uint8_t ca[4] = {(uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1};
  uint8_t ra[4] = {(uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1};
  lcdParam(0x2A, ca, 4);
  lcdParam(0x2B, ra, 4);
}
static void lcdSendStrip(int y0, const uint16_t* px) {
  lcdWindow(0, y0, PW - 1, y0 + STRIP - 1);   // waits for the previous strip to finish
  esp_lcd_panel_io_tx_color(lcdIo, lcdCmd(0x2C, true), px, PW * STRIP * 2);
}
static void lcdFlush() { lcdParam(0x00, nullptr, 0); }   // NOP: returns once queued pixels are out

static bool lcdBegin() {
  spi_bus_config_t bus = {};
  bus.data0_io_num = PIN_LCD_D0;
  bus.data1_io_num = PIN_LCD_D1;
  bus.sclk_io_num  = PIN_LCD_CLK;
  bus.data2_io_num = PIN_LCD_D2;
  bus.data3_io_num = PIN_LCD_D3;
  bus.data4_io_num = bus.data5_io_num = bus.data6_io_num = bus.data7_io_num = -1;
  bus.max_transfer_sz = PW * STRIP * 2 + 16;
  bus.flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_QUAD;
  if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) return false;
  esp_lcd_panel_io_spi_config_t io = {};
  io.cs_gpio_num = (gpio_num_t)PIN_LCD_CS;
  io.dc_gpio_num = GPIO_NUM_NC;
  io.spi_mode = 0;
  io.pclk_hz = 40 * 1000 * 1000;
  io.trans_queue_depth = 4;
  io.lcd_cmd_bits = 32;
  io.lcd_param_bits = 8;
  io.flags.quad_mode = 1;
  if (esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io, &lcdIo) != ESP_OK) return false;
  for (int i = 0; i < 2; i++) {
    strip[i] = (uint16_t*)heap_caps_malloc(PW * STRIP * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!strip[i]) return false;
  }
  pinMode(PIN_LCD_RST, OUTPUT);
  digitalWrite(PIN_LCD_RST, LOW);
  delay(10);
  digitalWrite(PIN_LCD_RST, HIGH);
  delay(150);
  const uint8_t colmod = 0x55;                   // 16 bits per pixel
  lcdParam(0x3A, &colmod, 1);
  for (int i = 0; i < wslcd::NUM_INIT_CMDS; i++) {
    const auto& c = wslcd::INIT_CMDS[i];
    lcdParam(c.cmd, c.len ? c.data : nullptr, c.len);
    if (c.delayMs) delay(c.delayMs);
  }
  const uint8_t madctl = ROTATE_180 ? 0xC0 : 0x00;   // RGB order; mirror rows and columns
  lcdParam(0x36, &madctl, 1);                        // after the table, which ends by resetting it
  // Blank the panel before the backlight comes on.
  memset(strip[0], 0, PW * STRIP * 2);
  for (int y = 0; y < PH; y += STRIP) lcdSendStrip(y, strip[0]);
  lcdFlush();
  return true;
}

// RGB565 stored big-endian (sprite format): average two pixels.
static inline uint16_t avg2(uint16_t a, uint16_t b) {
  a = __builtin_bswap16(a);
  b = __builtin_bswap16(b);
  uint16_t m = (uint16_t)((((a ^ b) & 0xF7DE) >> 1) + (a & b));
  return __builtin_bswap16(m);
}

// 240 -> 360: every 2 source pixels become 3 (a, average, b), in both directions.
static void scaleRow(const uint16_t* s, uint16_t* d) {
  for (int x = 0; x < W; x += 2) {
    uint16_t a = s[x], b = s[x + 1];
    d[0] = a;
    d[1] = avg2(a, b);
    d[2] = b;
    d += 3;
  }
}
static void scaleRowMix(const uint16_t* s0, const uint16_t* s1, uint16_t* d) {
  for (int x = 0; x < W; x += 2) {
    uint16_t a = avg2(s0[x], s1[x]), b = avg2(s0[x + 1], s1[x + 1]);
    d[0] = a;
    d[1] = avg2(a, b);
    d[2] = b;
    d += 3;
  }
}

// ---------------------------------------------------------------- backlight
static void blBegin() {
  ledc_timer_config_t t = {};
  t.speed_mode = LEDC_LOW_SPEED_MODE;
  t.duty_resolution = LEDC_TIMER_8_BIT;
  t.timer_num = LEDC_TIMER_3;
  t.freq_hz = 20000;
  t.clk_cfg = LEDC_AUTO_CLK;
  ledc_timer_config(&t);
  ledc_channel_config_t c = {};
  c.gpio_num = PIN_LCD_BL;
  c.speed_mode = LEDC_LOW_SPEED_MODE;
  c.channel = LEDC_CHANNEL_1;
  c.timer_sel = LEDC_TIMER_3;
  c.duty = 0;
  ledc_channel_config(&c);
}
static void setBrightness(uint8_t b) {
  ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, b);
  ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
}

// ---------------------------------------------------------------- I2C helpers
static bool i2cWrite(uint8_t addr, uint8_t reg, uint8_t v) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(v);
  return Wire.endTransmission() == 0;
}
static bool i2cRead(uint8_t addr, uint8_t reg, uint8_t* buf, size_t n) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)addr, (int)n) != (int)n) return false;
  for (size_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}

// ---------------------------------------------------------------- haptics (DRV2605)
static bool hapticOk = false;
static void hapticBegin() {
  uint8_t id = 0;
  hapticOk = i2cRead(HAPTIC_ADDR, 0x00, &id, 1);
  if (!hapticOk) return;
  i2cWrite(HAPTIC_ADDR, 0x01, 0x00);    // out of standby, internal trigger
  i2cWrite(HAPTIC_ADDR, 0x02, 0x00);    // no real-time playback
  i2cWrite(HAPTIC_ADDR, 0x0D, 0x00);    // overdrive / sustain / brake offsets off
  i2cWrite(HAPTIC_ADDR, 0x0E, 0x00);
  i2cWrite(HAPTIC_ADDR, 0x0F, 0x00);
  i2cWrite(HAPTIC_ADDR, 0x10, 0x00);
  i2cWrite(HAPTIC_ADDR, 0x13, 0x64);    // audio max
  uint8_t fb = 0, c3 = 0;
  i2cRead(HAPTIC_ADDR, 0x1A, &fb, 1);
  i2cWrite(HAPTIC_ADDR, 0x1A, fb & 0x7F);       // ERM mode, as Waveshare's demo runs it
  i2cRead(HAPTIC_ADDR, 0x1D, &c3, 1);
  i2cWrite(HAPTIC_ADDR, 0x1D, c3 | 0x20);       // open loop
  i2cWrite(HAPTIC_ADDR, 0x03, 1);               // effect library 1
}
static void haptic(uint8_t effect) {
  if (!hapticOk) return;
  i2cWrite(HAPTIC_ADDR, 0x04, effect);   // waveform slot 1
  i2cWrite(HAPTIC_ADDR, 0x05, 0);        // end
  i2cWrite(HAPTIC_ADDR, 0x0C, 1);        // GO
}
// main.cpp calls tone() like a buzzer: short = a tick, longer = a buzz.
static void tone(int freq, int ms) {
  (void)freq;
  haptic(ms <= 20 ? 24 : ms <= 150 ? 1 : ms <= 300 ? 10 : 47);
}

// ---------------------------------------------------------------- knob
// The knob is two switches: line A pulses low once per click to the right, B to the left.
// Polled every 2 ms with the same debounce as Waveshare's driver: a pulse counts when
// the line comes back high after being low.
static volatile long encCount = 0;
static esp_timer_handle_t encTimer = nullptr;
static void IRAM_ATTR encPoll(void*) {
  static uint8_t lastA = 1, lastB = 1, debA = 0, debB = 0;
  uint8_t a = gpio_get_level((gpio_num_t)PIN_ENC_A), b = gpio_get_level((gpio_num_t)PIN_ENC_B);
  if (a == 0) { if (a != lastA) debA = 0; else debA++; }
  else if (a != lastA && ++debA >= 2) { debA = 0; encCount = encCount + 1; }
  else debA = 0;
  lastA = a;
  if (b == 0) { if (b != lastB) debB = 0; else debB++; }
  else if (b != lastB && ++debB >= 2) { debB = 0; encCount = encCount - 1; }
  else debB = 0;
  lastB = b;
}
static long encoder() { return encCount; }

// ---------------------------------------------------------------- touch (CST816)
// Same questions main.cpp asks M5Unified's touch detail, answered from our own gestures.
struct TouchInfo {
  int  x = 0, y = 0;              // in the 240x240 drawing space
  bool pressed = false, holding = false, pressedEdge = false;
  bool clicked = false, held = false, flicked = false;
  int  dx = 0, dy = 0;
  bool isPressed() const   { return pressed; }
  bool isHolding() const   { return holding; }
  bool wasPressed() const  { return pressedEdge; }
  bool wasClicked() const  { return clicked; }
  bool wasHold() const     { return held; }
  bool wasFlicked() const  { return flicked; }
  int  distanceX() const   { return dx; }
  int  distanceY() const   { return dy; }
};

static const uint32_t HOLD_MS = 800, DTAP_MS = 280;
static const int MOVE_PX = 12, FLICK_PX = 30, DTAP_PX = 45;

static TouchInfo tp;
static bool tpOk = false;
static bool btnClick = false;
static int  sx = 0, sy = 0;
static uint32_t st = 0;
static bool moved = false, holdFired = false;
static bool tapPending = false;
static int  tapX = 0, tapY = 0;
static uint32_t tapAt = 0;

static bool touchRead(int& x, int& y) {
  uint8_t d[7];
  if (!i2cRead(TP_ADDR, 0x00, d, 7)) return false;   // asleep or no finger
  if (!(d[2] & 0x0F)) return false;
  int rx = ((d[3] & 0x0F) << 8) | d[4], ry = ((d[5] & 0x0F) << 8) | d[6];
  if (ROTATE_180) { rx = PW - 1 - rx; ry = PH - 1 - ry; }
  x = constrain(rx * W / PW, 0, W - 1);
  y = constrain(ry * H / PH, 0, H - 1);
  return true;
}

static void touchBegin() {
  pinMode(PIN_TP_RST, OUTPUT);
  digitalWrite(PIN_TP_RST, LOW);
  delay(10);
  digitalWrite(PIN_TP_RST, HIGH);
  delay(60);
  pinMode(PIN_TP_INT, INPUT_PULLUP);
  tpOk = i2cWrite(TP_ADDR, 0x00, 0x00);     // normal mode
  i2cWrite(TP_ADDR, 0xFE, 0x01);            // don't auto-sleep (it would miss quick taps)
}

static void touchUpdate() {
  uint32_t now = millis();
  tp.pressedEdge = tp.clicked = tp.held = tp.flicked = false;
  btnClick = false;
  int x, y;
  bool down = touchRead(x, y);
  if (down && !tp.pressed) {                       // finger down
    tp.pressed = true;
    tp.pressedEdge = true;
    tp.holding = false;
    sx = x; sy = y; st = now;
    moved = holdFired = false;
  }
  if (down) {
    tp.x = x; tp.y = y;
    if (abs(x - sx) > MOVE_PX || abs(y - sy) > MOVE_PX) moved = true;
    if (!moved && !holdFired && now - st >= HOLD_MS) {
      holdFired = true;
      tp.held = true;
      tp.holding = true;
    }
  } else if (tp.pressed) {                         // finger up
    tp.pressed = tp.holding = false;
    if (!holdFired) {
      int dx = tp.x - sx, dy = tp.y - sy;
      if (moved && (abs(dx) >= FLICK_PX || abs(dy) >= FLICK_PX)) {
        tp.flicked = true; tp.dx = dx; tp.dy = dy;
      } else if (!moved) {
        if (tapPending && now - tapAt < DTAP_MS && abs(sx - tapX) < DTAP_PX && abs(sy - tapY) < DTAP_PX) {
          tapPending = false;
          btnClick = true;                         // double-tap = the M5 Dial's button click
        } else {
          tapPending = true; tapX = sx; tapY = sy; tapAt = now;
        }
      }
    }
  }
  if (tapPending && !tp.pressed && now - tapAt >= DTAP_MS) {   // no second tap: a plain tap
    tapPending = false;
    tp.clicked = true;
    tp.x = tapX; tp.y = tapY;
  }
}
static const TouchInfo& touch() { return tp; }
static bool btnClicked() { return btnClick; }
static bool btnHeld()    { return false; }   // main.cpp turns a spare long-press into this

// ---------------------------------------------------------------- power
// The pin sees the supply line: the battery itself (4.2 V at most) when unplugged, and
// about 4.5-4.6 V on USB. While plugged in the battery's own level can't be read.
static const int USB_ON_MV = 4400, USB_OFF_MV = 4300;
static int  battMv = 0;        // smoothed
static bool onUsb = false;
static uint32_t battAt = 0;

static void battSample(bool first) {
  int sum = 0;
  for (int i = 0; i < 8; i++) sum += analogReadMilliVolts(PIN_BATT);
  int mv = sum / 4;            // average of 8, times 2 for the divider
  bool usb = first ? mv >= USB_ON_MV : onUsb ? mv > USB_OFF_MV : mv >= USB_ON_MV;
  if (first || usb != onUsb) battMv = mv;   // plugged or unplugged: start over
  else battMv += (mv - battMv) / 4;
  onUsb = usb;
}
static void battUpdate() {
  if (millis() - battAt < 1000) return;
  battAt = millis();
  battSample(false);
}
static uint32_t batteryMv() { return battMv; }
static bool usbPower() { return onUsb; }
// Rough charge from a typical LiPo curve, or -1 on USB.
static int batteryPct() {
  static const int16_t mv[]  = {3400, 3600, 3700, 3750, 3790, 3830, 3870, 3920, 3980, 4060, 4150};
  static const int8_t  pct[] = {0,    5,    12,   22,   37,   50,   60,   70,   80,   90,   100};
  if (onUsb) return -1;
  if (battMv <= mv[0]) return 0;
  for (int i = 1; i < 11; i++)
    if (battMv < mv[i]) return pct[i - 1] + (battMv - mv[i - 1]) * (pct[i] - pct[i - 1]) / (mv[i] - mv[i - 1]);
  return 100;
}

static void restart() { ESP.restart(); }

// No power latch to drop: sleep as deeply as possible and wake when the knob turns.
static void tryPowerOff() {
  setBrightness(0);
  lcdParam(0x28, nullptr, 0);          // display off
  lcdParam(0x10, nullptr, 0);          // panel sleep
  if (hapticOk) i2cWrite(HAPTIC_ADDR, 0x01, 0x40);   // haptic standby
  i2cWrite(TP_ADDR, 0xE5, 0x03);       // touch controller deep sleep
  if (encTimer) esp_timer_stop(encTimer);
  delay(120);
  esp_sleep_enable_ext1_wakeup((1ULL << PIN_ENC_A) | (1ULL << PIN_ENC_B), ESP_EXT1_WAKEUP_ANY_LOW);
  esp_deep_sleep_start();
}

// ---------------------------------------------------------------- frame push
// 240 -> 360 for pictures stored at 240x240 (custom backgrounds).
static void upscaleFrame(const uint16_t* src, uint16_t* dst) {
  for (int oy = 0; oy < PH; oy++, dst += PW) {
    int k = oy / 3, m = oy % 3;
    const uint16_t* s0 = src + (2 * k) * W;
    if (m == 0)      scaleRow(s0, dst);
    else if (m == 2) scaleRow(s0 + W, dst);
    else             scaleRowMix(s0, s0 + W, dst);
  }
}

// A full-resolution 360x360 sprite: every screen, and the startup animation.
static void pushNative(M5Canvas& c) {
  const uint16_t* src = (const uint16_t*)c.getBuffer();
  if (!src || !lcdIo || c.width() != PW || c.height() != PH) return;
  int buf = 0;
  for (int y0 = 0; y0 < PH; y0 += STRIP) {
    memcpy(strip[buf], src + y0 * PW, PW * STRIP * 2);
    lcdSendStrip(y0, strip[buf]);
    buf ^= 1;
  }
  lcdFlush();
}

// ---------------------------------------------------------------- drawing canvas
// Same calls main.cpp makes on an M5Canvas, in 240x240 coordinates, drawn into a
// 360x360 sprite: positions and sizes x1.5, fonts swapped for the next size up.
struct ScaledCanvas {
  static constexpr float S = 1.5f;
  M5Canvas spr;
  const lgfx::IFont* font = nullptr;
  float tsize = 1.0f;

  static int sc(float v) { return (int)lroundf(v * S); }

  void setPsram(bool on)        { spr.setPsram(on); }
  void setColorDepth(int d)     { spr.setColorDepth(d); }
  bool createSprite(int w, int h) { return spr.createSprite(sc(w), sc(h)); }
  void deleteSprite()           { spr.deleteSprite(); }
  void* getBuffer()             { return spr.getBuffer(); }
  void drawBackground240(const uint8_t* img) {   // a stored 240x240 picture, scaled to fill
    if (spr.getBuffer()) upscaleFrame((const uint16_t*)img, (uint16_t*)spr.getBuffer());
  }

  void fillSprite(uint16_t c) { spr.fillSprite(c); }
  void fillScreen(uint16_t c) { spr.fillScreen(c); }
  void fillRect(float x, float y, float w, float h, uint16_t c) {
    int x0 = sc(x), y0 = sc(y);                    // edges from the scaled corners: no gaps
    spr.fillRect(x0, y0, sc(x + w) - x0, sc(y + h) - y0, c);
  }
  void drawPixel(float x, float y, uint16_t c) { fillRect(x, y, 1, 1, c); }
  void fillCircle(float x, float y, float r, uint16_t c) { spr.fillCircle(sc(x), sc(y), sc(r), c); }
  void drawCircle(float x, float y, float r, uint16_t c) {   // 2 px, like 1 px at the Dial's size
    int R = sc(r);
    spr.drawCircle(sc(x), sc(y), R, c);
    spr.drawCircle(sc(x), sc(y), R - 1, c);
  }
  void fillRoundRect(float x, float y, float w, float h, float r, uint16_t c) {
    int x0 = sc(x), y0 = sc(y);
    spr.fillRoundRect(x0, y0, sc(x + w) - x0, sc(y + h) - y0, sc(r), c);
  }
  void drawRoundRect(float x, float y, float w, float h, float r, uint16_t c) {
    int x0 = sc(x), y0 = sc(y), ww = sc(x + w) - x0, hh = sc(y + h) - y0, R = sc(r);
    spr.drawRoundRect(x0, y0, ww, hh, R, c);
    spr.drawRoundRect(x0 + 1, y0 + 1, ww - 2, hh - 2, R > 1 ? R - 1 : 0, c);
  }
  void fillTriangle(float x0, float y0, float x1, float y1, float x2, float y2, uint16_t c) {
    spr.fillTriangle(sc(x0), sc(y0), sc(x1), sc(y1), sc(x2), sc(y2), c);
  }
  void drawLine(float x0, float y0, float x1, float y1, uint16_t c) {
    int a = sc(x0), b = sc(y0), e = sc(x1), f = sc(y1);
    spr.drawLine(a, b, e, f, c);
    if (abs(e - a) >= abs(f - b)) spr.drawLine(a, b + 1, e, f + 1, c);   // 2 px thick
    else spr.drawLine(a + 1, b, e + 1, f, c);
  }
  void fillArc(float x, float y, float r0, float r1, float a0, float a1, uint16_t c) {
    spr.fillArc(sc(x), sc(y), sc(r0), sc(r1), a0, a1, c);
  }

  // Text: the same font a size up where one exists (crisp), else the same font scaled.
  void applyFont() {
    const lgfx::IFont* f = font;
    float k = S;
    if (fontpack::mine(f))                     { k = 1.0f; }   // already made for this screen
    else if (f == &fonts::FreeSans9pt7b)       { f = &fonts::FreeSans12pt7b;     k = 1.0f; }
    else if (f == &fonts::FreeSansBold9pt7b)   { f = &fonts::FreeSansBold12pt7b; k = 1.0f; }
    else if (f == &fonts::FreeSansBold12pt7b)  { f = &fonts::FreeSansBold18pt7b; k = 1.0f; }
    else if (f == &fonts::FreeSansBold18pt7b)  { f = &fonts::FreeSansBold24pt7b; k = 1.0f; }
    else if (f == &fonts::FreeMonoBold12pt7b)  { f = &fonts::FreeMonoBold18pt7b; k = 1.0f; }
    if (f) spr.setFont(f);
    spr.setTextSize(tsize * k);
  }
  void setFont(const lgfx::IFont* f) { font = f; applyFont(); }
  void setTextSize(float s)          { tsize = s; applyFont(); }
  void setTextColor(uint16_t c)      { spr.setTextColor(c); }
  void setTextColor(uint16_t c, uint16_t bg) { spr.setTextColor(c, bg); }
  void setTextDatum(textdatum_t d)   { spr.setTextDatum(d); }
  void drawString(const char* s, float x, float y) { spr.drawString(s, sc(x), sc(y)); }
  int  textWidth(const char* s)      { return (int)lroundf(spr.textWidth(s) / S); }   // in 240 units
};
using Canvas = ScaledCanvas;

static void push(ScaledCanvas& c)       { pushNative(c.spr); }
static void prepareCanvas(ScaledCanvas& c) { c.setPsram(true); }

// ---------------------------------------------------------------- start / poll
static void begin() {
  Wire.begin(PIN_TP_SDA, PIN_TP_SCL, 400000);
  blBegin();
  lcdBegin();
  touchBegin();
  hapticBegin();
  pinMode(PIN_ENC_A, INPUT_PULLUP);
  pinMode(PIN_ENC_B, INPUT_PULLUP);
  esp_timer_create_args_t ta = {};
  ta.callback = encPoll;
  ta.name = "knob";
  if (esp_timer_create(&ta, &encTimer) == ESP_OK) esp_timer_start_periodic(encTimer, 2000);
  analogReadResolution(12);
  battSample(true);
}
static void update() { touchUpdate(); battUpdate(); }

}  // namespace hw

#else
// =====================================================================================
//                                  M5Stack Dial
// =====================================================================================
#include <M5Dial.h>
#include "fontpack.h"

#define HW_BOARD_ID      "m5dial"
#define HW_HAS_BUTTON    1
#define HW_KEEP_CANVAS   0      // no PSRAM: the canvas is freed during Wi-Fi updates
#define HW_HAS_ANIM      0
#define HW_FONT_SCALE    10
#define HW_HAS_BATTERY   0
#define HW_BTN_CLICK     "button"
#define HW_CLICK_SHORT   "click"
#define HW_PICK_OPEN     "click: open"
#define HW_BTN_HOLD      "Hold button"
#define HW_SOUND_LABEL   "Sound"
#define HW_WAKE_HINT     "Press WAKE on the back"

namespace hw {

static const int W = 240, H = 240;
static const int ENC_DIV = 4, ENC_DIR = 1;
static const int HOLD_PIN = 46;   // power latch: high keeps the battery connected

static void begin() {
  pinMode(HOLD_PIN, OUTPUT);       // keep battery power latched, then release the hold
  digitalWrite(HOLD_PIN, HIGH);    // that restart() put on it
  gpio_hold_dis((gpio_num_t)HOLD_PIN);
  auto cfg = M5.config();
  M5Dial.begin(cfg, true, false);  // encoder on, RFID off
  M5Dial.BtnA.setHoldThresh(800);
}
static void update() { M5Dial.update(); }
static long encoder() { return M5Dial.Encoder.read(); }
static bool btnClicked() { return M5Dial.BtnA.wasClicked(); }
static bool btnHeld() { return M5Dial.BtnA.wasHold(); }
static m5::touch_detail_t touch() { return M5Dial.Touch.getDetail(); }
static void setBrightness(uint8_t b) { M5Dial.Display.setBrightness(b); }
static void tone(int freq, int ms) { M5Dial.Speaker.tone(freq, ms); }
using Canvas = M5Canvas;
static void push(M5Canvas& c) { c.pushSprite(&M5Dial.Display, 0, 0); }
static void prepareCanvas(M5Canvas&) {}
static bool usbPower() { return M5.Power.getVBUSVoltage() > 4000; }
static uint32_t batteryMv() { return 0; }

// Restart without dropping battery power: keep the latch pin held through the reset.
static void restart() {
  pinMode(HOLD_PIN, OUTPUT);
  digitalWrite(HOLD_PIN, HIGH);
  gpio_hold_en((gpio_num_t)HOLD_PIN);
  delay(50);
  ESP.restart();
}

// Dropping HOLD cuts power only on battery; if we're still running, USB powers us.
static void tryPowerOff() {
  pinMode(HOLD_PIN, OUTPUT);
  digitalWrite(HOLD_PIN, LOW);
  delay(300);
  digitalWrite(HOLD_PIN, HIGH);  // still alive: keep the battery latched
}

}  // namespace hw
#endif
