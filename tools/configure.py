#!/usr/bin/env python3
"""把用量凭据写入设备文件系统（LittleFS 分区 0x610000）。

只依赖 Python 3 和 esptool / littlefs-python（缺失时自动 pip 安装）。
不需要 PlatformIO、VS Code 或 ESP-IDF。

与 flash.py 的关系：flash.py 刷固件（0x0），本脚本只更新 /config.json
（0x610000–0x800000），不碰固件区和 NVS，所以重复运行不会丢 WiFi 设置。

用法：
    python configure.py                      # 交互输入，写完后设备重启
    python configure.py --dry-run            # 只生成镜像并自检，不连设备
    python configure.py --from-file c.json   # 用现成 JSON 生成并写入
    python configure.py --keep-existing      # 以设备现有凭据为默认值，回车保留
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from datetime import datetime
from pathlib import Path

HERE = Path(__file__).resolve().parent

SPIFFS_OFFSET = 0x610000
SPIFFS_SIZE = 0x1F0000
BLOCK_SIZE = 4096
BLOCK_COUNT = SPIFFS_SIZE // BLOCK_SIZE  # 496
PROG_SIZE = 256
READ_SIZE = 256
DISK_VERSION = 0x00020000
NAME_MAX = 64

ESP_VID = 0x303A

# 字段：key、提示、最大长度（设备端缓冲区 - 1，见 src/config.h 的 copyTrimmed）、
# 是否多行。超长必须拒绝——设备会静默截断，导致"看似配好、请求必 401"。
FIELDS = [
    ("ds_token", "DeepSeek Bearer token（不要带 Bearer 前缀）", 255, False),
    ("oc_api_key", "OpenCode Go API key（oc_sk_ 开头，推荐；没有就回车）", 95, False),
    ("oc_workspace_id", "OpenCode workspace id（wrk_ 开头；只有 cookie 方式才需要）", 47, False),
    ("oc_cookie", "OpenCode 会话 cookie（整条 Copy as cURL 可多行粘贴，空行结束）", 2047, True),
    ("cc_cookie", "CommandCode 会话 token 的值（不带 cookie 名）", 159, False),
    ("agent_url", "Agent 桥接地址（可留空，设备会自动发现）", 95, False),
]
ACT_TOKEN_MAX = 63


class Die(Exception):
    pass


def say(msg: str = "") -> None:
    print(msg, flush=True)


def prompt(text: str) -> str:
    """input 的薄封装：非交互输入（Ctrl-D/EOF）时给干净提示而不是 traceback。"""
    try:
        return input(text)
    except EOFError:
        raise Die("输入被中断。非交互环境请改用 --from-file。") from None


def ask(prompt: str, default: str = "") -> str:
    suffix = f" [{(default[:8] + '…') if len(default) > 8 else default}]" if default else ""
    try:
        raw = input(f"{prompt}{suffix}: ")
    except EOFError:
        raise Die("输入被中断。非交互环境请改用 --from-file。") from None
    raw = raw.strip()
    return raw if raw else default


def ask_multiline(prompt: str, default: str = "") -> str:
    say(prompt + "（逐行粘贴，空行结束）")
    if default:
        say("  现有值：直接回车保留")
    lines = []
    while True:
        try:
            line = input("> ")
        except EOFError:
            raise Die("输入被中断。非交互环境请改用 --from-file。") from None
        if not line.strip():
            break
        lines.append(line)
    return "\n".join(lines) if lines else default


def check_len(key: str, value: str, limit: int) -> str:
    # 设备端 copyTrimmed 按 UTF-8 字节数截断（src/config.h），这里必须同口径，
    # 否则含中文/全角符号的值会在设备上被静默截断成"看似配好、请求必 401"。
    n = len(value.encode("utf-8"))
    if n > limit:
        raise Die(f"{key} 太长：{n} 字节（UTF-8），最多 {limit}。"
                  "请检查是否粘贴了多余内容或中文符号。")
    return value


def check_agent_url(value: str) -> str:
    if not value:
        return value
    # 与设备端 agParseUrl / main.cpp 的缓冲区一致：host<48、path<40（含结尾 0）。
    m = re.fullmatch(r"http://([^\s/:]+)(?::(\d+))?(?:/(\S*))?", value)
    if not m:
        raise Die("agent_url 必须是 http://<局域网地址>:8787/agent 形式；"
                  "设备只支持 http（不支持 https），不需要就留空。")
    host, port, path = m.group(1), m.group(2), m.group(3) or ""
    if port is None:
        # 设备端按 URL 默认端口处理（80）。桥接默认 8787，漏端口几乎必然是笔误。
        raise Die("agent_url 少了端口：请写 http://<局域网地址>:8787/agent；"
                  "不需要就留空（设备会自动发现）。")
    if len(host.encode("utf-8")) > 47:
        raise Die("agent_url 的主机名/地址太长（最多 47 字节）。")
    if not 1 <= int(port) <= 65535:
        raise Die("agent_url 的端口必须在 1–65535 之间。")
    if len(path.encode("utf-8")) > 39:
        raise Die("agent_url 的路径太长（最多 39 字节），一般填 /agent 即可。")
    return value


def check_act_token(value: str) -> str:
    if value and not re.fullmatch(r"[A-Za-z0-9_-]{8,63}", value):
        raise Die("act_token 只允许 [A-Za-z0-9_-]，长度 8–63（要与 PC 上的 act.token 一致）。")
    return value


def strip_json_comments(text: str) -> str:
    """去掉 // 注释（字符串外的），用于读回设备里可能带注释的 config.json。"""
    out = []
    i, n = 0, len(text)
    in_str = False
    escaped = False
    while i < n:
        ch = text[i]
        if in_str:
            out.append(ch)
            if escaped:
                escaped = False
            elif ch == "\\":
                escaped = True
            elif ch == '"':
                in_str = False
            i += 1
            continue
        if ch == '"':
            in_str = True
            out.append(ch)
            i += 1
            continue
        if ch == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] not in "\r\n":
                i += 1
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def load_json_lenient(path: Path) -> dict:
    raw = path.read_text(encoding="utf-8-sig", errors="replace")
    try:
        data = json.loads(raw)
    except json.JSONDecodeError:
        try:
            data = json.loads(strip_json_comments(raw))
        except json.JSONDecodeError as e:
            raise Die(f"{path.name} 不是合法 JSON：{e}") from e
    if not isinstance(data, dict):
        raise Die(f"{path.name} 的顶层必须是对象 {{ ... }}。")
    return data


