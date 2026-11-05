#include "hw/display.h"
#include "hw/pins.h"
#include <Arduino.h>

static Arduino_DataBus*  s_bus    = nullptr;
#if BOARD_DISPLAY_CO5300
static Arduino_CO5300*   s_gfx    = nullptr;
#else
static Arduino_SH8601*   s_gfx    = nullptr;
#endif
static Arduino_Canvas*   s_canvas = nullptr;
static ScreenRot         s_rot    = ScreenRot::R0;

static const uint8_t BRIGHT_LUT[5] = { 50, 100, 150, 200, 255 };

#if BOARD_HAS_AUTO_ROTATE
// 内容旋转角 → MADCTL。基线 0xA0 (MV+MY) 是当前竖屏。
// 实测修正：板级注释把 0x00/0xC0 的 90° 方向标反了——在这块 2.16 面板上
//   0x00 = 逆时针 90°（相对 0xA0），0xC0 = 顺时针 90°，0x60 = 180°。
// 因此 R90（内容顺时针）用 0xC0，R270（内容逆时针）用 0x00。
// 竖屏 R0 与倒置 R180 不受影响。
static const uint8_t ROT_MADCTL[4] = { 0xA0, 0xC0, 0x60, 0x00 };
static_assert(BOARD_CO5300_MADCTL == 0xA0, "ROT_MADCTL table assumes 0xA0 baseline");
#endif

#if BOARD_DISPLAY_SH8601_VENDOR_INIT
// LVGL demo SH8601 init for the 2.16 panel revision.
// Source: ~/Downloads/ESP32-C6-Touch-AMOLED-2.16/02_Example/Arduino-v3.3.3/08_LVGL_V8_Test/bsp_lvgl_port.cpp:25-41
// Re-runs after Arduino_SH8601's basic init to override pixel format,
// MADCTL, gamma / power-related vendor commands, set the column/row
// range to the full 480×480, push brightness to max, and re-issue
// DISPON. Without this the panel inits but stays dark.
static void sh8601_vendor_init(Arduino_DataBus* bus) {
  static const uint8_t init_ops[] = {
    BEGIN_WRITE,
    WRITE_COMMAND_8, 0x11,            // SLPOUT (re-issue, harmless)
    END_WRITE,
    DELAY, 120,
    BEGIN_WRITE,
    WRITE_C8_D8, 0xFE, 0x20,          // page select MFR
    WRITE_C8_D8, 0x19, 0x10,
    WRITE_C8_D8, 0x1C, 0xA0,
    WRITE_C8_D8, 0xFE, 0x00,          // back to USER page
    WRITE_C8_D8, 0xC4, 0x80,
    WRITE_C8_D8, 0x3A, 0x55,          // pixel format (override 0x05 → 0x55)
    WRITE_C8_D8, 0x35, 0x00,          // tearing line
    WRITE_C8_D8, 0x36, 0x30,          // MADCTL (override lib's 0x00)
    WRITE_C8_D8, 0x53, 0x20,          // CABC / brightness control
    WRITE_C8_D8, 0x51, 0xFF,          // brightness max
    WRITE_C8_D8, 0x63, 0xFF,
    WRITE_COMMAND_8, 0x2A, WRITE_BYTES, 4, 0x00, 0x00, 0x01, 0xDF,  // col 0..479
    WRITE_COMMAND_8, 0x2B, WRITE_BYTES, 4, 0x00, 0x00, 0x01, 0xDF,  // row 0..479
    WRITE_COMMAND_8, 0x29,            // DISPON (re-issue with full config)
    END_WRITE,
    DELAY, 50,
  };
  bus->batchOperation(init_ops, sizeof(init_ops));
}
#endif

