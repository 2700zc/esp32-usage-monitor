// src/hw/display.h
#pragma once
#include <stdint.h>
#include <Arduino_GFX_Library.h>
#include "hw/pins.h"   // provides BOARD_HW_W, BOARD_HW_H, BOARD_SAFE_INSET

// 内容相对 R0（当前竖屏）的顺时针旋转角度。屏幕是方形，旋转只换扫描方向，
// 不改画布尺寸，也不触发重排。
enum class ScreenRot : uint8_t {
  R0   = 0,
  R90  = 1,
  R180 = 2,
  R270 = 3,
};

constexpr int HW_W       = BOARD_HW_W;
constexpr int HW_H       = BOARD_HW_H;

// Logical-canvas safe-draw region for the rounded/circular AMOLED bezel.
constexpr int SAFE_INSET = BOARD_SAFE_INSET;
constexpr int SAFE_L     = SAFE_INSET;
constexpr int SAFE_T     = SAFE_INSET;
constexpr int SAFE_R     = HW_W - SAFE_INSET;
constexpr int SAFE_B     = HW_H - SAFE_INSET;
constexpr int SAFE_W     = HW_W - 2 * SAFE_INSET;
constexpr int SAFE_H     = HW_H - 2 * SAFE_INSET;

bool hwDisplayInit();
void hwDisplayPush();
void hwDisplayBrightness(uint8_t lvl_0_4);
void hwDisplaySleep(bool off);
Arduino_Canvas* hwCanvas();

// ── 整页自绘（水波页用）──
// 480×480 RGB565 帧缓冲：自己画完调 hwDisplayPushFrame() 一次推上去，
// 不走 2× 上采样。和 hwDisplayPush() 共用同一块 PSRAM 缓冲。
uint16_t* hwDisplayFrame();
void hwDisplayClearFrame();
void hwDisplayPushFrame();

// 只在支持自动旋转的板型上生效；其他板型是 no-op / 恒为 R0。
ScreenRot hwDisplayGetRotation();
void hwDisplaySetRotation(ScreenRot r);

// ── 帧耗时实测（临时调试开关） ──
// 1 = hwDisplayPush 内累计「2× 上采样 / 整帧 blit」的耗时，串口打印分解。
// 量完改回 0 即恢复原样，运行时开销只剩几个 micros()。
#define PUSH_TIMING 0
#if PUSH_TIMING
void hwDisplayTimingReset();
void hwDisplayTimingPrint(const char* tag);
#endif