def normalize_config(data: dict) -> dict:
    """校验已知字段并保留未知键（设备会忽略）。"""
    out = dict(data)
    for key, _, limit, _ in FIELDS:
        value = data.get(key, "")
        if value is None:
            value = ""
        if not isinstance(value, str):
            raise Die(f"{key} 必须是字符串。")
        value = value.strip()
        check_len(key, value, limit)
        if key == "agent_url":
            check_agent_url(value)
        out[key] = value
    act = data.get("act_token", "")
    if act is None:
        act = ""
    if not isinstance(act, str):
        raise Die("act_token 必须是字符串。")
    act = act.strip()
    if act:
        check_len("act_token", act, ACT_TOKEN_MAX)
        check_act_token(act)
    out["act_token"] = act
    return out


def build_json(cfg: dict) -> str:
    """最小 JSON：只写非空字段，UTF-8 无 BOM。"""
    body = {k: v for k, v in cfg.items() if v}
    return json.dumps(body, ensure_ascii=False, indent=2) + "\n"


def make_image(json_text: str) -> bytes:
    try:
        from littlefs import LittleFS
    except ImportError as e:  # pragma: no cover - 正常由 ensure_deps 安装
        raise Die("缺少 littlefs-python。请重新运行本脚本，或手动 "
                  "python -m pip install littlefs-python") from e

    fs = LittleFS(block_size=BLOCK_SIZE, block_count=BLOCK_COUNT,
                  prog_size=PROG_SIZE, read_size=READ_SIZE,
                  disk_version=DISK_VERSION, name_max=NAME_MAX)
    with fs.open("/config.json", "wb") as f:
        f.write(json_text.encode("utf-8"))
    img = bytes(fs.context.buffer)
    if len(img) != SPIFFS_SIZE:
        raise Die(f"生成的镜像大小异常：{len(img)}，期望 {SPIFFS_SIZE}。")
    return img