bool hwDisplayInit() {
  s_bus = new Arduino_ESP32QSPI(
    PIN_LCD_CS, PIN_LCD_SCLK, PIN_LCD_SDIO0, PIN_LCD_SDIO1,
    PIN_LCD_SDIO2, PIN_LCD_SDIO3);
#if BOARD_DISPLAY_CO5300
  // CO5300 ctor: (bus, rst, rotation, w, h, col_off1, row_off1, col_off2, row_off2)
  // col_offset1 = 6 on round 466×466 (1.75c), 0 on rounded-square 480×480 (S3-2.16).
  // Pass PIN_LCD_RESET so the driver does its own 200 ms hardware reset —
  // the 20 ms pulse from hwExpanderResetSequence() is too short for CO5300.
  s_gfx = new Arduino_CO5300(s_bus, PIN_LCD_RESET, BOARD_DISPLAY_ROTATION,
                             LCD_W_PHYS, LCD_H_PHYS, BOARD_CO5300_COL_OFFSET, 0, 0, 0);
#else
  s_gfx = new Arduino_SH8601(s_bus, GFX_NOT_DEFINED, 0, LCD_W_PHYS, LCD_H_PHYS);
#endif
  s_canvas = new Arduino_Canvas(HW_W, HW_H, s_gfx);
  // canvas->begin() internally calls gfx->begin() which calls bus init.
  // Calling them separately would double-init the SPI bus → ESP_ERR_INVALID_STATE.
  if (!s_canvas->begin()) { Serial.println("hwDisplay: canvas begin failed"); return false; }
  // UTF-8 decode for u8g2 CJK fonts — without this, print() treats each
  // byte of a multi-byte codepoint as its own glyph lookup → mojibake.
  s_canvas->setUTF8Print(true);
#if BOARD_DISPLAY_CO5300 && (BOARD_CO5300_MADCTL != 0)
  // CO5300 panels where the natural orientation needs row/column swap
  // (MADCTL bit MV=0x20) — Arduino_CO5300's setRotation only does X/Y
  // mirror, so write MADCTL directly here. 0x60 = MV+MX (90° CW), 0xA0 = MV+MY (90° CCW).
  s_bus->beginWrite();
  s_bus->writeC8D8(0x36, BOARD_CO5300_MADCTL);
  s_bus->endWrite();
#endif
#if BOARD_DISPLAY_SH8601_VENDOR_INIT
  sh8601_vendor_init(s_bus);
  // The vendor init ends with brightness max (0x51 0xFF) and DISPON.
  // Black-fill the whole panel once so the borders aren't whatever junk
  // the controller had at power-up.
  s_gfx->fillScreen(0x0000);
#else
  s_gfx->setBrightness(0);   // black first frame to avoid white flash
  delay(20);
  s_gfx->setBrightness(150);  // default mid-brightness; main may override later
#endif
  return true;
}

Arduino_Canvas* hwCanvas() { return s_canvas; }

ScreenRot hwDisplayGetRotation() { return s_rot; }

void hwDisplaySetRotation(ScreenRot r) {
#if BOARD_HAS_AUTO_ROTATE
  if (r == s_rot || !s_bus) return;
  // 改扫描方向，不改画布/帧缓冲。下一帧仍是完整的 480×480 blit，地址窗口
  // 会由 draw16bitRGBBitmap 重新设置，所以这里只写 MADCTL。
  s_bus->beginWrite();
  s_bus->writeC8D8(0x36, ROT_MADCTL[(uint8_t)r]);
  s_bus->endWrite();
  s_rot = r;
#else
  (void)r;
#endif
}

void hwDisplayBrightness(uint8_t lvl) {
  if (lvl > 4) lvl = 4;
  s_gfx->setBrightness(BRIGHT_LUT[lvl]);
}

void hwDisplaySleep(bool off) {
  if (off) {
    s_gfx->setBrightness(0);
    s_gfx->displayOff();
  } else {
    s_gfx->displayOn();
    hwDisplayBrightness(2);   // mid; caller usually re-applies stored level
  }
}

static uint16_t s_lineBuf[LCD_W_PHYS];   // one physical row, internal RAM
static bool     s_borderAlertOn = false;

extern "C" void hwBorderAlertSetInternal(bool on);  // forward decl from border.cpp

void hwBorderAlertSetInternal(bool on) { s_borderAlertOn = on; }

static const uint16_t BORDER_RED = 0xF800;

// 480×480 物理帧缓冲（PSRAM）。普通页面把 184×224 画布 2× 上采样到中间的
// 368×448；水波页直接按 480×480 自绘。两条路径共用这一块。
static uint16_t* s_frameBuf = nullptr;

static uint16_t* ensureFrame() {
  if (!s_frameBuf) {
    s_frameBuf = (uint16_t*)heap_caps_malloc(
        LCD_W_PHYS * LCD_H_PHYS * sizeof(uint16_t),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_frameBuf) { Serial.println("hwDisplay: frameBuf alloc failed"); return nullptr; }
    memset(s_frameBuf, 0, LCD_W_PHYS * LCD_H_PHYS * sizeof(uint16_t));
  }
  return s_frameBuf;
}

uint16_t* hwDisplayFrame() { return ensureFrame(); }

void hwDisplayClearFrame() {
  uint16_t* fb = ensureFrame();
  if (fb) memset(fb, 0, LCD_W_PHYS * LCD_H_PHYS * sizeof(uint16_t));
}

#if PUSH_TIMING
static uint32_t s_tScaleUs = 0, s_tBlitUs = 0, s_tTotalUs = 0, s_tCount = 0;

void hwDisplayTimingReset() { s_tScaleUs = s_tBlitUs = s_tTotalUs = s_tCount = 0; }

