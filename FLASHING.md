# 刷入固件

适用硬件：**Waveshare ESP32-S3-Touch-AMOLED-2.16**（ESP32-S3R8 / 16MB Flash /
8MB OPI PSRAM）。同系列的 1.8 寸、1.75 寸和 ESP32-C6 版本不能刷这个包。

## 最终用户：四步

> 如果固件已经用微雪社区项目页的「网页烧录」装好，**跳过第 2 步**（刷固件），
> 从第 3 步 WiFi 配网开始；第 1 步的 Python 仍然需要，因为 `configure.bat` 要用。

1. 从 [Releases](https://github.com/2700zc/esp32-usage-monitor/releases/latest)
   下载 `esp32-usage-monitor-flash.zip`（约 1.3MB）
2. 解压，双击 `flash.bat`，等“刷入完成”
3. 设备重启进入 WiFi 配置界面（PWR / IO18 选择，BOOT 确认）后，双击
   `configure.bat` 填入用量凭据：按提示粘贴 DeepSeek token / OpenCode API key /
   CommandCode cookie，每一项都可以直接回车跳过
4. 设备自动重启，填过凭据的用量页出现

需要 **Python 3**。脚本第一次运行会自动 `pip install esptool`（约 7MB）和
`littlefs-python`（约 1MB），之后不再下载。不需要 PlatformIO、VS Code、ESP-IDF，
也不需要装串口驱动（Windows 10/11 自带）。

macOS / Linux：

```bash
python3 flash.py --file full.bin
python3 configure.py
```

> 为什么不是浏览器一键刷：这块板子是原生 USB CDC，WebSerial 在复位后会重新枚举，
> 浏览器方案不稳定；脚本复用客户已有的 Python，额外下载只有 7MB，成本最低。

## 首次开机后

- 左右滑动切页，**PWR（中键）**随时刷新用量。
- **双击 PWR（中键）**进入页面开关：PWR / IO18 选行，BOOT 切换，选「完成」
  再按 BOOT 保存并返回。关掉的页面不再显示，也不再请求用量（过期凭据不会每
  分钟报错）。这一页里还有一行「WiFi 配置」，选中按 BOOT 可以重新配网，退出后
  回到设置页。
- **单击 PWR** 刷新用量（会先等 0.4 秒确认不是双击）。
- **短按 BOOT**：按键页关闭时（默认）直接进入 WiFi 配置界面；开启按键页后改为
  发送电脑的右 Alt，WiFi 配置从设置页的「WiFi 配置」行进入。

## 这个包写了什么

| 地址 | 内容 |
|---|---|
| `0x0` | bootloader |
| `0x8000` | 分区表 |
| `0x10000` | 应用（约 1.6MB） |
| `0x610000` | 文件系统（只含 `/config.json`，由 `configure` 写入） |

刷机包本身**不包含 littlefs 文件系统**，也不包含 `data/config.json` 或任何 token。
首次开机时固件发现文件系统为空会自动格式化，然后进入 WiFi 配置界面。

整包写入会用 `0xFF` 填满 `0x0`–`0x10000` 的空隙，因此 **WiFi 配网信息会被清掉**，
需要重新配网；`0x610000` 起的 littlefs 不在写入范围内。`configure` 只写
`0x610000`–`0x800000` 这一段，**NVS（WiFi、页面开关）不动，不需要重新配网**。
要彻底恢复出厂状态（连凭据一起清）用 `--erase`。

## 填入用量凭据（configure）

`configure.py` 在电脑上生成一份只含 `/config.json` 的文件系统镜像，用 esptool 写到
`0x610000`；不经过任何服务器，也不碰固件区和 WiFi 设置。

```bash
python tools/configure.py                    # 交互输入（Windows 双击 configure.bat）
python tools/configure.py --dry-run          # 只生成镜像并自检，不连设备
python tools/configure.py --from-file my.json  # 用现成 JSON 写入
```

- 交互模式会先读回设备现有配置：换 key 时只填要改的那项，其他直接回车保留。
- 每次写入前会把旧分区读回，备份到 `configure-backup/littlefs-<时间戳>.bin`。
- 字段超长会被拒绝（设备端会静默截断，导致“看似配好、请求必 401”）。
- 全部留空会拒绝写入；至少填一项，对应页面才会出现。
- 换 key 再跑一次即可，WiFi 不需要重新配。

## Agent 状态页 / 语音（可选）

需要一台常开的 PC 或 Mac（桥接机）。刷机包的 `agent-bridge/` 目录已附带桥接程序
（只用 Python 标准库）；从仓库克隆时路径是 `tools/agent-bridge/`。下面按解压目录写。

1. 给 ZCode 装一次 hook（写入 `~/.zcode/cli/config.json`，自动备份，装完需重启 ZCode）：

   ```bash
   python agent-bridge/install-hooks.py
   ```

   卸载：`python agent-bridge/install-hooks.py --uninstall`

2. 常驻桥接：

   ```bash
   python agent-bridge/bridge.py
   ```

   设备会自动在局域网发现桥接，不需要填 IP。首次连不上时，按启动打印的命令
   放行 TCP 8787 / UDP 8789。

3. 语音输入（BOOT）还需要 `agent-bridge/volc.key`（火山引擎 API Key，参考
   `volc.key.example`），并让设备 `act_token` 与 `agent-bridge/act.token` 一致
   （`configure` 会询问）。

> **不想手动敲命令**：把下面这段整段复制给 ZCode 里的 AI，让它帮你装：
>
> ```text
> 请按顺序帮我完成 ESP32 用量监视器的桥接安装：
> 1) 在这个解压目录运行 python agent-bridge/install-hooks.py；
>    如果提示没有 Python，先帮我确认/安装 Python 3；
> 2) 装完提示我重启 ZCode；
> 3) 重启后运行 python agent-bridge/bridge.py 常驻（Windows 也可以双击
>    agent-bridge/start-bridge.bat）。
> 每一步把关键输出告诉我，不要改动其他配置。
> ```

完整原理与排查见 [README 的 ZCode 状态页教程](README.md#zcode-状态页完整教程)。

## 命令行 / 给 AI 用

```bash
python tools/flash.py --dry-run           # 只找串口、读芯片信息，不写入
python tools/flash.py --yes               # 自动找口、预检、写入
python tools/flash.py --file dist/full.bin --yes
python tools/flash.py --erase --yes       # 整片擦除后写入（清 WiFi + 凭据）
```

脚本按这个顺序找镜像：`--file` → 脚本旁边的 `full.bin` → 仓库的 `dist/full.bin` →
从 latest release 下载并校验 `.sha256`。串口按 **VID 303A** 自动识别，蓝牙虚拟串口
（COM3/COM4 之类）不会被选中。

给 AI 的硬约束：

- **不要为了刷写安装 PlatformIO**，也不要重新编译；直接跑上面的脚本。
- **不要改 flash size**。芯片是 16MB，但镜像和分区表按 8MB 构建；`flash-id` 读到
  16MB 是正常的，改成 16MB 反而与分区表不符。
- **不要上传或发布 `littlefs.bin`、`data/config.json`**。前者会把真实 token 打进
  公开镜像。
- 源码路径下 **不要把 `-t upload` 和 `-t uploadfs` 写在同一条命令里**：文件系统会
  顶掉固件且不报错。
- 找不到串口时先换数据线；仍然不行就按住 **BOOT**、点一下 **RESET**、松开 **BOOT**
  再试。这一步只是让芯片进入下载模式，不会改数据。

## 故障排查

| 现象 | 处理 |
|---|---|
| 双击后提示没有 Python | 按提示装 Python 3，安装时勾选 `Add python.exe to PATH` |
| 找不到串口 | 换支持数据传输的 USB-C 线；确认板子已上电；BOOT+RESET 进下载模式 |
| 列出 COM3/COM4 | 那是蓝牙虚拟串口，不能刷；脚本只认 VID 303A |
| `连不上芯片` | 串口被串口监视器占用；或按 BOOT+RESET 后重试 |
| `目标不是 ESP32-S3` | 插错了设备，脚本已停止，未写入任何数据 |
| 检测到 Flash < 8MB | 不是这块板子，脚本已停止 |
| 写入中途失败 | 脚本会自动降到 115200 重试；仍失败就换线/换口 |
| 刷完黑屏 | 确认是 2.16 寸版本；1.8/1.75 的固件不通用 |
| 刷完没有 WiFi 配置界面 | 断电重开；文件系统为空会自动格式化，首次启动多等几秒 |
| 想保留设置升级 | 脚本默认不整片擦除，只覆盖固件区；WiFi 仍需重配 |
| configure 找不到串口 | 与刷机排查相同：换数据线、确认上电、BOOT+RESET 进下载模式 |
| 填了凭据页面仍显示未配置 | 重新运行 configure，确认至少填了一项且长度没超限 |

## 维护者：生成与发布资产

```bash
pio run -e esp32-usage-monitor          # 先编译（冷编译约 29 分钟）
python tools/make-release.py            # 生成 dist/ 三个文件
```

`make-release.py` 会合并 `bootloader.bin` + `partitions.bin` + `firmware.bin`，检查
分区表偏移和应用镜像头，生成 SHA256，并打一个只含 `flash.bat`、`flash.py`、
`configure.bat`、`configure.py`、`full.bin`、`README.txt` 的客户 zip；脚本会拒绝把
`config.json` 或 littlefs 打进包。

发布时在 GitHub Releases 新建 tag（例如 `v2026.10.21`），上传 `dist/` 下的：

- `full.bin`
- `full.bin.sha256`
- `esp32-usage-monitor-flash.zip`

`python tools/flash.py` 默认从 `releases/latest/download/full.bin` 下载，所以这三个
文件名不要改。
