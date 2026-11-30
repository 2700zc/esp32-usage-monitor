#include "page_saver.h"
#include "hw/display.h"
#include <Arduino.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

// ─────────────────────────────────────────────────────────────────────────
// 版面（480×480）：整张测试卡画在半径 182 的圆盘里，圆外是灰底白格，四角一圈
// 纯色方块。自上而下（圆盘 y=70..410）：
//
//   70.. 87  圆的白色顶盖
//   87..122  红条，正中一块黑
//  126..150  多波群：黑白竖条，分四段变频
//  154..174  白格行：一格一格的白色方框
//  178..194  灰阶阶梯（黑 → 白 共 8 级）
//  198..286  时钟窗：黑底琥珀色七段数字 HH:MM:SS
//  290..328  彩条：灰、黄、青、绿、洋红、红、蓝
//  329..339  黑带
//  340..410  棋盘格（34px 方格，被圆裁成弧形）
//
// 时钟是这一页的主角：数字 36×68、笔画 7px，占据圆盘高度的 1/4，远看也一眼
// 能读。所有圆内内容都走 fillRows()：逐行按圆的半弦长裁剪，圆边是干净的弧线。
// ─────────────────────────────────────────────────────────────────────────
namespace {

constexpr int W  = 480;
constexpr int CX = W / 2;
constexpr int CY = W / 2;
constexpr int R  = 182;                 // 圆盘半径（屏宽的 0.76，比参考图再满一点）
constexpr int CARD_TOP = CY - R;        // 70
constexpr int CARD_BOT = CY + R;        // 410

constexpr int GRID      = 48;           // 背景格距
constexpr int GRID_LINE = 2;

// ── 圆盘里的条带 ──
constexpr int RED_Y0 = 87,  RED_Y1 = 122;   // 红条
constexpr int RED_BLK_X0 = 209, RED_BLK_X1 = 271;   // 红条中央的黑块
constexpr int BRST_Y0 = 126, BRST_Y1 = 150; // 多波群
constexpr int BRST_X0 = 120, BRST_X1 = 360;
constexpr int GRIDROW_Y0 = 154, GRIDROW_Y1 = 174;   // 白格行
constexpr int GRAY_Y0 = 178, GRAY_Y1 = 194;         // 灰阶
constexpr int BAR_Y0  = 290, BAR_Y1  = 328;         // 彩条
constexpr int CHK_Y0  = 340;                        // 棋盘格
constexpr int CHK_SQ  = 34;

// ── 时钟窗 ──
constexpr int CLK_X = 87, CLK_Y = 198;
constexpr int CLK_W = 306, CLK_H = 89;

// 七段数码：一个字 36×68，笔画 7px。比点阵字更"像钟"，同样的宽度能多出
// 一半的高度——时间要的就是远看也清楚。
constexpr int DW = 36, DH = 68, SEG_T = 7;
constexpr int COL_W = 14;               // 冒号格宽
constexpr int GAP   = 6;
constexpr uint16_t C_AMBER = 0xFD80;    // rgb(255,178,0)

bool     s_active = false;
uint32_t s_lastMs = 0;
char     s_shown[10] = "";              // 当前已画在屏上的 "HH:MM:SS"

inline uint16_t rgb565(int r, int g, int b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

const uint16_t C_WHITE = 0xFFFF;
const uint16_t C_BLACK = 0x0000;

// ── 圆内逐行填充 ──
int halfChord(int y) {
  const int dy = (y < CY) ? (CY - y) : (y - CY);
  if (dy >= R) return 0;
  const int v = R * R - dy * dy;
  return (int)(sqrtf((float)v) + 0.5f);
}

// 在 [x0,x1] × [y0,y1] 里填色，超出圆盘的部分按行裁掉；也接受横向再裁一刀。
void fillRows(int y0, int y1, uint16_t c, int x0 = -100000, int x1 = 100000) {
  uint16_t* fb = hwDisplayFrame();
  if (!fb) return;
  if (y0 < CARD_TOP) y0 = CARD_TOP;
  if (y1 > CARD_BOT) y1 = CARD_BOT;
  for (int y = y0; y <= y1; y++) {
    const int hc = halfChord(y);
    if (!hc) continue;
    int a = CX - hc, b = CX + hc;
    if (x0 > a) a = x0;
    if (x1 < b) b = x1;
    if (b < a) continue;
    uint16_t* p = fb + y * W;
    for (int x = a; x <= b; x++) p[x] = c;
  }
}

void fillRectRaw(int x0, int y0, int w, int h, uint16_t c) {
  uint16_t* fb = hwDisplayFrame();
  if (!fb) return;
  for (int y = y0; y < y0 + h; y++) {
    if (y < 0 || y >= W) continue;
    uint16_t* p = fb + y * W;
    for (int x = x0; x < x0 + w; x++) {
      if (x < 0 || x >= W) continue;
      p[x] = c;
    }
  }
}

// ── 背景：灰底 + 白格 ──
void drawBackdrop() {
  uint16_t* fb = hwDisplayFrame();
  if (!fb) return;
  const uint16_t bg   = rgb565(138, 138, 138);
  const uint16_t line = rgb565(238, 238, 238);

  for (int y = 0; y < W; y++) {
    uint16_t* p = fb + y * W;
    for (int x = 0; x < W; x++) p[x] = bg;
  }
  for (int k = 0; k <= W; k += GRID) {
    for (int i = 0; i < GRID_LINE; i++) {
      const int x = k + i;
      if (x < W)
        for (int y = 0; y < W; y++) fb[y * W + x] = line;
      const int yy = k + i;
      if (yy < W) {
        uint16_t* p = fb + yy * W;
        for (int x2 = 0; x2 < W; x2++) p[x2] = line;
      }
    }
  }
}

// ── 圆外一圈配色方块（参考图的位置）──
void drawChips() {
  constexpr int SQ = 40;
  // 圆盘放大后侧边只留 36px，色块往外挪一格，只让圆边轻轻压住 4px
  fillRectRaw(36, 46, SQ, SQ, rgb565(26, 168, 178));            // 左上 青
  fillRectRaw(W - 36 - SQ, 46, SQ, SQ, rgb565(140, 140, 20));   // 右上 橄榄
  fillRectRaw(36, 168, 28, 96, rgb565(58, 92, 214));            // 左   蓝
  fillRectRaw(W - 36 - 28, 168, 28, 96, rgb565(200, 106, 8));   // 右   橙
  fillRectRaw(36, 354, SQ, SQ, rgb565(222, 120, 150));          // 左下 粉
  fillRectRaw(W - 36 - SQ, 354, SQ, SQ, rgb565(72, 42, 205));   // 右下 靛
}

// ── 红条：整条铺红，正中挖一块黑（黑块在圆顶附近会被裁成梯形）──
void drawRedBand() {
  const uint16_t red = rgb565(210, 58, 18);
  fillRows(RED_Y0, RED_Y1, red);
  fillRows(RED_Y0, RED_Y1, C_BLACK, RED_BLK_X0, RED_BLK_X1);
}

// ── 多波群：四段黑白竖条，周期从 4px 递增到 13px ──
void drawBurst() {
  static const int PERIOD[4] = {4, 6, 9, 13};
  const int segW = (BRST_X1 - BRST_X0) / 4;
  for (int s = 0; s < 4; s++) {
    const int sx = BRST_X0 + s * segW;
    const int per = PERIOD[s];
    for (int i = 0; i + per <= segW; i += per) {
      const int x0 = sx + i;
      fillRows(BRST_Y0, BRST_Y1, C_WHITE, x0, x0 + per / 2 - 1);
    }
  }
}

// ── 白格行：上下两条横线 + 等距竖线，围成一排白方框 ──
void drawGridRow() {
  const uint16_t line = rgb565(238, 238, 238);
  const int hc = halfChord(GRIDROW_Y0);       // 用最窄那行定左右边界
  const int x0 = CX - hc, x1 = CX + hc;
  constexpr int STEP = 22;

  fillRows(GRIDROW_Y0, GRIDROW_Y1, C_BLACK);
  fillRows(GRIDROW_Y0, GRIDROW_Y0 + 1, line);
  fillRows(GRIDROW_Y1 - 1, GRIDROW_Y1, line);
  for (int x = x0; x <= x1; x += STEP) fillRows(GRIDROW_Y0, GRIDROW_Y1, line, x, x + 1);
}

// ── 灰阶：8 级，从黑到白，用最宽那行定步长（上沿会被圆裁掉一点）──
void drawGrayscale() {
  constexpr int N = 8;
  const int hc = halfChord(GRAY_Y1);
  const int x0 = CX - hc;
  const int w  = (2 * hc) / N;
  for (int i = 0; i < N; i++) {
    const int v = i * 255 / (N - 1);
    fillRows(GRAY_Y0, GRAY_Y1, rgb565(v, v, v), x0 + i * w, x0 + (i + 1) * w - 1);
  }
}

// ── 彩条：灰引条 + 黄青绿洋红红蓝，宽度按最窄行的弦长算，右侧留黑 ──
void drawColorBars() {
  static const uint16_t BARS[7] = {
    0xC618,  // 灰引条
    0xFFE0,  // 黄
    0x07FF,  // 青
    0x07E0,  // 绿
    0xF81F,  // 洋红
    0xF800,  // 红
    0x001F,  // 蓝
  };
  const int hc = halfChord(BAR_Y1);           // 最窄那一行
  const int x0 = CX - hc;
  const int bw = (2 * hc) / 7;
  fillRows(BAR_Y0, BAR_Y1, C_BLACK);
  for (int i = 0; i < 7; i++) fillRows(BAR_Y0, BAR_Y1, BARS[i], x0 + i * bw, x0 + (i + 1) * bw - 1);
}

// ── 棋盘格：34px 方格，横竖都按列铺满圆再裁边 ──
void drawChecker() {
  constexpr int COLS = 10;                    // 10×34 = 340，正好铺满圆盘直径
  const int xStart = CX - (COLS / 2) * CHK_SQ;
  for (int row = 0; CHK_Y0 + row * CHK_SQ <= CARD_BOT; row++) {
    const int y0 = CHK_Y0 + row * CHK_SQ;
    const int y1 = y0 + CHK_SQ - 1;
    for (int c = 0; c < COLS; c++) {
      const uint16_t col = ((row + c) & 1) ? C_BLACK : C_WHITE;
      const int x0 = xStart + c * CHK_SQ;
      fillRows(y0, y1, col, x0, x0 + CHK_SQ - 1);
    }
  }
}

// ── 时钟：七段数码 ──
// 段位：a=1(上) b=2(右上) c=4(右下) d=8(下) e=16(左下) f=32(左上) g=64(中)
void drawSegBar(int x, int y, int w, int h) {
  fillRectRaw(x, y, w, h, C_AMBER);
}

void drawDigit7(int x, int y, uint8_t mask) {
  const int hw  = DW - 2 * SEG_T;                    // 横段长度
  const int mid = y + DH / 2 - SEG_T / 2;            // 中横段的顶边
  if (mask & 1)  drawSegBar(x + SEG_T, y, hw, SEG_T);                       // a
  if (mask & 2)  drawSegBar(x + DW - SEG_T, y + SEG_T, SEG_T, mid - (y + SEG_T));  // b
  if (mask & 4)  drawSegBar(x + DW - SEG_T, mid + SEG_T, SEG_T,
                            (y + DH - SEG_T) - (mid + SEG_T));                // c
  if (mask & 8)  drawSegBar(x + SEG_T, y + DH - SEG_T, hw, SEG_T);          // d
  if (mask & 16) drawSegBar(x, mid + SEG_T, SEG_T,
                            (y + DH - SEG_T) - (mid + SEG_T));                // e
  if (mask & 32) drawSegBar(x, y + SEG_T, SEG_T, mid - (y + SEG_T));        // f
  if (mask & 64) drawSegBar(x + SEG_T, mid, hw, SEG_T);                     // g
}

uint8_t digitMask(char ch) {
  switch (ch) {
    case '0': return 63;
    case '1': return 6;
    case '2': return 91;
    case '3': return 79;
    case '4': return 102;
    case '5': return 109;
    case '6': return 125;
    case '7': return 7;
    case '8': return 127;
    case '9': return 111;
    default:  return 64;     // '-'：只剩中横段
  }
}

int textWidth(const char* s) {
  int w = 0;
  for (const char* p = s; *p; p++) w += ((*p == ':') ? COL_W : DW) + GAP;
  return w - GAP;
}

void drawClockText(const char* txt) {
  fillRows(CLK_Y, CLK_Y + CLK_H - 1, C_BLACK, CLK_X, CLK_X + CLK_W - 1);

  int x = CX - textWidth(txt) / 2;
  const int y = CLK_Y + (CLK_H - DH) / 2;

  for (const char* p = txt; *p; p++) {
    if (*p == ':') {
      drawSegBar(x + 4, y + 16, 8, 8);
      drawSegBar(x + 4, y + 44, 8, 8);
      x += COL_W + GAP;
      continue;
    }
    drawDigit7(x, y, digitMask(*p));
    x += DW + GAP;
  }
}

void formatClock(char* buf, size_t sz) {
  const time_t ts = time(nullptr);
  if (ts < 100000) {                    // 还没对时：别把 1970 显示成时间
    snprintf(buf, sz, "%s", "--:--:--");
    return;
  }
  struct tm lt;
  localtime_r(&ts, &lt);
  snprintf(buf, sz, "%02d:%02d:%02d", lt.tm_hour, lt.tm_min, lt.tm_sec);
}

void buildCard() {
  drawBackdrop();
  drawChips();
  fillRows(CARD_TOP, CARD_BOT, C_WHITE);    // 白色圆盘打底
  fillRows(RED_Y0, CHK_Y0 - 1, C_BLACK);    // 中段黑底，彩条/灰阶都压在上面
  drawRedBand();
  drawBurst();
  drawGridRow();
  drawGrayscale();
  drawColorBars();
  drawChecker();
}

}  // namespace

// ─────────────────────────────────────────────────────────────────────────
void saverPageEnter(uint32_t nowMs) {
  uint16_t* fb = hwDisplayFrame();
  if (!fb) return;

  buildCard();
  formatClock(s_shown, sizeof(s_shown));
  drawClockText(s_shown);
  hwDisplayPushFrame();

  s_lastMs = nowMs;
  s_active = true;
  Serial.printf("saver: enter (%s)\n", s_shown);
}

void saverPageExit() {
  if (!s_active) return;
  s_active = false;
  hwDisplayClearFrame();      // 版面画到了信箱区外，别的页面只覆盖中间 368×448
  Serial.println("saver: exit");
}

bool saverPageActive() { return s_active; }

void saverPageTick(uint32_t nowMs) {
  if (nowMs - s_lastMs < 100) return;   // 100ms 看一次表就够，秒一变就重画
  s_lastMs = nowMs;

  char txt[10];
  formatClock(txt, sizeof(txt));
  if (strcmp(txt, s_shown) == 0) return;
  strncpy(s_shown, txt, sizeof(s_shown) - 1);
  s_shown[sizeof(s_shown) - 1] = 0;

  drawClockText(s_shown);
  hwDisplayPushFrame();
}
