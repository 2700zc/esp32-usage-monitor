// src/hw/pins.h
#pragma once

#if defined(BOARD_WAVESHARE_ESP32S3_TOUCH_AMOLED_1_8)
  #include "../boards/board_waveshare_esp32s3_touch_amoled_1_8.h"
#elif defined(BOARD_WAVESHARE_ESP32S3_TOUCH_AMOLED_1_75C)
  #include "../boards/board_waveshare_esp32s3_touch_amoled_1_75c.h"
#elif defined(BOARD_WAVESHARE_ESP32C6_TOUCH_AMOLED_2_16)
  #include "../boards/board_waveshare_esp32c6_touch_amoled_2_16.h"
#elif defined(BOARD_WAVESHARE_ESP32S3_TOUCH_AMOLED_2_16)
  #include "../boards/board_waveshare_esp32s3_touch_amoled_2_16.h"
#else
  #error "No board defined. Add -DBOARD_WAVESHARE_ESP32S3_TOUCH_AMOLED_1_8, _1_75C, _ESP32C6_TOUCH_AMOLED_2_16, or _ESP32S3_TOUCH_AMOLED_2_16 to build_flags in platformio.ini."
#endif

// 自动旋转是 2.16 方形屏特有的能力，其他板型默认关闭（矩形/圆形屏旋转会改变布局）
#ifndef BOARD_HAS_AUTO_ROTATE
  #define BOARD_HAS_AUTO_ROTATE 0
#endif

// PWR 键是否还要听 AXP2101 的 PKEY 短按中断（2.16 的 GPIO16 那一路在电池
// 供电时读不到按下，见 input.cpp）。其他板型的 PWR 走各自的键位，默认关闭。
#ifndef BOARD_PWR_KEY_VIA_AXP
  #define BOARD_PWR_KEY_VIA_AXP 0
#endif
