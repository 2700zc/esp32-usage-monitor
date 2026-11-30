#!/bin/sh
# 把桥接装成登录自启的 LaunchAgent（macOS 版的「开机自启」，对应原来的
# Windows 启动文件夹 + bridge-hidden.vbs）。
#
#   ./install-launchd.sh            # 安装并立刻启动
#   ./install-launchd.sh --uninstall
#   ./install-launchd.sh --dry-run  # 只打印将要写入的 plist
#
# 日志：tools/agent-bridge/bridge.log
# 注意：launchd 拉起的进程不在「终端」的授权伞下，首次可能不会弹
# 「本地网络」授权框。如果设备找不到桥接，改成从终端跑 run-mac.sh 更稳
# （终端有本地网络权限），或用 --uninstall 撤掉本服务。
set -eu

LABEL="dev.zcode.agent-bridge"
DIR=$(cd "$(dirname "$0")" && pwd)
PLIST="$HOME/Library/LaunchAgents/$LABEL.plist"
LOG="$DIR/bridge.log"
ERRLOG="$DIR/bridge-err.log"
PY="/usr/bin/python3"

if [ "${1:-}" = "--uninstall" ]; then
    launchctl bootout "gui/$(id -u)/$LABEL" 2>/dev/null || \
        launchctl unload "$PLIST" 2>/dev/null || true
    rm -f "$PLIST"
    echo "removed $PLIST"
    exit 0
fi

xml_escape() {
    printf '%s' "$1" | sed -e 's/&/\&amp;/g' -e 's/</\&lt;/g' -e 's/>/\&gt;/g'
}

PLIST_XML="<?xml version=\"1.0\" encoding=\"UTF-8\"?>
<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">
<plist version=\"1.0\">
<dict>
    <key>Label</key><string>$LABEL</string>
    <key>ProgramArguments</key>
    <array>
        <string>$PY</string>
        <string>$(xml_escape "$DIR/bridge.py")</string>
    </array>
    <key>WorkingDirectory</key><string>$(xml_escape "$DIR")</string>
    <key>RunAtLoad</key><true/>
    <key>KeepAlive</key><true/>
    <key>ThrottleInterval</key><integer>10</integer>
    <key>ProcessType</key><string>Background</string>
    <key>StandardOutPath</key><string>$(xml_escape "$LOG")</string>
    <key>StandardErrorPath</key><string>$(xml_escape "$ERRLOG")</string>
</dict>
</plist>
"

if [ "${1:-}" = "--dry-run" ]; then
    printf '%s' "$PLIST_XML"
    exit 0
fi

mkdir -p "$HOME/Library/LaunchAgents"
printf '%s' "$PLIST_XML" > "$PLIST"
echo "wrote $PLIST"

# 先撤掉旧实例，否则 bootstrap 会因为 label 已存在而失败
launchctl bootout "gui/$(id -u)/$LABEL" 2>/dev/null || true
launchctl bootstrap "gui/$(id -u)" "$PLIST" 2>/dev/null || launchctl load -w "$PLIST"
launchctl enable "gui/$(id -u)/$LABEL" 2>/dev/null || true
echo "loaded $LABEL"
echo "  log   $LOG"
echo "  stop  launchctl bootout gui/$(id -u)/$LABEL"