def verify_image(img: bytes, expected: str) -> None:
    from littlefs import LittleFS
    fs = LittleFS(block_size=BLOCK_SIZE, block_count=BLOCK_COUNT,
                  prog_size=PROG_SIZE, read_size=READ_SIZE,
                  disk_version=DISK_VERSION, name_max=NAME_MAX, mount=False)
    fs.context.buffer = img
    fs.mount()
    with fs.open("/config.json", "rb") as f:
        actual = f.read().decode("utf-8")
    if actual != expected:
        raise Die("镜像自检失败：回读内容与写入内容不一致。")


def read_device_config(img: bytes) -> dict | None:
    """尝试解析设备备份镜像里的 /config.json；失败返回 None（不阻断流程）。"""
    try:
        from littlefs import LittleFS
        fs = LittleFS(block_size=BLOCK_SIZE, block_count=BLOCK_COUNT,
                      prog_size=PROG_SIZE, read_size=READ_SIZE,
                      disk_version=DISK_VERSION, name_max=NAME_MAX, mount=False)
        fs.context.buffer = img
        fs.mount()
        with fs.open("/config.json", "rb") as f:
            raw = f.read().decode("utf-8", "replace")
        return load_json_text(raw)
    except Exception:  # noqa: BLE001 - 空盘/旧格式都可能失败，降级即可
        return None


def load_json_text(raw: str) -> dict:
    try:
        data = json.loads(raw)
    except json.JSONDecodeError:
        data = json.loads(strip_json_comments(raw))
    if not isinstance(data, dict):
        raise ValueError("顶层不是对象")
    return data


def ensure_deps(need_esptool: bool, no_install: bool) -> None:
    wanted = ["littlefs-python"] + (["esptool"] if need_esptool else [])
    checks = {"esptool": "esptool", "littlefs-python": "littlefs"}
    missing = [p for p in wanted if not _module_ok(checks[p])]
    if missing and no_install:
        raise Die("缺少依赖：" + "、".join(missing) +
                  "。请运行：python -m pip install " + " ".join(missing))
    if missing:
        say("缺少 " + "、".join(missing) + "，正在安装（约 1MB，只需一次）...")
        for pkg in missing:
            for extra in ([], ["--user"], ["-i", "https://pypi.tuna.tsinghua.edu.cn/simple"]):
                r = subprocess.run(
                    [sys.executable, "-m", "pip", "install",
                     "--disable-pip-version-check", pkg, *extra])
                if r.returncode == 0:
                    break
            else:
                raise Die(f"{pkg} 安装失败。请手动运行：python -m pip install {pkg}\n"
                          "网络慢可以加镜像：-i https://pypi.tuna.tsinghua.edu.cn/simple")
    still = [p for p in wanted if not _module_ok(checks[p])]
    if still:
        raise Die("依赖安装后仍无法导入：" + "、".join(still) +
                  "。请检查 pip 是否装到了当前 Python。")


def _module_ok(name: str) -> bool:
    try:
        __import__(name)
        return True
    except ImportError:
        return False


def esptool_cmd() -> tuple[list[str], int]:
    try:
        import esptool  # noqa: F401
        base = [sys.executable, "-m", "esptool"]
    except ImportError:
        pio = Path.home() / ".platformio" / "packages" / "tool-esptoolpy" / "esptool.py"
        if not pio.exists():
            raise Die("没有找到 esptool。请先运行：python -m pip install esptool")
        base = [sys.executable, str(pio)]
    out = subprocess.run(base + ["version"], capture_output=True, text=True)
    text = (out.stdout or "") + (out.stderr or "")
    m = re.search(r"esptool(?:\.py)?\s+v?(\d+)\.", text)
    return base, int(m.group(1)) if m else 5


