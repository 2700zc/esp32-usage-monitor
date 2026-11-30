#include "hw/input.h"
#include "hw/pins.h"
#include "hw/expander.h"
#include "hw/power.h"
#include <Arduino.h>

#if BOARD_TOUCH_CST92XX
  #include <Wire.h>
  #include "TouchDrvCSTXXX.hpp"
#else
  #include <Arduino_DriveBus_Library.h>
#endif

static HwBtn   s_a, s_b, s_boot;
static HwTouch s_tp;
static uint8_t s_axpEvt = 0;

#if BOARD_TOUCH_CST92XX
static TouchDrvCST92xx s_cst;
#else
static std::shared_ptr<Arduino_IIC_DriveBus> s_iicBus;
static std::unique_ptr<Arduino_IIC>          s_ft3168;
#endif
static volatile bool                          s_tpIrqFlag = false;

static void IRAM_ATTR onTouchIrq() { s_tpIrqFlag = true; }

bool HwBtn::pressedFor(uint32_t ms) const {
  return isPressed && (millis() - pressedAt) >= ms;
}

bool hwInputInit() {
  pinMode(PIN_KEY1, INPUT_PULLUP);   // GPIO0 has external pullup; INPUT_PULLUP is harmless
#if BOARD_HAS_KEY2
  pinMode(PIN_KEY2, INPUT_PULLUP);   // External R18 10K already pulls high; INPUT_PULLUP is harmless
#endif
#if BOARD_BTN_THIRD
  pinMode(PIN_KEY_BOOT, INPUT_PULLUP);   // External R8 10K already pulls high; INPUT_PULLUP is harmless
#endif

#if BOARD_TOUCH_CST92XX
  // CST92xx @ 0x5A via SensorLib. Reset is handled by hwExpanderResetSequence()
  // (TP_RST is shared with LCD_RESET on 1.75C), so pass rstPin=-1 to skip the
  // driver's internal reset — otherwise it would also re-reset the display.
  s_cst.setPins(-1, PIN_TP_INT);
  if (!s_cst.begin(Wire, 0x5A, PIN_I2C_SDA, PIN_I2C_SCL)) {
    Serial.println("hwInput: CST92xx init failed");
    return false;
  }
  Serial.printf("hwInput: CST92xx model=%s\n", s_cst.getModelName());
  s_cst.setMaxCoordinates(LCD_W_PHYS, LCD_H_PHYS);
  s_cst.setMirrorXY(true, true);
  pinMode(PIN_TP_INT, INPUT);
  attachInterrupt(digitalPinToInterrupt(PIN_TP_INT), onTouchIrq, FALLING);
  return true;
#else
  s_iicBus = std::make_shared<Arduino_HWIIC>(PIN_I2C_SDA, PIN_I2C_SCL, &Wire);
  s_ft3168.reset(new Arduino_FT3x68(s_iicBus, FT3168_DEVICE_ADDRESS,
                                    DRIVEBUS_DEFAULT_VALUE, PIN_TP_INT, onTouchIrq));
  for (int i = 0; i < 5; i++) {
    if (s_ft3168->begin()) return true;
    delay(100);
  }
  Serial.println("hwInput: FT3168 init failed");
  return false;
#endif
}

#if BOARD_PWR_KEY_VIA_AXP
// 2.16 的 PWR 键走 AXP2101 的 PKEY 边沿中断。GPIO16 那一路（PWRON 经
// BSS138）在电池供电时不可靠；PMIC 的「短按」事件又可能把快速两连击合并成
// 一次。原始边沿是锁存的，20ms 轮询不会漏，按下/抬起状态也能完整还原，
// 所以长按（密码键盘连发）和双击都照常工作。
static void scanKey1() {
  const uint32_t now = millis();
  static uint32_t pollMs   = 0;
  static bool     down     = false;
  static int8_t   gpioLast = -1;

  s_a.wasPressed  = false;
  s_a.wasReleased = false;

  bool press = false, release = false;
  if (now - pollMs >= 20) {
    pollMs = now;
    hwAxpPekeyEdges(press, release);
  }

  // GPIO16 只作为补充边沿：电池供电时它可能常高/常低，第一次读只记状态，
  // 不把开机时的电平当成一次按下。
  const bool gpio = digitalRead(PIN_KEY1) == HIGH;
  bool gpioPress = false, gpioRelease = false;
  if (gpioLast < 0) {
    gpioLast = gpio;
  } else {
    gpioPress   = gpio && !gpioLast;
    gpioRelease = !gpio && gpioLast;
    gpioLast    = gpio;
  }

  // AXP 边沿是权威来源；GPIO 和 AXP 指向同一次按键时由 down 状态自然去重。
  if ((press || gpioPress) && !down) {
    down            = true;
    s_a.isPressed   = true;
    s_a.wasPressed  = true;
    s_a.pressedAt   = now;
    Serial.println("pwr: down");
  }
  if ((release || gpioRelease) && down) {
    down            = false;
    s_a.isPressed   = false;
    s_a.wasReleased = true;
    Serial.println("pwr: up");
  }
}
#else
static void scanKey1() {
  uint32_t now = millis();
#if BOARD_KEY1_ACTIVE_HIGH
  bool pressed = digitalRead(PIN_KEY1) == HIGH;
#else
  bool pressed = digitalRead(PIN_KEY1) == LOW;
#endif
  s_a.wasPressed  = pressed && !s_a.isPressed;
  s_a.wasReleased = !pressed && s_a.isPressed;
  if (s_a.wasPressed) s_a.pressedAt = now;
  s_a.isPressed = pressed;
}
#endif

