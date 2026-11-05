#pragma once
#include <stdint.h>

// 水波页：整页自绘到 480×480 帧缓冲（不做 2× 上采样，见 hwDisplayPushFrame）。
//
// 物理：一维浅水高度场（水面是一列列高度），水面永远垂直于「屏幕平面上的
// 重力分量」——所以倾斜、翻转机器时水会朝低处涌、撞壁、再荡回来。水位不是
// 写死的比例，而是按「多边形被半平面切出来的面积」二分反解，水量守恒。

bool waterPageInit();                  // 一次：生成水色渐变表
void waterPageEnter(uint32_t nowMs);   // 进入页面：清帧、铺底、注入初始扰动
void waterPageExit();                  // 离开页面：清帧，别把水残留在别的页上
bool waterPageActive();                // 当前是否在水波页
void waterPageTick(uint32_t nowMs);    // 推进模拟 + 推屏（内部限速）