def serial_ports() -> list:
    try:
        from serial.tools import list_ports
    except ImportError as e:
        raise Die("缺少 pyserial（通常随 esptool 一起安装）。请重新运行本脚本。") from e
    return list(list_ports.comports())


def pick_port(explicit: str | None, assume_yes: bool) -> str:
    if explicit:
        return explicit
    ports = serial_ports()
    esp = [p for p in ports if (p.vid or 0) == ESP_VID]
    if len(esp) == 1:
        say(f"找到设备：{esp[0].device}  {esp[0].description}")
        return esp[0].device
    if len(esp) > 1:
        say("找到多个 Espressif 串口：")
        for i, p in enumerate(esp, 1):
            say(f"  {i}) {p.device}  {p.description}")
        if assume_yes or not sys.stdin.isatty():
            raise Die("请用 --port 指定串口。")
        while True:
            raw = prompt(f"选择 1-{len(esp)} [1]: ").strip() or "1"
            if raw.isdigit() and 1 <= int(raw) <= len(esp):
                return esp[int(raw) - 1].device
            say(f"输入无效，请输入 1–{len(esp)}。")
    say("没有找到 Espressif 设备。当前串口：")
    for p in ports or []:
        vid = f"{p.vid:04X}" if p.vid else "----"
        say(f"  {p.device}  VID={vid}  {p.description}")
    raise Die(
        "请检查：\n"
        "  1) USB-C 线是否支持数据传输（只能供电的线不会出现串口）；\n"
        "  2) 板子是否已上电；\n"
        "  3) 按住 BOOT，点一下 RESET，松开 BOOT，再重新运行本脚本。"
    )


def preflight(base: list[str], major: int, port: str) -> None:
    cmd = base + ["--chip", "esp32s3", "--port", port,
                  "flash-id" if major >= 5 else "flash_id"]
    r = subprocess.run(cmd, capture_output=True, text=True)
    out = (r.stdout or "") + (r.stderr or "")
    say(out.strip())
    if r.returncode != 0:
        raise Die("连不上芯片。请按住 BOOT，点一下 RESET，松开 BOOT，然后重新运行。")
    if "ESP32-S3" not in out:
        raise Die("目标不是 ESP32-S3，已停止，未写入任何数据。")


def backup_partition(base: list[str], major: int, port: str,
                     baud: str = "460800") -> tuple[Path, bytes]:
    dest_dir = HERE / "configure-backup"
    dest_dir.mkdir(exist_ok=True)
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
    dest = dest_dir / f"littlefs-{stamp}.bin"
    read = "read-flash" if major >= 5 else "read_flash"
    cmd = base + ["--chip", "esp32s3", "--port", port, "--baud", baud,
                  read, hex(SPIFFS_OFFSET), hex(SPIFFS_SIZE), str(dest)]
    say("> " + " ".join(cmd))
    r = subprocess.run(cmd)
    if r.returncode != 0 and baud != "115200":
        say(f"\n{baud} 波特率失败，降速到 115200 重试（会慢一些）...")
        cmd[cmd.index(baud)] = "115200"
        r = subprocess.run(cmd)
    if r.returncode != 0 or not dest.exists():
        raise Die("读取设备现有配置失败，已中止（未写入）。")
    data = dest.read_bytes()
    if len(data) != SPIFFS_SIZE:
        raise Die(f"备份大小异常：{len(data)}，期望 {SPIFFS_SIZE}。")
    say(f"旧配置已备份：{dest}")
    return dest, data


