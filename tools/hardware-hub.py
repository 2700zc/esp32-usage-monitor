#!/usr/bin/env python3
"""本机硬件控制服务，给 ZCode 设置页「连接硬件」用。

页面在 file:// 源里，起不了进程；这个常驻服务补上这一层：

    GET  /state                      桥接状态 + 当前任务 + 日志尾巴
    POST /bridge/start|stop|restart  启停 bridge.py（桥接作为子进程）
    POST /job  {"action": "hooks"}   安装 ZCode 钩子
               {"action": "flash"}   刷写固件（python tools/flash.py --yes）
               {"action": "release"} 打发布包（python tools/make-release.py）

只绑 127.0.0.1。写接口要求 Origin 为 null（file:// 页面）或无 Origin，
并带 `X-ZCode-HW: 1` + `Content-Type: application/json`——网站的表单
POST 和 no-cors 请求都过不了这一关。

随开机启动：tools/hardware-hub.vbs（启动目录快捷方式指向它）。桥接由本
服务拉起，所以页面上的「启动桥接」在桥接没跑时也能点。
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from collections import deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
BRIDGE_DIR = REPO / "tools" / "agent-bridge"
BRIDGE_LOG = BRIDGE_DIR / "bridge.log"
NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)

CHILD_ENV = dict(os.environ, PYTHONIOENCODING="utf-8", PYTHONUTF8="1")

JOBS = {
    "hooks": ("安装 ZCode 钩子", [sys.executable, "tools/agent-bridge/install-hooks.py"]),
    "flash": ("刷写固件", [sys.executable, "tools/flash.py", "--yes"]),
    "release": ("打发布包", [sys.executable, "tools/make-release.py"]),
}


class Hub:
    def __init__(self, bridge_port: int) -> None:
        self.bridge_port = bridge_port
        self.lock = threading.Lock()
        self.proc: subprocess.Popen | None = None
        self.job: dict | None = None
        self.job_lock = threading.Lock()

    # ── 桥接 ──
    def bridge_detail(self) -> dict | None:
        url = f"http://127.0.0.1:{self.bridge_port}/status"
        try:
            with urllib.request.urlopen(url, timeout=0.6) as res:
                return json.loads(res.read().decode("utf-8"))
        except (urllib.error.URLError, OSError, ValueError):
            return None

    def bridge_running(self) -> bool:
        with self.lock:
            p = self.proc
        if p is not None and p.poll() is None:
            return True
        return self.bridge_detail() is not None

    def bridge_start(self) -> dict:
        with self.lock:
            if self.proc is not None and self.proc.poll() is None:
                return {"ok": True, "already": True, "managed": True}
            if self.bridge_detail() is not None:
                return {"ok": True, "already": True, "managed": False}
            script = BRIDGE_DIR / "bridge.py"
            if not script.exists():
                return {"ok": False, "error": f"找不到 {script}"}
            BRIDGE_LOG.parent.mkdir(parents=True, exist_ok=True)
            log = open(BRIDGE_LOG, "ab")
            self.proc = subprocess.Popen(
                [sys.executable, "bridge.py"],
                cwd=str(BRIDGE_DIR), stdout=log, stderr=subprocess.STDOUT,
                env=CHILD_ENV, creationflags=NO_WINDOW)
            log.close()
        for _ in range(40):
            if self.bridge_detail() is not None:
                return {"ok": True, "already": False, "managed": True}
            time.sleep(0.1)
        return {"ok": True, "already": False, "managed": True,
                "warning": "桥接已启动但还没响应 /status，看 bridge.log"}

    def bridge_stop(self) -> dict:
        with self.lock:
            p = self.proc
            self.proc = None
        if p is not None and p.poll() is None:
            p.terminate()
            try:
                p.wait(timeout=5)
            except subprocess.TimeoutExpired:
                p.kill()
            return {"ok": True}
        if self.bridge_detail() is not None:
            return {"ok": False,
                    "error": "桥接不是这个服务拉起的，界面上停不了；用任务管理器结束 python bridge.py，或先重启控制服务"}
        return {"ok": True, "already": True}

    def bridge_restart(self) -> dict:
        stopped = self.bridge_stop()
        if not stopped.get("ok"):
            return stopped
        time.sleep(0.4)
        return self.bridge_start()

    # ── 任务 ──
    def run_job(self, action: str) -> tuple[int, dict]:
        spec = JOBS.get(action)
        if spec is None:
            return 400, {"ok": False, "error": f"未知动作 {action}"}
        label, cmd = spec
        with self.job_lock:
            if self.job is not None and self.job["status"] == "running":
                return 409, {"ok": False, "error": f"「{self.job['label']}」还在跑"}
            job = {"id": int(time.time() * 1000), "action": action, "label": label,
                   "status": "running", "started": time.time(), "finished": None,
                   "code": None, "lines": deque(maxlen=200)}
            self.job = job
        threading.Thread(target=self._exec, args=(job, cmd), daemon=True).start()
        return 200, {"ok": True, "id": job["id"], "label": label}

    def _exec(self, job: dict, cmd: list[str]) -> None:
        try:
            proc = subprocess.Popen(
                cmd, cwd=str(REPO), stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                text=True, encoding="utf-8", errors="replace", env=CHILD_ENV,
                creationflags=NO_WINDOW)
            assert proc.stdout is not None
            for line in proc.stdout:
                job["lines"].append(line.rstrip("\r\n"))
            job["code"] = proc.wait()
            job["status"] = "done" if job["code"] == 0 else "failed"
        except OSError as exc:
            job["lines"].append(f"!! 启动失败：{exc}")
            job["status"] = "failed"
        finally:
            job["finished"] = time.time()

    def state(self) -> dict:
        detail = self.bridge_detail()
        with self.lock:
            managed = self.proc is not None and self.proc.poll() is None
        with self.job_lock:
            job = self.job
            snapshot = None if job is None else {
                "id": job["id"], "action": job["action"], "label": job["label"],
                "status": job["status"], "code": job["code"],
                "started": job["started"], "finished": job["finished"],
                "lines": list(job["lines"])[-40:],
            }
        return {
            "ok": True,
            "bridge": {
                "running": detail is not None,
                "managed": managed,
                "detail": detail,
            },
            "job": snapshot,
        }


def make_handler(hub: Hub):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def _cors(self) -> bool:
            return self.headers.get("Origin") in (None, "null")

        def _send(self, code: int, payload: dict) -> None:
            body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            if self._cors():
                self.send_header("Access-Control-Allow-Origin", "*")
                self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def _body(self) -> dict:
            try:
                length = int(self.headers.get("Content-Length", "0"))
            except ValueError:
                return {}
            if length <= 0 or length > 64 * 1024:
                return {}
            try:
                return json.loads(self.rfile.read(length).decode("utf-8"))
            except (UnicodeDecodeError, ValueError):
                return {}

        def do_OPTIONS(self) -> None:  # noqa: N802
            if not self._cors():
                self.send_response(403)
                self.send_header("Content-Length", "0")
                self.send_header("Connection", "close")
                self.end_headers()
                return
            self.send_response(204)
            self.send_header("Access-Control-Allow-Origin", "*")
            self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
            self.send_header("Access-Control-Allow-Headers", "content-type, x-zcode-hw")
            self.send_header("Access-Control-Max-Age", "600")
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()

        def do_GET(self) -> None:  # noqa: N802
            path = urlsplit(self.path).path
            if path == "/state":
                self._send(200, hub.state())
            else:
                self._send(404, {"ok": False, "error": "not found"})

        def do_POST(self) -> None:  # noqa: N802
            if not self._cors() or self.headers.get("X-ZCode-HW") != "1":
                self._send(403, {"ok": False, "error": "forbidden"})
                return
            ctype = (self.headers.get("Content-Type") or "").split(";")[0].strip().lower()
            if ctype != "application/json":
                self._send(415, {"ok": False, "error": "application/json required"})
                return
            path = urlsplit(self.path).path
            if path == "/bridge/start":
                self._send(200, hub.bridge_start())
            elif path == "/bridge/stop":
                self._send(200, hub.bridge_stop())
            elif path == "/bridge/restart":
                self._send(200, hub.bridge_restart())
            elif path == "/job":
                action = str(self._body().get("action", ""))
                code, payload = hub.run_job(action)
                self._send(code, payload)
            else:
                self._send(404, {"ok": False, "error": "not found"})

        def log_message(self, fmt: str, *args) -> None:
            pass

    return Handler


def main() -> int:
    ap = argparse.ArgumentParser(description="ZCode 连接硬件控制服务")
    ap.add_argument("--port", type=int, default=8786)
    ap.add_argument("--bridge-port", type=int, default=8787)
    ap.add_argument("--no-bridge-autostart", action="store_true")
    args = ap.parse_args()

    hub = Hub(args.bridge_port)
    if not args.no_bridge_autostart:
        result = hub.bridge_start()
        print(f"bridge: {result}", flush=True)

    server = ThreadingHTTPServer(("127.0.0.1", args.port), make_handler(hub))
    print(f"hardware hub on http://127.0.0.1:{args.port}  repo={REPO}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
