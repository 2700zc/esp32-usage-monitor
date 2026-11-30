#include "agent_face.h"

#include "agent_assets.h"
#include <Arduino_GFX_Library.h>
#include <esp_heap_caps.h>
#include <miniz.h>
#include <string.h>

namespace {
constexpr size_t kGlobalHeaderSize = 16;
constexpr size_t kClipHeaderSize = 32;
constexpr size_t kFrameIndexSize = 8;
constexpr size_t kFrameHeaderSize = 8;
constexpr uint8_t kAgentFaceFps = 15;
constexpr uint32_t kFrameIntervalMs = 1000 / kAgentFaceFps;

struct ClipInfo {
  const char* name;
  uint16_t frames;
  uint16_t startFrame;
  uint32_t offset;
  uint32_t size;
  uint32_t packedFrameSize;
};

struct FrameInfo {
  const uint8_t* data;
  uint32_t compressedSize;
  bool delta;
};

uint16_t readU16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t readU32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) |
         (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

const char* stateClip(const char* state) {
  if (state == nullptr) return nullptr;
  if (strcmp(state, "idle") == 0) return "idle";
  if (strcmp(state, "thinking") == 0) return "thinking";
  if (strcmp(state, "tool") == 0) return "working";
  if (strcmp(state, "waiting") == 0) return "waiting";
  if (strcmp(state, "done") == 0) return "finished";
  return nullptr;
}

bool nameEquals(const char* lhs, const char* rhs) {
  return strncmp(lhs, rhs, 15) == 0 && lhs[15] == '\0';
}

ClipInfo g_clips[8] = {};
uint8_t* g_packed = nullptr;
uint8_t* g_delta = nullptr;
uint16_t* g_rgb = nullptr;
uint16_t g_palette[16] = {};
int g_clipCount = 0;
int g_selected = -1;
int g_current = 0;
uint32_t g_packedSize = 0;
uint32_t g_nextFrameMs = 0;
bool g_reverse = false;
bool g_failed = false;
bool g_initialized = false;

int findClip(const char* name) {
  if (name == nullptr) return -1;
  for (int i = 0; i < g_clipCount; ++i) {
    if (nameEquals(g_clips[i].name, name)) return i;
  }
  return -1;
}

bool frameInfo(int frameIndex, FrameInfo* frame) {
  if (frame == nullptr || g_selected < 0 ||
      frameIndex < 0 || frameIndex >= g_clips[g_selected].frames) {
    return false;
  }
  const ClipInfo& clip = g_clips[g_selected];
  const size_t indexOffset = static_cast<size_t>(frameIndex) * kFrameIndexSize;
  if (indexOffset > clip.size || clip.size - indexOffset < kFrameIndexSize) return false;

  const uint8_t* index = kAgentFaceAtlas + clip.offset + indexOffset;
  const uint32_t recordOffset = readU32(index);
  const uint32_t sizeFlags = readU32(index + 4);
  const uint32_t compressedSize = sizeFlags & 0x7fffffffU;
  if (recordOffset > clip.size || clip.size - recordOffset < kFrameHeaderSize ||
      compressedSize > clip.size - recordOffset - kFrameHeaderSize) {
    return false;
  }

  const uint8_t* record = kAgentFaceAtlas + clip.offset + recordOffset;
  if (readU32(record) != compressedSize) return false;
  frame->data = record + kFrameHeaderSize;
  frame->compressedSize = compressedSize;
  frame->delta = (sizeFlags >> 31) != 0;
  return true;
}

bool decodeForward(const FrameInfo& frame) {
  if (frame.data == nullptr || frame.compressedSize == 0 ||
      g_packed == nullptr || g_delta == nullptr) {
    return false;
  }
  const size_t unpacked = tinfl_decompress_mem_to_mem(
      g_delta, g_packedSize, frame.data, frame.compressedSize,
                                             TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
  if (unpacked != g_packedSize) return false;

  if (frame.delta) {
    for (uint32_t i = 0; i < g_packedSize; ++i) g_packed[i] ^= g_delta[i];
  } else {
    memcpy(g_packed, g_delta, g_packedSize);
  }
  return true;
}

bool decodeBackward(const FrameInfo& frame) {
  if (!frame.delta || frame.data == nullptr || frame.compressedSize == 0 ||
      g_packed == nullptr || g_delta == nullptr) {
    return false;
  }
  const size_t unpacked = tinfl_decompress_mem_to_mem(
      g_delta, g_packedSize, frame.data, frame.compressedSize,
                                             TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
  if (unpacked != g_packedSize) return false;
  for (uint32_t i = 0; i < g_packedSize; ++i) g_packed[i] ^= g_delta[i];
  return true;
}

void expandRgb() {
  if (g_rgb == nullptr) return;
  for (uint32_t i = 0; i < g_packedSize; ++i) {
    const uint8_t pair = g_packed[i];
    g_rgb[i * 2] = g_palette[pair >> 4];
    g_rgb[i * 2 + 1] = g_palette[pair & 0x0f];
  }
}

bool rebuildCurrent() {
  const int target = g_current;
  g_current = 0;
  for (int i = 0; i <= target; ++i) {
    FrameInfo frame = {};
    if (!frameInfo(i, &frame) || !decodeForward(frame)) return false;
  }
  g_current = target;
  expandRgb();
  return true;
}

bool selectState(const char* state, uint32_t nowMs) {
  const int next = findClip(stateClip(state));
  if (next < 0) return false;
  if (next != g_selected) {
    g_selected = next;
    g_current = g_clips[next].startFrame;
    g_packedSize = g_clips[next].packedFrameSize;
    g_reverse = false;
    g_failed = false;
    if (!rebuildCurrent()) {
      g_failed = true;
      return false;
    }
    g_nextFrameMs = nowMs + kFrameIntervalMs;
  }
  return !g_failed;
}

bool advanceFrame() {
  if (g_selected < 0) return false;
  const ClipInfo& clip = g_clips[g_selected];

  if (!g_reverse) {
    if (g_current + 1 < clip.frames) {
      FrameInfo frame = {};
      if (!frameInfo(g_current + 1, &frame) || !decodeForward(frame)) {
        g_failed = true;
        return false;
      }
      ++g_current;
      return true;
    }
    g_reverse = true;
  }

  if (g_current > clip.startFrame) {
    FrameInfo frame = {};
    if (!frameInfo(g_current, &frame) || !decodeBackward(frame)) {
      g_failed = true;
      return false;
    }
    --g_current;
    return true;
  }
  g_reverse = false;
  return false;
}

void releaseBuffers() {
  free(g_packed);
  free(g_delta);
  free(g_rgb);
  g_packed = nullptr;
  g_delta = nullptr;
  g_rgb = nullptr;
}
}  // namespace

bool agentFaceInit() {
  if (g_initialized) return true;
  if (kAgentFaceAtlas == nullptr || kAgentFaceAtlasSize < kGlobalHeaderSize ||
      memcmp(kAgentFaceAtlas, "GBZ1", 4) != 0 ||
      readU16(kAgentFaceAtlas + 4) != 1 ||
      readU16(kAgentFaceAtlas + 6) != AGENT_FACE_SIZE ||
      readU16(kAgentFaceAtlas + 8) != AGENT_FACE_SIZE ||
      kAgentFaceAtlas[10] != kAgentFaceFps) {
    Serial.println("agentFace: invalid atlas metadata");
    return false;
  }

  g_clipCount = kAgentFaceAtlas[11];
  if (g_clipCount <= 0 || g_clipCount > static_cast<int>(sizeof(g_clips) / sizeof(g_clips[0]))) {
    Serial.println("agentFace: invalid clip count");
    return false;
  }
  const size_t tableEnd = kGlobalHeaderSize + static_cast<size_t>(g_clipCount) * kClipHeaderSize;
  if (tableEnd > kAgentFaceAtlasSize) {
    Serial.println("agentFace: truncated clip table");
    return false;
  }

  for (int i = 0; i < g_clipCount; ++i) {
    const uint8_t* header = kAgentFaceAtlas + kGlobalHeaderSize + i * kClipHeaderSize;
    ClipInfo& clip = g_clips[i];
    clip.name = reinterpret_cast<const char*>(header);
    clip.frames = readU16(header + 16);
    clip.startFrame = readU16(header + 18);
    clip.offset = readU32(header + 20);
    clip.size = readU32(header + 24);
    clip.packedFrameSize = readU32(header + 28);
    if (clip.frames == 0 || clip.startFrame >= clip.frames ||
        clip.offset < tableEnd || clip.offset > kAgentFaceAtlasSize ||
        clip.size > kAgentFaceAtlasSize - clip.offset ||
        clip.packedFrameSize != AGENT_FACE_SIZE * AGENT_FACE_SIZE / 2 ||
        static_cast<size_t>(clip.frames) * kFrameIndexSize > clip.size) {
      Serial.printf("agentFace: invalid clip %d\n", i);
      return false;
    }
  }

  for (const char* name : {"idle", "thinking", "working", "waiting", "finished"}) {
    if (findClip(name) < 0) {
      Serial.printf("agentFace: missing clip %s\n", name);
      return false;
    }
  }

  for (int i = 0; i < 16; ++i) {
    const uint16_t gray = static_cast<uint16_t>(i * 17);
    g_palette[i] = ((gray >> 3) << 11) | ((gray >> 2) << 5) | (gray >> 3);
  }

  g_packedSize = AGENT_FACE_SIZE * AGENT_FACE_SIZE / 2;
  g_packed = static_cast<uint8_t*>(heap_caps_malloc(g_packedSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  g_delta = static_cast<uint8_t*>(heap_caps_malloc(g_packedSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  g_rgb = static_cast<uint16_t*>(heap_caps_malloc(
      AGENT_FACE_SIZE * AGENT_FACE_SIZE * sizeof(uint16_t), MALLOC_CAP_SPIRAM));
  if (g_packed == nullptr || g_delta == nullptr || g_rgb == nullptr) {
    Serial.println("agentFace: PSRAM allocation failed");
    releaseBuffers();
    return false;
  }

  g_initialized = true;
  Serial.printf("agentFace: ready, %u clips, atlas=%u bytes, psram=%lu bytes\n",
                static_cast<unsigned>(g_clipCount),
                static_cast<unsigned>(kAgentFaceAtlasSize),
                static_cast<unsigned long>(g_packedSize * 2 + AGENT_FACE_SIZE * AGENT_FACE_SIZE * sizeof(uint16_t)));
  return true;
}

bool agentFaceCanRender(const char* state) {
  const int next = findClip(stateClip(state));
  // A failed clip keeps the text fallback, but changing state is allowed to
  // reset the decoder and recover without rebooting.
  return g_initialized && next >= 0 && (!g_failed || next != g_selected);
}

bool agentFaceDraw(Arduino_Canvas& canvas, int x, int y,
                   const char* state, uint32_t nowMs) {
  if (!agentFaceCanRender(state) || g_rgb == nullptr) return false;
  if (!selectState(state, nowMs)) return false;

  if (static_cast<int32_t>(nowMs - g_nextFrameMs) >= 0) {
    if (advanceFrame()) expandRgb();
    if (g_failed) return false;
    g_nextFrameMs += kFrameIntervalMs;
    if (static_cast<int32_t>(nowMs - g_nextFrameMs) >= static_cast<int32_t>(kFrameIntervalMs * 2)) {
      g_nextFrameMs = nowMs + kFrameIntervalMs;
    }
  }

  canvas.draw16bitRGBBitmap(x, y, g_rgb, AGENT_FACE_SIZE, AGENT_FACE_SIZE);
  return true;
}
