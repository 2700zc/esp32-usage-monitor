# Agent 页 GrokBot 表情

把 ZCode 的五个状态映射为 GrokBot 动画：

| ZCode | clip |
|---|---|
| `idle` | `idle` |
| `thinking` | `thinking` |
| `tool` | `working` |
| `waiting` | `waiting` |
| `done` | `finished` |

## 素材来源与限制

动画来自 `Ocean-lhy/Stopwatch-GrokBot` 的本地 checkout。上游仓库没有明确 LICENSE，本目录生成的 `src/agent_assets.cpp/.h` **仅用于个人调试**，不要随产品发布或商用。

## 重新生成

需要 Node.js、`puppeteer-core`、Chromium 系浏览器，以及带 Pillow/NumPy 的 Python 环境。

```bash
PUPPETEER_CORE_PATH=/path/to/puppeteer-core/lib/esm/puppeteer/puppeteer-core.js \
CHROME_BIN='/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge' \
node tools/grokbot/bake_agent_faces.mjs /path/to/Stopwatch-GrokBot \
  .build/grokbot-agent/frames --size 160 --fps 15 --force \
  --thinking-state searching

python3 -I tools/grokbot/encode_agent_atlas.py \
  .build/grokbot-agent/frames \
  .build/grokbot-agent/agent_faces_v2.atlas \
  src/agent_assets.cpp src/agent_assets.h

python3 -I tools/grokbot/test_agent_atlas.py \
  .build/grokbot-agent/agent_faces_v2.atlas
```

编码器使用 160×160、15 FPS、4-bit 灰度、XOR delta 和 raw DEFLATE。生成资源直接进入 `firmware.bin`，不需要 LittleFS，也不修改发布脚本。