def write_image(base: list[str], major: int, port: str, baud: str, img: Path) -> None:
    write = "write-flash" if major >= 5 else "write_flash"
    cmd = base + ["--chip", "esp32s3", "--port", port, "--baud", baud,
                  write, hex(SPIFFS_OFFSET), str(img)]
    say("> " + " ".join(cmd))
    r = subprocess.run(cmd)
    if r.returncode != 0 and baud != "115200":
        say(f"\n{baud} 波特率失败，降速到 115200 重试...")
        cmd[cmd.index(baud)] = "115200"
        r = subprocess.run(cmd)
    if r.returncode != 0:
        raise Die("写入失败。请确认串口没有被串口监视器占用，然后重试。")


def collect_interactive(old: dict | None) -> dict:
    cfg = {}
    for key, hint, limit, multiline in FIELDS:
        if key in ("oc_workspace_id", "oc_cookie") and cfg.get("oc_api_key"):
            continue  # 填了 API key 就不需要 cookie 方式
        default = ""
        if old:
            value = old.get(key, "")
            default = value if isinstance(value, str) else ""
        if multiline:
            value = ask_multiline(f"{key}：{hint}", default)
        else:
            value = ask(f"{key}：{hint}", default)
        value = value.strip()
        check_len(key, value, limit)
        if key == "agent_url":
            check_agent_url(value)
        cfg[key] = value
    if old and old.get("act_token"):
        cfg["act_token"] = str(old["act_token"]).strip()
    else:
        cfg["act_token"] = ""
        # act_token 用于按键页/语音（与 OpenCode 凭据无关），必须独立询问。
        answer = prompt("act_token：配置实验性按键页令牌？[y/N] ").strip().lower()
        if answer in ("y", "yes"):
            cfg["act_token"] = ask("act_token（[A-Za-z0-9_-]{8,63}）")
            check_len("act_token", cfg["act_token"], ACT_TOKEN_MAX)
            check_act_token(cfg["act_token"])
    return cfg


def mask_value(value: str) -> str:
    if not value:
        return ""
    if len(value) <= 8:
        return "*" * len(value)
    return value[:4] + "*" * (len(value) - 6) + value[-2:]


def print_config(cfg: dict) -> None:
    """脱敏打印，避免用户截图求助时泄漏完整 token。"""
    say("生成配置（已脱敏）：")
    for key, _, _, _ in FIELDS:
        value = cfg.get(key, "")
        if key in ("oc_workspace_id", "oc_cookie") and cfg.get("oc_api_key"):
            say(f"  {key:17s} "
                + ("将写入（设备优先 oc_api_key）" if value else "跳过（已用 oc_api_key）"))
        else:
            say(f"  {key:17s} {mask_value(value) if value else '留空'}")
    say(f"  {'act_token':17s} {mask_value(cfg.get('act_token', '')) if cfg.get('act_token') else '留空'}")


def summarize(cfg: dict) -> None:
    say()
    say("将要写入：")
    for key, _, _, _ in FIELDS:
        value = cfg.get(key, "")
        if key in ("oc_workspace_id", "oc_cookie") and cfg.get("oc_api_key"):
            say(f"  {key:17s} "
                + ("将写入（设备优先 oc_api_key）" if value else "跳过（已用 oc_api_key）"))
        else:
            say(f"  {key:17s} {'已填写' if value else '留空'}")
    say(f"  {'act_token':17s} {'已填写' if cfg.get('act_token') else '留空'}")
    if not any(cfg.values()):
        raise Die("所有字段都是空的，没有可写入的内容。至少填一项再运行。")
    say()


