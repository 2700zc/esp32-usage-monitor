#include "page_water.h"
#include "hw/display.h"
#include "hw/imu.h"
#include <Arduino.h>
#include <math.h>

// ─────────────────────────────────────────────────────────────────────────
// 版面：水箱铺满面板，四周留 24px。水在箱内，水面永远垂直于「屏幕平面上的
// 重力」——屏幕本身不动，倾斜机器时是水在流，不是方框在转。
// ─────────────────────────────────────────────────────────────────────────
namespace {

// 调试：把加速度计原始值和换算后的重力方向打到串口，用来标定轴向。
// 标定完改回 0。
#define WATER_DEBUG 0

constexpr int W       = 480;                 // 帧缓冲边长
constexpr int TANK    = 432;                 // 水箱边长
constexpr int TANK_X0 = (W - TANK) / 2;
constexpr int TANK_Y0 = (W - TANK) / 2;
constexpr int TOP     = TANK_Y0 + 1;         // 水体可用区（让出 1px 边框）
constexpr int BOT     = TANK_Y0 + TANK - 2;
constexpr float CXf   = W * 0.5f;
constexpr float CYf   = W * 0.5f;
constexpr float HALF  = TANK * 0.5f;

constexpr float FILL_RATIO = 0.62f;
constexpr float WATER_AREA = FILL_RATIO * (float)TANK * (float)TANK;

// 波场：一列 2px，216 列。c≈260px/s，基频约 3.3s，慢一点更有"丝滑"感。
constexpr int   SIM      = TANK / 2;
constexpr float DX       = 2.0f;
constexpr float WAVE_K   = 67600.0f / (DX * DX);
constexpr float WAVE_DAMP = 0.7f;
constexpr float VISC     = 0.07f;
constexpr float MAX_ETA  = 130.0f;
constexpr float AMBIENT  = 26.0f;
constexpr float DRIVE_A  = 0.22f;            // 倾角角加速度 → 甩浪
constexpr float DRIVE_W  = 0.07f;            // 倾角角速度 → 贴壁
constexpr float LEVEL_K  = 170.0f;
constexpr float LEVEL_D  = 24.0f;
constexpr float STEP_S   = 1.0f / 240.0f;
constexpr uint32_t FRAME_MIN_MS = 33;        // 推屏限速 ~30fps
constexpr uint32_t IMU_MS       = 16;        // 加速度计采样节流

// ── 状态 ──
uint16_t s_lut[W];              // 水深渐变（屏幕 y 方向固定色）
uint16_t s_edgeCol;             // 水箱边框色

float s_eta[SIM], s_vel[SIM], s_tmp[SIM];
bool  s_active   = false;

float s_gx = 0.0f, s_gy = 1.0f;       // 画布坐标里的重力方向（单位向量）
float s_gxPrev = 0.0f, s_gyPrev = 1.0f;
float s_tiltW = 0.0f, s_tiltA = 0.0f; // 水面倾角角速度/角加速度
float s_tiltWPrev = 0.0f;
float s_level = 0.0f, s_levelV = 0.0f;
float s_acc = 0.0f;                   // 定步长累加器
float s_time = 0.0f;

// 小船：位置在画布坐标，贴着水面漂，船身跟着波面坡度倾斜
struct Boat {
  float x = CXf - 90.0f;
  float y = CYf;
  float vx = 0.0f;
  float tilt = 0.0f;
};
Boat s_boat;
bool s_boatValid = false;
void stepBoat(float dt);   // stepSim 末尾推进小船，定义在后文

uint32_t s_lastMs = 0, s_lastPushMs = 0, s_lastImuMs = 0;

// ── 颜色 ──
uint16_t rgb565(int r, int g, int b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

// ── 几何：半平面 gx*X+gy*Y > c 与方箱的交集面积 ──
float areaBelow(float c) {
  static const float PX[4] = { -HALF, HALF, HALF, -HALF };
  static const float PY[4] = { -HALF, -HALF, HALF, HALF };
  float d[4];
  for (int i = 0; i < 4; i++) d[i] = s_gx * PX[i] + s_gy * PY[i] - c;

  float cx[8], cy[8];
  int n = 0;
  for (int i = 0; i < 4; i++) {
    const int j = (i + 1) & 3;
    if (d[i] > 0) { cx[n] = PX[i]; cy[n] = PY[i]; n++; }
    if ((d[i] > 0) != (d[j] > 0)) {
      const float t = d[i] / (d[i] - d[j]);
      cx[n] = PX[i] + (PX[j] - PX[i]) * t;
      cy[n] = PY[i] + (PY[j] - PY[i]) * t;
      n++;
    }
  }
  if (n < 3) return 0.0f;
  float a = 0.0f;
  for (int i = 0; i < n; i++) {
    const int j = (i + 1) % n;
    a += cx[i] * cy[j] - cx[j] * cy[i];
  }
  return fabsf(a) * 0.5f;
}

// 面积随 c 单调递减 → 二分反解出「水量刚好守恒」的水面位置
float solveLevel() {
  const float span = HALF * (fabsf(s_gx) + fabsf(s_gy)) + 2.0f;
  float lo = -span, hi = span;
  for (int i = 0; i < 22; i++) {
    const float m = (lo + hi) * 0.5f;
    if (areaBelow(m) > WATER_AREA) lo = m; else hi = m;
  }
  return (lo + hi) * 0.5f;
}

// ── 重力：加速度计 → 画布坐标里的重力方向 ──
void updateGravity(uint32_t nowMs) {
  float ax = 0, ay = 0, az = 0;
  if (!hwImuReadAccel(&ax, &ay, &az)) return;

  // QMI8658 轴向：+y 指屏幕上方（竖屏实测 ay≈+0.9 ✓），但 x 轴是镜像的——
  // 实测「往左倾、水却偏到右边」，所以 x 取反。镜像必须在面板坐标系里做
  // （就是这里），换到画布坐标再翻会随屏幕旋转变成上下反。
  float gx = -ax, gy = ay;

  // 屏幕当前旋转：内容转了 k×90°，要把面板坐标转回画布坐标。
  // 方向实测过：最早用 R(-90°) 每步，横屏时水位整体翻 180°（飘到上面）；
  // 换成 R(+90°) 每步才对——和 ROT_MADCTL 注释里"方向标反过一次"是同一类坑。
  for (int k = (int)hwDisplayGetRotation(); k > 0; k--) {
    const float t = gx;
    gx = -gy;
    gy = t;
  }

  const float mag = sqrtf(gx * gx + gy * gy);
  // 平放时平面内重力趋近 0、方向没有意义：平滑退回「水平」，不然会乱抖
  float w = (mag - 0.08f) / 0.27f;
  if (w < 0.0f) w = 0.0f;
  else if (w > 1.0f) w = 1.0f;
  float tx = 0.0f, ty = 1.0f;
  if (mag > 1e-4f) {
    tx = (gx / mag) * w;
    ty = (gy / mag) * w + (1.0f - w);
  }
  const float inv = 1.0f / sqrtf(tx * tx + ty * ty);
  tx *= inv;
  ty *= inv;

  // 一阶低通：压掉加速度计噪声，也让水看起来更黏
  const uint32_t dtMs = (nowMs - s_lastImuMs) ? (nowMs - s_lastImuMs) : 1;
  s_lastImuMs = nowMs;
  const float k = 1.0f - expf(-(float)dtMs / 70.0f);
  s_gx += (tx - s_gx) * k;
  s_gy += (ty - s_gy) * k;

  // 水面倾角的变化率必须按「IMU 采样周期」算：按 240Hz 的模拟步长差分，
  // 一次采样变动会被摊成一个巨大的角速度尖峰，水会被凭空甩飞。
  const float dtS = (float)dtMs / 1000.0f;
  const float cross = s_gxPrev * s_gy - s_gyPrev * s_gx;   // ≈ sin(Δφ)
  s_gxPrev = s_gx;
  s_gyPrev = s_gy;
  const float wr = cross / dtS;
  float a = (wr - s_tiltWPrev) / dtS;
  s_tiltWPrev = wr;
  if (a > 120.0f) a = 120.0f;
  else if (a < -120.0f) a = -120.0f;
  s_tiltW = wr;
  s_tiltA += (a - s_tiltA) * 0.35f;

#if WATER_DEBUG
  static uint32_t s_dbgMs = 0;
  if (nowMs - s_dbgMs >= 400) {
    s_dbgMs = nowMs;
    Serial.printf("[water] ax=%+.2f ay=%+.2f az=%+.2f rot=%d g=(%+.2f,%+.2f)\n",
                  ax, ay, az, (int)hwDisplayGetRotation(), s_gx, s_gy);
  }
#endif
}

// ── 波场 ──
void stepSim(float dt) {
  s_time += dt;

  const float force = -(s_tiltA * DRIVE_A + s_tiltW * DRIVE_W);

  // 第一遍：只用上一时刻的水面算加速度（同一趟里改 eta 会发散）
  for (int i = 0; i < SIM; i++) {
    const float X = (i + 0.5f) * DX - HALF;
    const float nl = (i > 0) ? s_eta[i - 1] : s_eta[i + 1];
    const float nr = (i < SIM - 1) ? s_eta[i + 1] : s_eta[i - 1];
    float a = WAVE_K * (nl + nr - 2.0f * s_eta[i]) - WAVE_DAMP * s_vel[i];
    a += force * X;
    a += (sinf(s_time * 1.9f + X * 0.021f) * 0.7f +
          sinf(s_time * 1.15f - X * 0.010f + 1.7f) * 0.5f) * AMBIENT;
    s_vel[i] += a * dt;
    if (s_vel[i] > 3000.0f) s_vel[i] = 3000.0f;
    else if (s_vel[i] < -3000.0f) s_vel[i] = -3000.0f;
  }
  for (int i = 0; i < SIM; i++) s_eta[i] += s_vel[i] * dt;

  // 粘滞（压掉网格噪点）
  for (int i = 1; i < SIM - 1; i++)
    s_tmp[i] = s_eta[i] + VISC * (s_eta[i - 1] + s_eta[i + 1] - 2.0f * s_eta[i]);
  for (int i = 1; i < SIM - 1; i++) s_eta[i] = s_tmp[i];

  // 水位弹簧：几何水位一变（倾斜/连点），水要"咕嘟"一下才到位
  const float target = solveLevel();
  const float la = (target - s_level) * LEVEL_K - s_levelV * LEVEL_D;
  s_levelV += la * dt;
  s_level += s_levelV * dt;

  // 去掉均值 → 水量守恒
  float sum = 0.0f;
  for (int i = 0; i < SIM; i++) sum += s_eta[i];
  const float mean = sum / SIM;
  for (int i = 0; i < SIM; i++) s_eta[i] -= mean;

  // 限幅
  float mx = 0.0f;
  for (int i = 0; i < SIM; i++) { const float v = fabsf(s_eta[i]); if (v > mx) mx = v; }
  if (mx > MAX_ETA) {
    const float k = MAX_ETA / mx;
    for (int i = 0; i < SIM; i++) s_eta[i] *= k;
  }

  stepBoat(dt);
}

// ── 小船：水面采样与漂移 ──
float waterGy() {
  return (s_gy >= 0.0f) ? fmaxf(s_gy, 1e-3f) : fminf(s_gy, -1e-3f);
}

// 与 render() 同一条水面公式，列间插值，船不会随 2px 网格一跳一跳
float surfaceYAt(float x) {
  const float X = x - CXf;
  const float u = (x - TANK_X0) / DX;
  int c0 = (int)u;
  if (c0 < 0) c0 = 0;
  if (c0 > SIM - 1) c0 = SIM - 1;
  const int c1 = (c0 + 1 < SIM) ? c0 + 1 : c0;
  const float f = u - (float)c0;
  const float eta = s_eta[c0] + (s_eta[c1] - s_eta[c0]) * f;
  return CYf + (s_level - s_gx * X) / waterGy() + eta;
}

void stepBoat(float dt) {
  const float gy = waterGy();
  const float w = 40.0f;               // 大船取更宽的坡度窗
  float slope = (surfaceYAt(s_boat.x + w) - surfaceYAt(s_boat.x - w)) / (2.0f * w);
  slope = fmaxf(-4.0f, fminf(4.0f, slope));
  const float here = surfaceYAt(s_boat.x);
  const float plane = CYf + (s_level - s_gx * (s_boat.x - CXf)) / gy;
  const float eta = here - plane;   // 局部浪高：波峰推一把，波谷带回来

  // 水面被甩出箱体（机器近乎竖直或极端倾斜）或船顶/船底顶到箱壁时先收起来
  const bool okTop = (s_gy > 0.0f) ? (here - 58.0f >= TOP) : (here - 14.0f >= TOP);
  const bool okBot = (s_gy > 0.0f) ? (here + 14.0f <= BOT) : (here + 58.0f <= BOT);
  if (!(here > -1e6f && here < 1e6f) || !okTop || !okBot) {
    s_boat.x = CXf;
    s_boat.vx = 0.0f;
    s_boat.tilt = 0.0f;
    s_boatValid = false;
    return;
  }
  s_boatValid = true;

  // 箱体本身不转，原型里靠角速度搅动的那一项在这里没有对应量，故意不加；
  // 只跟着局部浪高、波面坡度和一阵慢慢变向的风走。
  float ax = eta * 0.20f - slope * 12.0f;
  ax += 5.0f * sinf(s_time * 0.3f) + 3.0f * sinf(s_time * 0.11f + 1.3f);

  s_boat.vx = fmaxf(-22.0f, fminf(22.0f, (s_boat.vx + ax * dt) * expf(-0.65f * dt)));
  s_boat.x += s_boat.vx * dt;

  // 软壁：靠岸时被水推回来，不出水箱
  const float left = TANK_X0 + 70.0f;
  const float right = TANK_X0 + TANK - 70.0f;
  if (s_boat.x < left) s_boat.vx += (left - s_boat.x) * 2.4f * dt;
  else if (s_boat.x > right) s_boat.vx -= (s_boat.x - right) * 2.4f * dt;
  s_boat.x = fmaxf(left, fminf(right, s_boat.x));

  const float target = fmaxf(-0.14f, fminf(0.14f, atanf(slope)));
  s_boat.tilt += (target - s_boat.tilt) * (1.0f - expf(-6.0f * dt));
  s_boat.y = surfaceYAt(s_boat.x) + ((s_gy > 0.0f) ? -2.0f : 2.0f);   // 船底压进水里 2px
}

// ── 绘制 ──
void paintRun(int x, int y0, int y1, bool water) {
  if (y1 < y0) return;
  if (y0 < TOP) y0 = TOP;
  if (y1 > BOT) y1 = BOT;
  if (y1 < y0) return;
  uint16_t* p = hwDisplayFrame() + x;
  if (water) {
    for (int y = y0; y <= y1; y++) p[y * W] = s_lut[y];
  } else {
    for (int y = y0; y <= y1; y++) p[y * W] = 0x0000;
  }
}

void drawBorder() {
  uint16_t* fb = hwDisplayFrame();
  for (int x = TANK_X0; x < TANK_X0 + TANK; x++) {
    fb[TANK_Y0 * W + x] = s_edgeCol;
    fb[(TANK_Y0 + TANK - 1) * W + x] = s_edgeCol;
  }
  for (int y = TANK_Y0; y < TANK_Y0 + TANK; y++) {
    fb[y * W + TANK_X0] = s_edgeCol;
    fb[y * W + TANK_X0 + TANK - 1] = s_edgeCol;
  }
}

// 水色表：从箱顶的浅蓝到箱底的深蓝，固定不变——水面动、水体颜色不动
void buildLut() {
  struct Stop { float t; int r, g, b; };
  static const Stop STOPS[] = {
    { 0.00f, 132, 222, 255 },
    { 0.14f,  64, 174, 242 },
    { 0.42f,  30, 118, 220 },
    { 0.72f,  16,  66, 168 },
    { 1.00f,   8,  32, 104 },
  };
  const int N = (int)(sizeof(STOPS) / sizeof(STOPS[0]));
  for (int y = 0; y < W; y++) {
    float t = (float)(y - TANK_Y0) / (float)TANK;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    int i = 0;
    while (i < N - 2 && t > STOPS[i + 1].t) i++;
    const float f = (t - STOPS[i].t) / (STOPS[i + 1].t - STOPS[i].t);
    const int r = STOPS[i].r + (int)((STOPS[i + 1].r - STOPS[i].r) * f);
    const int g = STOPS[i].g + (int)((STOPS[i + 1].g - STOPS[i].g) * f);
    const int b = STOPS[i].b + (int)((STOPS[i + 1].b - STOPS[i].b) * f);
    s_lut[y] = rgb565(r, g, b);
  }
  s_edgeCol = rgb565(46, 82, 118);
}

inline void putPixelRaw(int x, int y, uint16_t c) {
  if (x < 0 || x >= W || y < 0 || y >= W) return;
  hwDisplayFrame()[y * W + x] = c;
}

// 船的像素不许越过水箱内区（putPixelRaw 只钳整屏）
inline void boatPixel(int x, int y, uint16_t c) {
  if (x < TANK_X0 + 1 || x > TANK_X0 + TANK - 2 || y < TOP || y > BOT) return;
  putPixelRaw(x, y, c);
}

// ── 小船绘制：本地坐标先旋转再写帧缓冲 ──
void boatPoint(float lx, float ly, int& ox, int& oy) {
  // 倒置握持（s_gy<0，水在水面线上方）时把船整体上下镜像，
  // 角度也跟着取反，船底始终朝向水所在的一侧。
  const float my = (s_gy > 0.0f) ? 1.0f : -1.0f;
  const float a = s_boat.tilt * my;
  const float c = cosf(a), s = sinf(a);
  const float yy = ly * my;
  ox = (int)lroundf(s_boat.x + lx * c - yy * s);
  oy = (int)lroundf(s_boat.y + lx * s + yy * c);
}

bool inPoly(int px, int py, const int* xs, const int* ys, int n) {
  bool inside = false;
  for (int i = 0, j = n - 1; i < n; j = i++) {
    if (((ys[i] > py) != (ys[j] > py)) &&
        (px < (xs[j] - xs[i]) * (py - ys[i]) / (ys[j] - ys[i]) + xs[i])) {
      inside = !inside;
    }
  }
  return inside;
}

void boatPoly(const float* lx, const float* ly, int n, uint16_t col) {
  int xs[12], ys[12];   // 船体最多用 8 个点
  int x0 = W, x1 = -1, y0 = W, y1 = -1;
  for (int i = 0; i < n; i++) {
    boatPoint(lx[i], ly[i], xs[i], ys[i]);
    if (xs[i] < x0) x0 = xs[i];
    if (xs[i] > x1) x1 = xs[i];
    if (ys[i] < y0) y0 = ys[i];
    if (ys[i] > y1) y1 = ys[i];
  }
  if (x0 < TANK_X0 + 1) x0 = TANK_X0 + 1;
  if (x1 > TANK_X0 + TANK - 2) x1 = TANK_X0 + TANK - 2;
  if (y0 < TOP) y0 = TOP;
  if (y1 > BOT) y1 = BOT;
  for (int y = y0; y <= y1; y++) {
    for (int x = x0; x <= x1; x++) {
      if (inPoly(x, y, xs, ys, n)) boatPixel(x, y, col);
    }
  }
}

void boatLine(float ax, float ay, float bx, float by, uint16_t col) {
  int x0, y0, x1, y1;
  boatPoint(ax, ay, x0, y0);
  boatPoint(bx, by, x1, y1);
  const int dx = abs(x1 - x0), dy = -abs(y1 - y0);
  const int sx = (x0 < x1) ? 1 : -1, sy = (y0 < y1) ? 1 : -1;
  int err = dx + dy;
  for (;;) {
    boatPixel(x0, y0, col);
    if (x0 == x1 && y0 == y1) break;
    const int e2 = 2 * err;
    if (e2 >= dy) { err += dy; x0 += sx; }
    if (e2 <= dx) { err += dx; y0 += sy; }
  }
}

// 小船倒影：压扁的深色剪影贴在水面下，另加几道被船扰动的水纹
void drawBoatReflection() {
  if (s_gy <= 0.0f) return;    // 倒置握持时不做倒影（水在上方，镜像船身已处理）
  const int yc = (int)lroundf(surfaceYAt(s_boat.x));
  const uint16_t col = rgb565(64, 132, 188);
  for (int dy = 6; dy <= 20; dy++) {
    const float t = (float)(dy - 6) / 14.0f;
    const int half = (int)(48.0f * (1.0f - 0.45f * t));
    const int y = yc + dy;
    for (int x = (int)s_boat.x - half; x <= (int)s_boat.x + half; x += 2) {
      if (y > surfaceYAt(x) + 2.0f) boatPixel(x, y, col);
    }
  }
}

void fillBoatRect(float x0, float y0, float x1, float y1, uint16_t c) {
  const float lx[] = { x0, x1, x1, x0 };
  const float ly[] = { y0, y0, y1, y1 };
  boatPoly(lx, ly, 4, c);
}

// 四烟囱邮轮：白色上层建筑 + 深海军蓝船体 + 金色水线
void drawBoat() {
  drawBoatReflection();

  const uint16_t white  = 0xFFFF;
  const uint16_t cream  = rgb565(238, 226, 196);
  const uint16_t gold   = rgb565(226, 190, 96);
  const uint16_t navy   = rgb565(10, 30, 58);
  const uint16_t deck   = rgb565(112, 166, 208);
  const uint16_t win    = rgb565(34, 68, 100);
  const uint16_t orange = rgb565(214, 132, 72);

  // 船体上层（水线以上）
  {
    const float lx[] = { -56, 50, 50, -54 };
    const float ly[] = {  -8, -8,  0,   0 };
    boatPoly(lx, ly, 4, white);
  }
  // 水线以下：深海军蓝
  {
    const float lx[] = { -54, 50, 50, 46, 38, -42, -49 };
    const float ly[] = {   0,  0,  3,  9, 13,  11,   6 };
    boatPoly(lx, ly, 7, navy);
  }
  // 金色水线
  {
    const float lx[] = { -55, 50, 50, -55 };
    const float ly[] = {  -1, -1,  2,   2 };
    boatPoly(lx, ly, 4, gold);
  }
  boatLine(-54, -8, 48, -8, deck);

  // 下层甲板室 + 舷窗
  fillBoatRect(-40, -24, 40, -8, white);
  for (int x = -36; x <= 34; x += 6) {
    if (x > -14 && x < 14) continue;
    fillBoatRect((float)x, -16, (float)x + 2, -14, win);
  }
  // 上层甲板室
  fillBoatRect(-30, -33, 32, -24, white);
  for (int x = -26; x <= 28; x += 6) fillBoatRect((float)x, -29, (float)x + 2, -27, win);
  // 驾驶台
  fillBoatRect(-34, -39, -16, -33, white);
  fillBoatRect(-33, -37, -17, -35, win);

  // 四根烟囱：奶白筒身 + 黑顶
  for (int k = 0; k < 4; k++) {
    const float fx = -24.0f + k * 18.0f;
    {
      const float lx[] = { fx - 4, fx + 4, fx + 7, fx - 1 };
      const float ly[] = { -36, -36, -54, -54 };
      boatPoly(lx, ly, 4, cream);
    }
    {
      const float lx[] = { fx - 2.2f, fx + 5.8f, fx + 7, fx - 1 };
      const float ly[] = { -47, -47, -54, -54 };
      boatPoly(lx, ly, 4, rgb565(24, 28, 34));
    }
  }

  // 前后桅杆
  boatLine(-46, -8, -46, -44, white);
  boatLine(-50, -40, -42, -40, white);
  boatLine(42, -8, 42, -38, white);
  boatLine(38, -34, 46, -34, white);

  // 救生艇
  for (int k = 0; k < 5; k++) {
    const float x = -28.0f + k * 11.0f;
    fillBoatRect(x, -22, x + 5, -20, orange);
  }

  // 船头浪花
  boatLine(-54, 2, -44, 4, rgb565(232, 250, 255));

  // 尾迹：跟着行进方向留在船后
  const int dir = (s_boat.vx >= 0.0f) ? -1 : 1;
  for (int k = 0; k < 2; k++) {
    boatLine(dir * (56 + k * 7), 2.0f + k, dir * (66 + k * 7), 2.0f + k, deck);
  }
}

// ── 屏上读数：角度大字 + 重力方向小表盘 ──
// 5×7 点阵数字（0-9）+ 负号，按倍数放大画在原生分辨率上，倾斜着也看得清。
const uint8_t GLYPH57[11][7] = {
  {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E},  // 0
  {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},  // 1
  {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F},  // 2
  {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E},  // 3
  {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02},  // 4
  {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},  // 5
  {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E},  // 6
  {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},  // 7
  {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E},  // 8
  {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},  // 9
  {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00},  // -
};
const uint8_t RING5[5] = {0x0E, 0x11, 0x11, 0x11, 0x0E};   // 度符号

void blitBits(int x, int y, const uint8_t* rows, int nrow, int sc, uint16_t col) {
  uint16_t* fb = hwDisplayFrame();
  for (int r = 0; r < nrow; r++) {
    const uint8_t bits = rows[r];
    for (int c = 0; c < 5; c++) {
      if (!(bits & (0x10 >> c))) continue;
      const int px = x + c * sc, py = y + r * sc;
      for (int dy = 0; dy < sc; dy++) {
        uint16_t* p = fb + (py + dy) * W + px;
        for (int dx = 0; dx < sc; dx++) p[dx] = col;
      }
    }
  }
}

void fillRectAt(int x0, int y0, int w, int h, uint16_t c) {
  uint16_t* fb = hwDisplayFrame();
  for (int y = y0; y < y0 + h; y++)
    for (int x = x0; x < x0 + w; x++) fb[y * W + x] = c;
}

void drawHud() {
  const uint16_t fg  = rgb565(232, 248, 255);
  const uint16_t bg  = rgb565(6, 12, 22);
  const uint16_t dim = rgb565(92, 134, 172);

  // 倾角：画布坐标里重力方向的极角。0° = 水平，正 = 右侧下沉。
  int deg = (int)lroundf(atan2f(s_gx, s_gy) * 57.29578f);
  if (deg > 180) deg = 180;
  if (deg < -180) deg = -180;

  char txt[8];
  snprintf(txt, sizeof(txt), "%d", deg);
  const int nch = (int)strlen(txt);
  const int sc = 5, gw = 5 * sc, gap = 4, dm = 15;
  const int tw = nch * gw + (nch - 1) * gap + gap + dm;

  const int bx = 452 - tw - 14;
  const int by = 28;
  fillRectAt(bx, by, tw + 14, 7 * sc + 14, bg);

  int x = bx + 7;
  const int y = by + 7;
  for (int i = 0; i < nch; i++) {
    const char ch = txt[i];
    const int gi = (ch == '-') ? 10 : (ch - '0');
    if (gi >= 0 && gi <= 10) blitBits(x, y, GLYPH57[gi], 7, sc, fg);
    x += gw + gap;
  }
  blitBits(x, y, RING5, 5, 3, fg);

  // 小表盘：指针指向画布坐标里的重力方向，和实际倾斜方向一对一，好核对
  const int cx = 452 - 26;
  const int cy = by + 7 * sc + 14 + 30;
  for (int dy = -22; dy <= 22; dy++) {
    for (int dx = -22; dx <= 22; dx++) {
      const int d2 = dx * dx + dy * dy;
      if (d2 <= 22 * 22 && d2 >= 20 * 20) putPixelRaw(cx + dx, cy + dy, dim);
    }
  }
  for (int t = 2; t <= 19; t++) {
    putPixelRaw(cx + (int)lroundf(s_gx * t), cy + (int)lroundf(s_gy * t), fg);
  }
  putPixelRaw(cx, cy, fg);
}

void render() {
  // gy 可能接近 0（机器横过来，水面接近竖直）：限一下幅，靠钳位把列判成满/空。
  // 与 surfaceYAt() 共用同一个钳位，船和水面才不会算在两个坐标系里。
  const float gy = waterGy();
  const bool below = (gy > 0.0f);

  for (int col = 0; col < TANK; col++) {
    const int x = TANK_X0 + col;
    const float X = (float)x - CXf;

    // 相邻模拟列之间线性插值，避免 2px 台阶
    const float u = (float)col / DX;
    int c0 = (int)u;
    if (c0 < 0) c0 = 0;
    if (c0 > SIM - 1) c0 = SIM - 1;
    const int c1 = (c0 + 1 < SIM) ? c0 + 1 : c0;
    const float f = u - (float)c0;
    const float eta = s_eta[c0] + (s_eta[c1] - s_eta[c0]) * f;

    const float yf = CYf + (s_level - s_gx * X) / gy + eta;

    int a, b;
    if (below) {
      a = (int)floorf(yf + 0.5f);
      b = BOT;
    } else {
      a = TOP;
      b = (int)ceilf(yf) - 1;
    }
    if (a < TOP) a = TOP;
    if (a > BOT + 1) a = BOT + 1;
    if (b > BOT) b = BOT;
    if (b < TOP - 1) b = TOP - 1;

    // 整列重画：上面空气、中间水、下面空气。
    // 用"增量重绘"（只补新旧水线之间的条带）在重力接近水平时（gy→0，整列
    // 会在全满/全空之间跳）两条修补规则会互相覆盖，留下残影，这里直接全画。
    paintRun(x, TOP, a - 1, false);
    paintRun(x, a, b, true);
    paintRun(x, b + 1, BOT, false);
  }

  if (s_boatValid) drawBoat();   // 小船压在水面上，读数仍画在最上层
  drawHud();      // 角度读数和小表盘画在最上层
}

}  // namespace

// ─────────────────────────────────────────────────────────────────────────
bool waterPageInit() {
  buildLut();
  return true;
}

void waterPageEnter(uint32_t nowMs) {
  uint16_t* fb = hwDisplayFrame();
  if (!fb) return;
  hwDisplayClearFrame();
  drawBorder();

  for (int i = 0; i < SIM; i++) { s_eta[i] = 0.0f; s_vel[i] = 0.0f; }
  s_acc = 0.0f;
  s_levelV = 0.0f;
  s_tiltA = s_tiltW = s_tiltWPrev = 0.0f;
  s_gxPrev = s_gx;
  s_gyPrev = s_gy;

  // 几何水位先算准，再把弹簧压到目标上，免得进页面先"掉"一下
  s_level = solveLevel();
  s_levelV = 0.0f;

  s_boat.x = CXf - 90.0f;
  s_boat.vx = 0.0f;
  s_boat.tilt = 0.0f;
  s_boat.y = surfaceYAt(s_boat.x) - 2.0f;
  s_boatValid = false;   // 等第一次 stepBoat 算出水面再显示

  // 进页面给水面几下扰动，一进去就在荡
  for (int k = 0; k < 3; k++) s_vel[2 + (rand() % (SIM - 4))] += (float)((rand() % 200) - 100);

  s_lastMs = nowMs;
  s_lastImuMs = nowMs;
  s_lastPushMs = 0;
  s_active = true;
  Serial.println("water: enter");
}

void waterPageExit() {
  if (!s_active) return;
  s_active = false;
  hwDisplayClearFrame();       // 把水擦干净，别的页面只覆盖中间 368×448
  Serial.println("water: exit");
}

bool waterPageActive() { return s_active; }

void waterPageTick(uint32_t nowMs) {
  uint32_t dtMs = nowMs - s_lastMs;
  if (dtMs > 120) dtMs = 120;          // 卡顿后不要追帧
  s_lastMs = nowMs;

  if (nowMs - s_lastImuMs >= IMU_MS) updateGravity(nowMs);

  s_acc += (float)dtMs / 1000.0f;
  int guard = 0;
  while (s_acc >= STEP_S && guard++ < 24) {
    stepSim(STEP_S);
    s_acc -= STEP_S;
  }

  if (nowMs - s_lastPushMs < FRAME_MIN_MS) return;
  s_lastPushMs = nowMs;
  render();
  hwDisplayPushFrame();
}