#if BOARD_HAS_KEY2
static void scanKey2() {
  uint32_t now = millis();
  bool pressed = digitalRead(PIN_KEY2) == LOW;
  s_b.wasPressed  = pressed && !s_b.isPressed;
  s_b.wasReleased = !pressed && s_b.isPressed;
  if (s_b.wasPressed) s_b.pressedAt = now;
  s_b.isPressed = pressed;
}
#endif

#if BOARD_BTN_THIRD
// BOOT key (GPIO0 on 2.16, rightmost button). Tracks its own state so
// main.cpp can send a custom BLE command on short press.
static void scanBootKey() {
  bool pressed = digitalRead(PIN_KEY_BOOT) == LOW;
  s_boot.wasPressed  = pressed && !s_boot.isPressed;
  s_boot.wasReleased = !pressed && s_boot.isPressed;
  if (s_boot.wasPressed) s_boot.pressedAt = millis();
  s_boot.isPressed = pressed;
}
#endif

#if !BOARD_HAS_KEY2
static void scanAxp() {
  if (hwExpanderAxpIrqLow()) {
    if (hwAxpPekeyShortPress()) s_axpEvt = 0x02;
    if (hwAxpPekeyLongPress())  s_axpEvt = 0x04;
  }
  // Route 0x02 to BtnB pulse for one frame:
  bool pressed = (s_axpEvt == 0x02);
  s_b.wasPressed  = pressed;
  s_b.wasReleased = pressed;
  s_b.isPressed   = false;
  if (pressed) s_axpEvt = 0;
  // 0x04 stays in s_axpEvt until consumed by hwAxpBtnEvent()
}
#endif

// 触摸采样节奏与抬起去抖。
//
// 这两个常量针对「滑动有时候失灵」：
//   - 不能只在 IRQ 边沿采样。主循环偶尔有几帧比较慢（整屏推送），正好落在
//     这段时间里的一次快速滑动会连按下带抬起一起错过。空闲时按
//     TOUCH_IDLE_POLL_MS 轮询，IRQ 下降沿仍会把这次轮询提前，不增加手感延迟。
//   - 不能把一次空读当成抬起。CST92xx/FT3168 的读点会偶发返回空（I2C 抖动，
//     或正好读在两次上报之间）；旧逻辑一旦空读就结束手势并停止轮询，而手指
//     没离开屏幕就不会再产生下降沿——只能抬手重按，表现就是「滑不动」。
//     连续 TOUCH_RELEASE_MS 都没有点才结算抬起。滑动在越过阈值时就已经切页
//     （见 gesture.cpp），这点抬手延迟看不出来。
static const uint32_t TOUCH_RELEASE_MS   = 40;
static const uint32_t TOUCH_IDLE_POLL_MS = 10;
static uint32_t s_lastPointMs = 0;
static uint32_t s_lastPollMs  = 0;

