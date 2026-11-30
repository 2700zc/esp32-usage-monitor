#!/bin/sh
# macOS 前台启动桥接（Ctrl-C 停止，日志直接打在窗口里）。
#
# 必须在 ZCode 的进程树之外启动：从 ZCode 会话里 nohup 拉起的进程会随 ZCode
# 一起被杀，设备就显示"连不上桥接"。从「终端 / iTerm」里跑这个脚本最稳，
# 首次会弹「本地网络」「允许控制 System Events」的授权，点允许。
#
# 用法：
#   ./run-mac.sh                  # 默认 8787/8788/8789
#   ./run-mac.sh --act-dry-run    # 只校验不真的注入按键（安全试跑）
cd "$(dirname "$0")" || exit 1
exec /usr/bin/env python3 bridge.py "$@"
