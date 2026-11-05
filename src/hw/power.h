#pragma once
#include <stdint.h>

struct HwBattery {
  int   mV;          // battery voltage, millivolts
  int   mA;          // + discharging, − charging
  int   pct;         // 0..100, derived linearly from mV
  bool  usbPresent;  // VBUS > 4V
  bool  charging;
  int   tempC;
};

bool hwPowerInit();
HwBattery hwBattery();
void hwPowerOff();
// AXP2101 power-key IRQ helpers. Each call reads + clears the IRQ
// flag, returning true at most once per physical press. Use these
// instead of raw getIrqStatus() — the AXP register bit positions
// don't match the XPOWERS_PWR_BTN_* enum values.
bool hwAxpPekeyShortPress();
bool hwAxpPekeyLongPress();
// 2.16 的 PWR 键走原始边沿：negative = 按下，positive = 抬起。两个位都是
// 锁存的，一次读回并清状态；快速两连击不会被 PMIC 的「短按」判定合并。
bool hwAxpPekeyEdges(bool& pressed, bool& released);

#include <XPowersLib.h>
XPowersPMU* hwPmuRef();   // raw access for boards that need direct register / rail control
