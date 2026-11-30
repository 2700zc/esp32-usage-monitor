#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

class Arduino_Canvas;

constexpr uint16_t AGENT_FACE_SIZE = 160;

// Embeds the five personal-debugging GrokBot clips and prepares PSRAM buffers.
bool agentFaceInit();

// True only for a known state with a successfully initialized player.
bool agentFaceCanRender(const char* state);

// Selects the clip for state, advances at most one frame, and draws it into the
// existing logical canvas. Returns false so the caller can keep its text UI.
bool agentFaceDraw(Arduino_Canvas& canvas, int x, int y,
                   const char* state, uint32_t nowMs);
