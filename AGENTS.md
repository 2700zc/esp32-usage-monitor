# AGENTS.md

## 用户要“刷固件”时

先读 [FLASHING.md](FLASHING.md)，然后运行：

```bash
python tools/flash.py --yes
```

不要为了刷写安装 PlatformIO，也不要重新编译。脚本会自动找串口、校验镜像、
必要时安装 esptool。

## ZCode 设置页（连接硬件）

`tools/zcode-ui/` 把「连接硬件」入口注入 ZCode 桌面版设置侧栏。侧栏编译在
`app.asar` 里、插件清单没有 UI 贡献点，所以是直接改安装目录的补丁：

```bash
python tools/zcode-ui/patch.py check|apply|revert
```

改完要重启 ZCode 生效。ZCode 升级会覆盖 `app.asar`，补丁随之消失，重跑
`apply` 即可。面板里的启停/安装/刷写/打包由 `tools/hardware-hub.py`
（`127.0.0.1:8786`，开机由 `tools/hardware-hub.vbs` 拉起）执行；hub 托管
`bridge.py` 子进程，所以「启动桥接」在它没跑时也能点。桥接状态依赖
`bridge.py` 的 `GET /status`（带 CORS），所以桥接也要用当前源码重启过。

> 这套面板（`.vbs` 自启 + `app.asar` 补丁 + `hardware-hub.py`）是 Windows 专属的；
> macOS 上直接用 `tools/agent-bridge/run-mac.sh` / `install-launchd.sh`。

## 平台（Windows / macOS）

桥接两边都支持：`bridge.py` 按 `os.name` / `sys.platform` 分流，状态链路完全一致，
按键注入与剪贴板在 macOS 上换成 `osascript` / `pbcopy`（详见
`tools/agent-bridge/README.md` 的 macOS 一节）。

```bash
# macOS 一次性安装
python3 tools/agent-bridge/install-hooks.py     # 写 ~/.zcode/cli/config.json
tools/agent-bridge/run-mac.sh                   # 前台跑（必须在 ZCode 进程树之外）
tools/agent-bridge/install-launchd.sh           # 可选：登录自启
```

首次运行放行「隐私与安全性 → 本地网络 / 辅助功能」，防火墙里允许 `python3`
接受传入连接。串口是 `/dev/cu.usbmodem*`，`flash.py` 按 VID 303A 自己找。

## 开发

- 编译：`pio run -e esp32-usage-monitor`。冷编译约 29 分钟；`src/` 改动通常
  1–2 分钟。日志重定向到文件后 grep `[SUCCESS]`/`[FAILED]`，不要用 `| tail`
  判断退出码。
- 源码烧写：`pio run -t upload`；文件系统：`pio run -t uploadfs`。两条命令
  必须分开跑。
- 发布：`pio run` 后运行 `python tools/make-release.py`，只上传 `dist/` 下的
  `full.bin`、`full.bin.sha256`、`esp32-usage-monitor-flash.zip`。
- 绝不提交或上传 `data/config.json`、`tools/agent-bridge/devices.json`、
  `tools/agent-bridge/*.log`、`littlefs.bin`。发布镜像不包含文件系统。