void hwDisplayTimingPrint(const char* tag) {
  if (!s_tCount) { Serial.printf("[push] %s: no samples\n", tag); return; }
  const float n = (float)s_tCount;
  Serial.printf("[push] %s n=%u  total=%.2fms  scale=%.2fms  blit=%.2fms\n",
                tag, (unsigned)s_tCount,
                s_tTotalUs / 1000.0f / n,
                s_tScaleUs / 1000.0f / n,
                s_tBlitUs / 1000.0f / n);
}
#endif

void hwDisplayPushFrame() {
  uint16_t* fb = ensureFrame();
  if (!fb) return;
#if PUSH_TIMING
  const uint32_t t0 = micros();
#endif
  s_gfx->draw16bitRGBBitmap(0, 0, fb, LCD_W_PHYS, LCD_H_PHYS);
#if PUSH_TIMING
  const uint32_t t1 = micros();
  s_tBlitUs  += t1 - t0;
  s_tTotalUs += t1 - t0;
  s_tCount++;
#endif
}


void hwDisplayPush() {
#ifdef DEBUG_SAFE_BOX
  // 1-px green outline at the logical safe-area boundary. Used to
  // empirically tune SAFE_INSET against the physical rounded bezel.
  s_canvas->drawRect(SAFE_L, SAFE_T, SAFE_W, SAFE_H, 0x07E0);
#endif
  uint16_t* src = (uint16_t*)s_canvas->getFramebuffer();
#if BOARD_DISPLAY_LETTERBOX
  // Bilinear scale HW_W×HW_H → DEST_W×DEST_H, centred in physical frame,
  // surround black. One-shot draw16bitRGBBitmap is required on CO5300 — per-row
  // draws leave the screen black (QSPI state issue when chaining many writes).
  //
  // RGB565 trick: split R|B (mask 0xF81F) and G (mask 0x07E0) into separate
  // 32-bit accumulators so one multiply-add handles both channels in parallel.
  // Weight is 5-bit (0..32); two successive blends (horizontal then vertical)
  // divide by 32×32 = 1024.
  if (!ensureFrame()) return;
  constexpr int DEST_W = BOARD_DISPLAY_DEST_W;
  constexpr int DEST_H = BOARD_DISPLAY_DEST_H;
  constexpr int OFF_X  = (LCD_W_PHYS - DEST_W) / 2;
  constexpr int OFF_Y  = (LCD_H_PHYS - DEST_H) / 2;
  // Fixed-point scale: top 16 bits = integer source coord, next 5 = fraction.
  constexpr uint32_t SCALE_X = ((uint32_t)HW_W << 16) / DEST_W;
  constexpr uint32_t SCALE_Y = ((uint32_t)HW_H << 16) / DEST_H;

#if PUSH_TIMING
  uint32_t ts0 = micros();
#endif
  if (DEST_W == HW_W * 2 && DEST_H == HW_H * 2) {
    // 2× 整数放大的快路径：每个源像素横向复制两次、整行再复制一次。通用双线性
    // 循环在这组参数下 fx/fy 恒为 0，结果完全相同，但每像素多花十几次乘加；
    // 这里把每帧几十毫秒的 CPU 时间省下来，主循环才有余量及时采样触摸。
    for (int sy = 0; sy < HW_H; sy++) {
      const uint16_t* srow = src + sy * HW_W;
      uint16_t* drow = s_frameBuf + (OFF_Y + sy * 2) * LCD_W_PHYS + OFF_X;
      for (int sx = 0; sx < HW_W; sx++) {
        uint16_t c = srow[sx];
        drow[sx * 2]     = c;
        drow[sx * 2 + 1] = c;
      }
      memcpy(drow + LCD_W_PHYS, drow, DEST_W * sizeof(uint16_t));
    }
  } else {
    for (int dy = 0; dy < DEST_H; dy++) {
      uint32_t sy_fp = (uint32_t)dy * SCALE_Y;
      int y0 = sy_fp >> 16;
      int y1 = (y0 + 1 < HW_H) ? y0 + 1 : y0;
      uint32_t fy = (sy_fp >> 11) & 0x1F;
      uint32_t inv_fy = 32 - fy;

      uint16_t* row0 = src + y0 * HW_W;
      uint16_t* row1 = src + y1 * HW_W;
      uint16_t* dstRow = s_frameBuf + (dy + OFF_Y) * LCD_W_PHYS + OFF_X;

      for (int dx = 0; dx < DEST_W; dx++) {
        uint32_t sx_fp = (uint32_t)dx * SCALE_X;
        int x0 = sx_fp >> 16;
        int x1 = (x0 + 1 < HW_W) ? x0 + 1 : x0;
        uint32_t fx = (sx_fp >> 11) & 0x1F;
        uint32_t inv_fx = 32 - fx;

        uint16_t p00 = row0[x0];
        uint16_t p01 = row0[x1];
        uint16_t p10 = row1[x0];
        uint16_t p11 = row1[x1];

        uint32_t t_rb = (p00 & 0xF81F) * inv_fx + (p01 & 0xF81F) * fx;
        uint32_t t_g  = (p00 & 0x07E0) * inv_fx + (p01 & 0x07E0) * fx;
        uint32_t b_rb = (p10 & 0xF81F) * inv_fx + (p11 & 0xF81F) * fx;
        uint32_t b_g  = (p10 & 0x07E0) * inv_fx + (p11 & 0x07E0) * fx;

        uint32_t rb = (t_rb * inv_fy + b_rb * fy) >> 10;
        uint32_t g  = (t_g  * inv_fy + b_g  * fy) >> 10;

        dstRow[dx] = (uint16_t)((rb & 0xF81F) | (g & 0x07E0));
      }
    }
  }
#if PUSH_TIMING
  const uint32_t ts1 = micros();     // 上采样结束
#endif
  s_gfx->draw16bitRGBBitmap(0, 0, s_frameBuf, LCD_W_PHYS, LCD_H_PHYS);
#if PUSH_TIMING
  {
    const uint32_t ts2 = micros();   // 整帧 blit 返回
    s_tScaleUs += ts1 - ts0;
    s_tBlitUs  += ts2 - ts1;
    s_tTotalUs += ts2 - ts0;
    s_tCount++;
  }
#endif
#else
#if BOARD_DISPLAY_PUSH_STREAMED
  // Streamed 2× upscale: one continuous QSPI transaction.
  // CS stays asserted across all rows so the panel never sees bus idle
  // (which causes per-row draws to fail on this 2.16 panel revision).
  s_gfx->startWrite();
  s_gfx->writeAddrWindow(BOARD_DISPLAY_OFFSET_X, BOARD_DISPLAY_OFFSET_Y,
                         BOARD_HW_W * 2, BOARD_HW_H * 2);
  for (int y = 0; y < HW_H; y++) {
    uint16_t* row = src + y * HW_W;
    for (int x = 0; x < HW_W; x++) {
      // Byte-swap on the way in: writeBytes() emits raw bytes, but the
      // SH8601 expects MSB-first RGB565 per MIPI DCS. draw16bitRGBBitmap()
      // does this swap internally; writeBytes() doesn't.
      uint16_t c = row[x];
      uint16_t s = (uint16_t)((c >> 8) | (c << 8));
      s_lineBuf[x*2]     = s;
      s_lineBuf[x*2 + 1] = s;
    }
    // Each canvas row writes twice for 2× vertical expansion.
    // Width is HW_W*2 px = 368 px = 736 bytes.
    s_gfx->writeBytes((uint8_t*)s_lineBuf, HW_W * 2 * 2);
    s_gfx->writeBytes((uint8_t*)s_lineBuf, HW_W * 2 * 2);
  }
  s_gfx->endWrite();
#elif BOARD_DISPLAY_SCALE == 1
  // Native one-shot blit. Used on QSPI panels that can't tolerate
  // many small draw calls per frame and where memory budget can't
  // afford a full-frame upscaled buffer (no PSRAM).
  s_gfx->draw16bitRGBBitmap(BOARD_DISPLAY_OFFSET_X, BOARD_DISPLAY_OFFSET_Y,
                            src, BOARD_HW_W, BOARD_HW_H);
#else
  // 2× integer upscale, per-row, with optional centring offset.
  // OFFSET_X/Y are 0 on full-fill boards (1.8).
  for (int y = 0; y < HW_H; y++) {
    uint16_t* row = src + y * HW_W;
    for (int x = 0; x < HW_W; x++) {
      uint16_t c = row[x];
      s_lineBuf[x*2]     = c;
      s_lineBuf[x*2 + 1] = c;
    }
    int dy = y * 2 + BOARD_DISPLAY_OFFSET_Y;
    s_gfx->draw16bitRGBBitmap(BOARD_DISPLAY_OFFSET_X, dy,     s_lineBuf, HW_W*2, 1);
    s_gfx->draw16bitRGBBitmap(BOARD_DISPLAY_OFFSET_X, dy + 1, s_lineBuf, HW_W*2, 1);
  }
#endif
#endif

  // Attention indicator: small red pill centered at the top of the
  // panel. Inset well below the rounded bezel corners. Less intrusive
  // than a full frame; reads as a "notification dot".
  if (s_borderAlertOn) {
    const int BAR_W = 200;
    const int BAR_H = 8;
    const int BAR_Y = 18;
    const int BAR_X = (LCD_W_PHYS - BAR_W) / 2;
    s_gfx->fillRoundRect(BAR_X, BAR_Y, BAR_W, BAR_H, BAR_H / 2, BORDER_RED);
  }
}
