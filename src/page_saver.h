#pragma once
#include <stdint.h>

// 屏保页：电视测试卡（灰底白格 + 白圆盘 + 彩条 / 灰阶 / 棋盘格），屏幕正中
// 一块黑底时钟窗显示 HH:MM:SS。
//
// 整页自绘到 480×480 帧缓冲（同水波页，不做 2× 上采样）。静态版面只在进页面
// 时画一次，之后每秒只重画时钟窗里的数字再整帧推上去——测试卡本身不动，
// 没必要每秒重画二十多万像素。
//
// 时间取系统时钟（连上 WiFi 后 NTP 对时）；还没对过时显示 --:--:--。

void saverPageEnter(uint32_t nowMs);   // 进入页面：铺整张测试卡 + 画时钟
void saverPageExit();                  // 离开页面：清帧，别把格线留在别的页上
bool saverPageActive();                // 当前是否在屏保页
void saverPageTick(uint32_t nowMs);    // 秒变化时重画时钟窗 + 推屏
