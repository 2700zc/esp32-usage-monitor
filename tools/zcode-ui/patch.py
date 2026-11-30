#!/usr/bin/env python3
"""把「连接硬件」注入 ZCode 设置页。

ZCode 的设置侧栏编译在 app.asar 的渲染进程包里，插件清单没有 UI 贡献点，
所以这里直接改安装目录里的 app.asar：

  * 把 inject.js 内联进 out/renderer/index.html；
  * index.html 变长 N 字节，它之后的所有文件数据整体后移 N；
  * header 里同步改 size / offset / integrity 哈希。数字和哈希的字符数
    保持不变，因此 header JSON 长度不变，asar 结构仍然合法。

只改写 header 和 index.html 之后的 3MB 尾部，备份约 10MB，回滚很快。
改完要重启 ZCode 才生效。

    python tools/zcode-ui/patch.py check     # 看当前状态
    python tools/zcode-ui/patch.py apply     # 打补丁（ZCode 可保持运行）
    python tools/zcode-ui/patch.py revert    # 回滚
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path

DEFAULT_ASAR = Path(r"D:\ZCODE\resources\app.asar")
TARGET = "out/renderer/index.html"
MARKER = "<!-- zcode-hardware-menu -->"
HERE = Path(__file__).resolve().parent
SCRIPT = HERE / "inject.js"
BACKUP = HERE / ".backup"


def read_archive(f):
    """Return (header_size, header_block, json_text, data_start)."""
    f.seek(0)
    first = f.read(8)
    if len(first) != 8:
        raise SystemExit("app.asar 太短，读不到 header")
    header_size = int.from_bytes(first[4:8], "little")
    block = f.read(header_size)
    json_len = int.from_bytes(block[4:8], "little")
    text = block[8:8 + json_len].decode("utf-8")
    return header_size, block, text, 8 + header_size


def walk(node, base, out):
    files = node.get("files")
    if files:
        for name, child in files.items():
            walk(child, f"{base}/{name}" if base else name, out)
    else:
        out.append((base, node))
    return out


def find_target(asar: Path):
    with asar.open("rb") as f:
        header_size, block, text, data_start = read_archive(f)
        entries = walk(json.loads(text), "", [])
        target = next((e for path, e in entries if path == TARGET), None)
        if target is None:
            raise SystemExit(f"asar 里找不到 {TARGET}")
        offset = int(target["offset"])
        f.seek(data_start + offset)
        body = f.read(target["size"])
    return {"target": target, "entries": entries, "text": text, "block": block,
            "data_start": data_start, "offset": offset, "body": body}


def load_meta():
    path = BACKUP / "meta.json"
    if not path.exists():
        return None
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None


def build_html(original: bytes) -> bytes:
    marker = MARKER.encode()
    if marker in original:
        # 重新打补丁：先把上一次注入的整段剥掉，避免越叠越长。
        start = original.find(marker) - 1          # 连同前面的换行
        stop = original.find(b"</script>\n", start) + len(b"</script>\n")
        if start < 0 or stop <= 0:
            raise SystemExit("上一次注入的块不完整，先 revert 再 apply")
        original = original[:start] + original[stop:]
    script = SCRIPT.read_text("utf-8")
    if "</script" in script.lower():
        raise SystemExit("inject.js 里出现了 </script，不能内联")
    payload = f'\n{MARKER}\n<script type="module">\n{script}\n</script>\n'.encode("utf-8")
    if original.count(b"</body>") != 1:
        raise SystemExit("index.html 结构变了：</body> 不是恰好一个")
    return original.replace(b"</body>", payload + b"</body>", 1)


def apply(asar: Path) -> None:
    info = find_target(asar)
    old_size = info["target"]["size"]
    old_offset = info["offset"]
    old_html = info["body"]
    new_html = build_html(old_html)

    if len(str(len(new_html))) != len(str(old_size)):
        raise SystemExit("新的 index.html 位数变了，会破坏 header 长度")
    if hashlib.sha256(old_html).hexdigest() != info["target"]["integrity"]["hash"]:
        raise SystemExit("index.html 当前内容和 integrity 对不上，asar 可能被改过或已更新")

    with asar.open("r+b") as f:
        header_size, block, text, data_start = read_archive(f)
        tail_start = data_start + old_offset
        f.seek(tail_start)
        old_tail = f.read()
        new_tail = new_html + old_tail[old_size:]
        delta = len(new_html) - old_size

        new_text = text
        size_token = f'"size":{old_size},"offset":"{old_offset}"'
        if new_text.count(size_token) != 1:
            raise SystemExit("定位 index.html 的 size/offset 失败")
        new_text = new_text.replace(
            size_token, f'"size":{len(new_html)},"offset":"{old_offset}"', 1)

        old_hash = info["target"]["integrity"]["hash"]
        new_hash = hashlib.sha256(new_html).hexdigest()
        if new_text.count(old_hash) != 2:
            raise SystemExit("index.html 的 integrity 哈希出现次数不是 2")
        new_text = new_text.replace(old_hash, new_hash)

        offsets = {int(e["offset"]) for _, e in info["entries"]
                   if e.get("offset") is not None and int(e["offset"]) > old_offset}
        for off in sorted(offsets):
            new_off = off + delta
            if len(str(new_off)) != len(str(off)):
                raise SystemExit(f"offset {off} 加 {delta} 后位数变了")
            token = f'"offset":"{off}"'
            if token not in new_text:
                raise SystemExit(f"header 里找不到 offset {off}")
            new_text = new_text.replace(token, f'"offset":"{new_off}"')

        new_block = block[:8] + new_text.encode("utf-8") + block[8 + len(text):]
        if len(new_block) != len(block):
            raise SystemExit("改完 header 长度变了，放弃写入")

        current_header = hashlib.sha256(block).hexdigest()
        meta = load_meta()
        known = {meta.get("original_header_sha256"), meta.get("patched_header_sha256")}
        if meta is None or current_header not in known:
            # 首次安装，或 ZCode 升级换掉了 app.asar：旧备份已失效，
            # 以当前这份文件重新立基线。
            BACKUP.mkdir(exist_ok=True)
            (BACKUP / "header.bin").write_bytes(block)
            (BACKUP / "tail.bin").write_bytes(old_tail)
            original_size = asar.stat().st_size
            (BACKUP / "meta.json").write_text(json.dumps({
                "asar": str(asar),
                "target_offset": old_offset,
                "original_file_size": original_size,
                "original_header_sha256": current_header,
                "patched_header_sha256": hashlib.sha256(new_block).hexdigest(),
                "patched_file_size": original_size + delta,
                "delta": delta,
            }, ensure_ascii=False, indent=2), encoding="utf-8")
        else:
            # 同一份安装上重复 apply：只更新“当前应是什么样”的标记。
            meta["patched_header_sha256"] = hashlib.sha256(new_block).hexdigest()
            meta["patched_file_size"] = asar.stat().st_size + delta
            meta["delta"] = delta
            (BACKUP / "meta.json").write_text(
                json.dumps(meta, ensure_ascii=False, indent=2), encoding="utf-8")

        f.seek(tail_start)
        f.write(new_tail)
        f.truncate()
        f.seek(8)
        f.write(new_block)

    check(asar)


def check(asar: Path) -> None:
    info = find_target(asar)
    body = info["body"]
    has = MARKER.encode() in body
    size_ok = len(str(info["target"]["size"])) == len(str(len(body)))
    hashed = hashlib.sha256(body).hexdigest()
    integrity_ok = hashed == info["target"]["integrity"]["hash"]
    state = "已打补丁" if has else "原始状态"
    print(f"app.asar : {asar}")
    print(f"{TARGET} : {len(body)} 字节 · {state}")
    print(f"integrity: {'一致' if integrity_ok else '不一致'} · size 位数{'正常' if size_ok else '异常'}")
    print(f"备份     : {'有' if (BACKUP / 'meta.json').exists() else '无'}")


def revert(asar: Path, force: bool = False) -> None:
    meta_path = BACKUP / "meta.json"
    if not meta_path.exists():
        raise SystemExit("没有备份，无法回滚")
    meta = json.loads(meta_path.read_text(encoding="utf-8"))
    header = (BACKUP / "header.bin").read_bytes()
    tail = (BACKUP / "tail.bin").read_bytes()

    with asar.open("r+b") as f:
        header_size, block, text, _ = read_archive(f)
        current = hashlib.sha256(block).hexdigest()
        if current != meta["patched_header_sha256"] and not force:
            raise SystemExit(
                "当前 app.asar 不是打过补丁的那一份（可能被更新覆盖）。\n"
                "确认要强行覆盖备份的话加 --force；否则手动删掉备份即可。")
        f.seek(0)
        f.write(header)
        f.seek(meta["target_offset"])
        f.write(tail)
        f.truncate(meta["original_file_size"])
    print("已回滚，重启 ZCode 生效。")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("action", nargs="?", default="apply",
                    choices=["check", "apply", "revert"])
    ap.add_argument("--asar", type=Path, default=DEFAULT_ASAR)
    ap.add_argument("--force", action="store_true", help="回滚时忽略 header 校验")
    args = ap.parse_args()
    if not args.asar.exists():
        raise SystemExit(f"找不到 {args.asar}")
    if args.action == "apply":
        apply(args.asar)
    elif args.action == "revert":
        revert(args.asar, args.force)
    else:
        check(args.asar)
    return 0


if __name__ == "__main__":
    sys.exit(main())