def main() -> int:
    ap = argparse.ArgumentParser(description="把用量凭据写入 ESP32 设备的文件系统分区")
    ap.add_argument("--port", help="串口，例如 COM5 / /dev/cu.usbmodem1101；默认自动查找")
    ap.add_argument("--baud", default="460800", help="波特率，默认 460800")
    ap.add_argument("--from-file", help="用现成 config.json 生成镜像并写入")
    ap.add_argument("--keep-existing", action="store_true",
                    help="兼容参数：交互模式现在默认就会读取设备现有配置")
    ap.add_argument("--dry-run", action="store_true", help="只生成镜像并自检，不连设备")
    ap.add_argument("--yes", "-y", action="store_true", help="不再询问确认")
    ap.add_argument("--no-install", action="store_true", help="缺少依赖时不自动安装")
    args = ap.parse_args()

    ensure_deps(not args.dry_run, args.no_install)

    base: list[str] | None = None
    major = 0
    port: str | None = None
    backed_up = False
    old: dict | None = None

    # 交互模式默认先读回旧配置：换 key 时，没重填的服务不会被清空。
    # （--dry-run 不连设备；--from-file 本身就是完整配置，不需要默认值。）
    if not args.dry_run and not args.from_file:
        say("先读取设备现有配置（用于保留其他服务的凭据；首次使用会自动跳过）...")
        base, major = esptool_cmd()
        port = pick_port(args.port, args.yes)
        preflight(base, major, port)
        _, data = backup_partition(base, major, port, args.baud)
        backed_up = True
        old = read_device_config(data)
        if old is None:
            say("（没有可解析的旧配置，按首次配置继续）")
        else:
            say("发现现有配置：直接回车沿用旧值，填新值则覆盖。")

    if args.from_file:
        if args.keep_existing:
            tail = "。" if args.dry_run else "（仍会先备份旧分区）。"
            say("提示：--from-file 已指定完整配置，--keep-existing 的默认值不参与" + tail)
        cfg = normalize_config(load_json_lenient(Path(args.from_file)))
        summarize(cfg)
    else:
        if not sys.stdin.isatty():
            raise Die("当前不是交互终端，请改用 --from-file config.json。")
        cfg = collect_interactive(old)
        summarize(cfg)

    text = build_json(cfg)
    print_config(cfg)

    img_bytes = make_image(text)
    verify_image(img_bytes, text)
    say(f"镜像自检通过：{len(img_bytes)} 字节（/config.json，{len(text.encode('utf-8'))} 字节）")

    if args.dry_run:
        say()
        say("dry-run：未连接设备、未写入。")
        say(f"命令示例：esptool --chip esp32s3 --port <PORT> --baud {args.baud} "
            f"write-flash {hex(SPIFFS_OFFSET)} <生成的镜像>")
        out = Path.cwd() / "configure-dry-run.bin"
        try:
            out.write_bytes(img_bytes)
        except OSError as e:
            raise Die(f"无法写入 {out}：{e}\n请换一个可写目录运行本脚本。") from e
        say(f"镜像已保存：{out}")
        return 0

    if not args.yes and sys.stdin.isatty():
        if prompt("写入设备？[y/N] ").strip().lower() not in ("y", "yes"):
            say("已取消。")
            return 2

    if base is None:
        base, major = esptool_cmd()
        port = pick_port(args.port, args.yes)
        preflight(base, major, port)
    if not backed_up:
        backup_partition(base, major, port, args.baud)

    # mkstemp 的 fd 必须由调用方关闭：Windows 上未关闭的文件无法删除，
    # 会让"写入成功"在 finally 清理时变成 PermissionError。
    fd, tmp_name = tempfile.mkstemp(prefix="config-", suffix=".bin")
    os.close(fd)
    tmp = Path(tmp_name)
    try:
        tmp.write_bytes(img_bytes)
        say()
        say(f"将写入 {port} 的 {hex(SPIFFS_OFFSET)}（{SPIFFS_SIZE} 字节），不碰固件和 WiFi 设置。")
        write_image(base, major, port, args.baud, tmp)
    finally:
        tmp.unlink(missing_ok=True)

    say()
    say("写入完成，设备会自动重启。")
    say("打开用量页看看：至少填了一项后，对应页面才会出现。")
    say("以后换 key 再运行一次本脚本即可，WiFi 不需要重新配。")
    say(f"旧配置备份在：{HERE / 'configure-backup'}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Die as e:
        say(f"\n失败：{e}")
        sys.exit(1)
    except KeyboardInterrupt:
        say("\n已中断。")
        sys.exit(130)
