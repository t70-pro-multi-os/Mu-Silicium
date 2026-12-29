# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Show the actual QEMU display and boot log in a local, read-only page."""
from html import escape
import json
from pathlib import Path
import re
import socket
import tempfile
import threading
import time


def _command(stream, name, arguments=None):
    request = {"execute": name, "id": name}
    if arguments is not None:
        request["arguments"] = arguments
    stream.write(json.dumps(request).encode("ascii") + b"\n")
    stream.flush()
    while line := stream.readline():
        reply = json.loads(line)
        if reply.get("id") == name:
            if "return" not in reply:
                raise RuntimeError(f"{name}: {reply.get('error', reply)}")
            return reply["return"]
    raise RuntimeError(f"QEMU closed the monitor during {name}")


class QemuView:
    def __init__(self, output, serial, cpu, checkpoint):
        self.output = output
        self.serial = serial
        self.cpu = cpu
        self.checkpoint = checkpoint
        self.scratch = tempfile.TemporaryDirectory(prefix="xnu-view-", dir=output.parents[1])
        self.socket = Path(self.scratch.name) / "qmp.sock"
        self.frame = self.output / "screen.png"
        self.page = self.output / "index.html"
        self.stop = threading.Event()
        self.thread = None
        self.captured = False
        self.screen_error = ""
        self.output.mkdir(exist_ok=True)
        self.write_page("시작 준비", "QEMU의 화면과 직렬 로그를 기다리고 있습니다.", running=True)

    def _capture(self):
        target = self.output / ".screen.tmp"
        try:
            with socket.socket(socket.AF_UNIX) as conn:
                conn.settimeout(2)
                conn.connect(str(self.socket))
                with conn.makefile("rwb") as stream:
                    hello = json.loads(stream.readline())
                    if "QMP" not in hello:
                        raise RuntimeError("Unexpected QEMU monitor greeting")
                    _command(stream, "qmp_capabilities")
                    _command(stream, "screendump", {"filename": str(target), "format": "png"})
            with target.open("rb") as handle:
                if handle.read(8) != b"\x89PNG\r\n\x1a\n":
                    raise ValueError("QEMU did not return a PNG frame")
            target.replace(self.frame)
            self.captured = True
            self.screen_error = ""
        except (OSError, ValueError, RuntimeError) as error:
            self.screen_error = str(error)
        finally:
            target.unlink(missing_ok=True)

    def _serial_text(self):
        try:
            with self.serial.open("rb") as stream:
                stream.seek(max(0, self.serial.stat().st_size - 32768))
                text = stream.read(32768).decode("utf-8", "replace")
        except FileNotFoundError:
            return ""
        # OVMF sends terminal positioning commands to the serial channel.
        return re.sub(r"\x1b\[[0-?]*[ -/]*[@-~]", "", text).replace("\r", "")

    def write_page(self, state, detail, running=False, kernel_log=""):
        frame = (f'<img src="screen.png?{time.time_ns()}" alt="Actual QEMU framebuffer">'
                 if self.captured else '<div class="waiting">QEMU 화면 대기 중</div>')
        refresh = '<meta http-equiv="refresh" content="2">' if running else ""
        serial = self._serial_text()
        page = f"""<!doctype html>
<html lang="ko">
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
{refresh}
<title>MT6789 · QEMU</title>
<style>
:root {{ color-scheme:dark; background:#11151a; color:#e2e8ef; font:16px system-ui,sans-serif }}
body {{ max-width:1550px; margin:0 auto; padding:28px }}
h1 {{ margin:0 0 6px; font-size:1.6rem; font-weight:650 }}
h2 {{ margin:0 0 10px; font-size:.9rem; font-weight:600; color:#acc0d2 }}
p {{ margin:7px 0; color:#b9c8d4 }}
strong {{ color:#b3e8ca }}
main {{ display:grid; grid-template-columns:minmax(0,1.25fr) minmax(0,1fr); gap:16px; margin-top:22px }}
section {{ min-width:0; padding:14px; background:#191e26; border:1px solid #303c49; border-radius:8px }}
img {{ width:100%; height:auto; display:block; background:#080b0e; image-rendering:auto }}
.waiting {{ aspect-ratio:4/3; display:grid; place-items:center; background:#0c1015; color:#9db0c2 }}
pre {{ overflow:auto; max-height:42vh; margin:0 0 10px; padding:10px; background:#0e1217;
      color:#d6e1ea; font:12px/1.45 "IBM Plex Mono",ui-monospace,monospace; white-space:pre-wrap; overflow-wrap:anywhere }}
@media(max-width:900px) {{ main {{ grid-template-columns:1fr }} }}
</style>
<h1>MT6789 · QEMU</h1>
<p><strong>{escape(state)}</strong> · {escape(self.cpu)} · {escape(self.checkpoint)}</p>
<p>{escape(detail)}</p>
<main>
<section><h2>QEMU 화면</h2><a href="screen.png" target="_blank">{frame}</a></section>
<section><h2>직렬 로그</h2><pre>{escape(serial or "직렬 로그 대기 중")}</pre>
<h2>XNU 로그</h2><pre>{escape(kernel_log[-20000:] or "XNU 관측 기록 대기 중")}</pre></section>
</main>
"""
        temporary = self.output / ".index.tmp"
        try:
            temporary.write_text(page, encoding="utf-8")
            temporary.replace(self.page)
        finally:
            temporary.unlink(missing_ok=True)

    def start(self):
        def run():
            while not self.stop.is_set():
                self._capture()
                self.write_page("시험 중", "QEMU 부팅 로그를 수집하고 있습니다.", running=True)
                self.stop.wait(0.65)

        self.thread = threading.Thread(target=run, daemon=True)
        self.thread.start()

    def capture_last_frame(self):
        self.stop.set()
        if self.thread is not None:
            self.thread.join()
        self._capture()

    def finish(self, report):
        observation = report.get("observation", {})
        passed = report.get("status") == "passed"
        state = "체크포인트 도달" if passed else "시험 중단"
        detail = f"검증한 정지 지점 {observation.get('stop', '없음')}"
        if passed and report.get("security_interfaces_observed") == {"image4": True, "amfi": True}:
            detail += " · 원본 Image4·AMFI 등록 확인"
        auth = report.get("root_authentication")
        if auth:
            state = "루트 볼륨 인증 통과" if auth["authenticated"] else "루트 볼륨 인증 거부"
            errno_names = {80: "EAUTH", 102: "EOPNOTSUPP"}
            errno = auth["error"]
            code = errno_names.get(errno, "errno")
            detail += f" · {auth.get('filesystem')} · {code} ({errno}) · 사용자 공간 진입 전"
            missing = auth.get("missing_dt_inputs_reported_by_apfs", [])
            if missing:
                detail += " · APFS가 찾지 못한 기기 트리 속성 " + ", ".join(missing)
        if report.get("error"):
            detail += " · " + str(report["error"])
        if not self.captured and self.screen_error:
            detail += " · 화면 캡처 " + self.screen_error
        try:
            self.write_page(state, detail, kernel_log=observation.get("kernel_log_tail", ""))
        finally:
            self.scratch.cleanup()