static void scanTouch() {
  uint32_t now = millis();
  bool irq = s_tpIrqFlag;
  s_tpIrqFlag = false;

  if (!s_tp.down && !irq && now - s_lastPollMs < TOUCH_IDLE_POLL_MS) {
    s_tp.justPressed  = false;
    s_tp.justReleased = false;
    return;
  }
  s_lastPollMs = now;

#if BOARD_TOUCH_CST92XX
  int16_t x[2] = {0}, y[2] = {0};
  uint8_t n = s_cst.getPoint(x, y, s_cst.getSupportTouchPoint());
  if (n > 0) {
    s_lastPointMs = now;
    s_tp.justPressed  = !s_tp.down;
    s_tp.justReleased = false;
    // Mirror of hwDisplayPush's letterbox scale: reverse (physical → canvas).
    // Use BOARD_* (raw macros from board header) since display.h's constexpr
    // wrappers aren't visible here.
    #if BOARD_DISPLAY_LETTERBOX
      constexpr int OFF_X  = (LCD_W_PHYS - BOARD_DISPLAY_DEST_W) / 2;
      constexpr int OFF_Y  = (LCD_H_PHYS - BOARD_DISPLAY_DEST_H) / 2;
      int dx = x[0] - OFF_X;
      int dy = y[0] - OFF_Y;
      int tx = (dx * BOARD_HW_W) / BOARD_DISPLAY_DEST_W;
      int ty = (dy * BOARD_HW_H) / BOARD_DISPLAY_DEST_H;
      if (tx < 0) tx = 0; else if (tx >= BOARD_HW_W) tx = BOARD_HW_W - 1;
      if (ty < 0) ty = 0; else if (ty >= BOARD_HW_H) ty = BOARD_HW_H - 1;
      s_tp.x = tx;
      s_tp.y = ty;
    #else
      // Non-letterbox: physical → canvas via OFFSET subtract + scale downscale.
      // OFFSET is 0 on 1.8 (full-fill), 148/128 on 2.16 (centred 184×224 in 480×480).
      int dx = x[0] - BOARD_DISPLAY_OFFSET_X;
      int dy = y[0] - BOARD_DISPLAY_OFFSET_Y;
      int tx = dx / BOARD_DISPLAY_SCALE;
      int ty = dy / BOARD_DISPLAY_SCALE;
      if (tx < 0) tx = 0; else if (tx >= BOARD_HW_W) tx = BOARD_HW_W - 1;
      if (ty < 0) ty = 0; else if (ty >= BOARD_HW_H) ty = BOARD_HW_H - 1;
      s_tp.x = tx;
      s_tp.y = ty;
    #endif
    s_tp.down = true;
  } else {
    s_tp.justPressed = false;
    if (s_tp.down) {
      if (now - s_lastPointMs >= TOUCH_RELEASE_MS) {
        s_tp.down = false;
        s_tp.justReleased = true;
      } else {
        s_tp.justReleased = false;   // 去抖窗口内：保留上一帧坐标，手势继续
      }
    } else {
      s_tp.justReleased = false;
    }
  }
#else
  uint8_t fingers = (uint8_t)s_ft3168->IIC_Read_Device_Value(
      Arduino_IIC_Touch::Value_Information::TOUCH_FINGER_NUMBER);
  if (fingers > 0) {
    int rx = (int)s_ft3168->IIC_Read_Device_Value(
        Arduino_IIC_Touch::Value_Information::TOUCH_COORDINATE_X);
    int ry = (int)s_ft3168->IIC_Read_Device_Value(
        Arduino_IIC_Touch::Value_Information::TOUCH_COORDINATE_Y);
    s_lastPointMs = now;
    s_tp.justPressed  = !s_tp.down;
    s_tp.justReleased = false;
    int dx = rx - BOARD_DISPLAY_OFFSET_X;
    int dy = ry - BOARD_DISPLAY_OFFSET_Y;
    int tx = dx / BOARD_DISPLAY_SCALE;
    int ty = dy / BOARD_DISPLAY_SCALE;
    if (tx < 0) tx = 0; else if (tx >= BOARD_HW_W) tx = BOARD_HW_W - 1;
    if (ty < 0) ty = 0; else if (ty >= BOARD_HW_H) ty = BOARD_HW_H - 1;
    s_tp.x = tx;
    s_tp.y = ty;
    s_tp.down = true;
  } else {
    s_tp.justPressed = false;
    if (s_tp.down) {
      if (now - s_lastPointMs >= TOUCH_RELEASE_MS) {
        s_tp.down = false;
        s_tp.justReleased = true;
      } else {
        s_tp.justReleased = false;
      }
    } else {
      s_tp.justReleased = false;
    }
  }
#endif
}

void hwInputUpdate() {
  scanKey1();
#if BOARD_HAS_KEY2
  scanKey2();
#else
  scanAxp();
#endif
#if BOARD_BTN_THIRD
  scanBootKey();
#endif
  scanTouch();
}

#if BOARD_BTN_SWAP_AB
HwBtn& hwBtnA() { return s_b; }
HwBtn& hwBtnB() { return s_a; }
#else
HwBtn& hwBtnA() { return s_a; }
HwBtn& hwBtnB() { return s_b; }
#endif

HwBtn& hwBtnBoot() { return s_boot; }

uint8_t hwAxpBtnEvent() {
  uint8_t e = s_axpEvt;
  if (e == 0x04) s_axpEvt = 0;   // 0x02 already cleared by scanAxp
  return e;
}

const HwTouch& hwTouch() { return s_tp; }
bool hwTouchIrqPending() { return s_tpIrqFlag; }
