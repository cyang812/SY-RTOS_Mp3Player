"""UART RX command controller, live monitor, and automated test runner.

Communicates with the STM32F746G-DISCO ST-LINK VCP (115200 8N1) in full duplex:
a background reader thread continuously monitors and records UART output
([boot], [mp3], [fault], [ui], [stack], [cmd]) while commands are sent over
UART RX.
"""

from __future__ import annotations

import argparse
import collections
import dataclasses
import json
import pathlib
import queue
import sys
import threading
import time
from typing import Any, Callable


def parse_kv_line(line: str) -> tuple[str, list[str], dict[str, str]]:
    """Parse a tagged console line like '[cmd] ok play path=a.mp3 start_ms=0'."""
    parts = line.strip().split()
    if not parts:
        return "", [], {}
    tag = parts[0]
    positional: list[str] = []
    fields: dict[str, str] = {}
    for token in parts[1:]:
        if "=" in token:
            key, _, value = token.partition("=")
            fields[key] = value
        else:
            positional.append(token)
    return tag, positional, fields


@dataclasses.dataclass
class CommandResult:
    ok: bool
    command: str
    fields: dict[str, str]
    items: list[dict[str, str]]
    raw_line: str


class BoardSession:
    """Full-duplex UART session: monitors TX continuously while sending RX commands."""

    def __init__(
        self,
        port: Any,
        *,
        echo: bool = True,
        log_file: Any = None,
        output_cb: Callable[[str], None] | None = None,
    ) -> None:
        self._port = port
        self._echo = echo
        self._log_file = log_file
        self._output_cb = output_cb
        self._stop = threading.Event()
        self._lock = threading.Lock()
        self._cmd_queue: queue.Queue[tuple[str, list[str], dict[str, str], str]] = queue.Queue()
        self._telemetry: dict[str, dict[str, str]] = {}
        self._telemetry_history: collections.deque[tuple[str, dict[str, str]]] = collections.deque(maxlen=256)
        self._faults: list[str] = []
        self._lines: list[str] = []
        self._reader_error: Exception | None = None
        self._thread = threading.Thread(target=self._reader_loop, name="uart-monitor", daemon=True)

    def start(self) -> None:
        self._thread.start()

    def close(self) -> None:
        self._stop.set()
        try:
            self._port.close()
        except Exception:
            pass
        if self._thread.is_alive():
            self._thread.join(timeout=2.0)

    def __enter__(self) -> "BoardSession":
        self.start()
        return self

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        self.close()

    def _emit_line(self, line: str) -> None:
        if self._log_file is not None:
            self._log_file.write(line + "\n")
            self._log_file.flush()
        if self._output_cb is not None:
            self._output_cb(line)
        elif self._echo:
            print(line, flush=True)

    def _record_line(self, line: str) -> None:
        tag, positional, fields = parse_kv_line(line)
        with self._lock:
            self._lines.append(line)
            if tag in ("[mp3]", "[fault]", "[ui]", "[stack]"):
                self._telemetry[tag] = fields
                self._telemetry_history.append((tag, fields))
                if tag == "[mp3]":
                    if fields.get("state") == "ERROR":
                        self._faults.append(f"player state ERROR: {line}")
                    for counter in ("underrun", "sd_err", "dec_err"):
                        if fields.get(counter, "0") != "0":
                            self._faults.append(f"nonzero {counter}: {line}")
                elif tag == "[fault]":
                    for key, expected in (
                        ("first", "NONE/NONE:0"),
                        ("last", "NONE/NONE:0"),
                        ("sd", "0/0x0/0/0"),
                        ("audio", "0x0/0x0"),
                        ("i2c", "0/0x0"),
                        ("uart", "NONE/0/0/0x0"),
                    ):
                        if key in fields and fields[key] != expected:
                            self._faults.append(f"fault {key}={fields[key]}: {line}")
                elif tag == "[ui]":
                    if fields.get("fault", "0") != "0" or fields.get("fatal_uart_err", "0") != "0":
                        self._faults.append(f"ui fault: {line}")
                    if fields.get("assert", "-:0") != "-:0":
                        self._faults.append(f"ui assert: {line}")
            elif tag == "[ui-fatal]":
                self._faults.append(f"fatal: {line}")
        if tag == "[cmd]":
            self._cmd_queue.put((tag, positional, fields, line))
        self._emit_line(line)

    def _reader_loop(self) -> None:
        buf = bytearray()
        while not self._stop.is_set():
            try:
                chunk = self._port.readline()
            except Exception as exc:
                if not self._stop.is_set():
                    self._reader_error = exc
                break
            if not chunk:
                continue
            buf.extend(chunk)
            if b"\n" in buf or b"\r" in buf:
                text = bytes(buf).decode("utf-8", errors="replace")
                buf.clear()
                for raw in text.splitlines():
                    line = raw.strip()
                    if line:
                        self._record_line(line)

    def send_raw(self, command: str) -> None:
        payload = (command.rstrip("\r\n") + "\n").encode("utf-8")
        self._port.write(payload)
        if hasattr(self._port, "flush"):
            self._port.flush()

    def send_cmd(self, command: str, *, timeout: float = 3.0) -> CommandResult:
        while True:
            try:
                self._cmd_queue.get_nowait()
            except queue.Empty:
                break
        self.send_raw(command)
        deadline = time.monotonic() + timeout
        items: list[dict[str, str]] = []
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError(f"timed out waiting for [cmd] response to: {command}")
            try:
                _, positional, fields, raw = self._cmd_queue.get(timeout=min(remaining, 0.2))
            except queue.Empty:
                if self._reader_error is not None:
                    raise RuntimeError(f"UART reader failed: {self._reader_error}") from self._reader_error
                continue
            if not positional:
                continue
            kind = positional[0]
            if kind == "item":
                items.append(fields)
            elif kind in ("ok", "err"):
                cmd_name = positional[1] if len(positional) > 1 else ""
                return CommandResult(
                    ok=(kind == "ok"),
                    command=cmd_name,
                    fields=fields,
                    items=items,
                    raw_line=raw,
                )

    def latest_telemetry(self, tag: str) -> dict[str, str] | None:
        with self._lock:
            value = self._telemetry.get(tag)
            return dict(value) if value is not None else None

    def faults(self) -> list[str]:
        with self._lock:
            return list(self._faults)

    def wait_for_state(self, expected_state: str, *, timeout: float = 5.0) -> dict[str, str]:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            res = self.send_cmd("status", timeout=min(2.0, max(0.5, deadline - time.monotonic())))
            if not res.ok:
                raise RuntimeError(f"status failed: {res.raw_line}")
            if res.fields.get("state") == expected_state:
                return res.fields
            time.sleep(0.15)
        raise TimeoutError(f"board did not reach state={expected_state} within {timeout:.1f}s")


def run_smoke_test(
    session: BoardSession,
    *,
    play_seconds: float = 4.0,
    track_index: int = 0,
) -> dict[str, Any]:
    """Run an automated command + telemetry smoke test over UART RX/TX."""
    summary: dict[str, Any] = {"steps": [], "played_track": None}

    def require_ok(cmd: str, timeout: float = 3.0) -> CommandResult:
        res = session.send_cmd(cmd, timeout=timeout)
        summary["steps"].append({"cmd": cmd, "ok": res.ok, "reply": res.raw_line})
        if not res.ok:
            raise RuntimeError(f"command failed: {cmd!r} -> {res.raw_line}")
        return res

    require_ok("ping")
    initial_status = require_ok("status")
    tracks = require_ok("tracks 0 16")
    total_tracks = int(tracks.fields.get("total", "0"), 10)
    summary["total_tracks"] = total_tracks
    summary["initial_state"] = initial_status.fields.get("state")

    if total_tracks > 0:
        selected = min(track_index, total_tracks - 1)
        require_ok("vol 35")
        require_ok("mute off")
        require_ok("eq flat")
        require_ok("route hp")
        play_res = require_ok(f"play {selected}")
        summary["played_track"] = play_res.fields.get("path")
        session.wait_for_state("PLAYING", timeout=5.0)

        start_mp3 = session.latest_telemetry("[mp3]")
        deadline = time.monotonic() + play_seconds
        while time.monotonic() < deadline:
            time.sleep(0.2)
            if session.faults():
                raise RuntimeError(f"telemetry fault during playback: {session.faults()[0]}")
        end_mp3 = session.latest_telemetry("[mp3]")
        if start_mp3 and end_mp3:
            start_played = int(start_mp3.get("played", "0"), 10)
            end_played = int(end_mp3.get("played", "0"), 10)
            summary["played_delta_frames"] = end_played - start_played
            if end_played <= start_played:
                raise RuntimeError("playback did not advance sample frames during smoke window")

        require_ok("pause")
        session.wait_for_state("PAUSED", timeout=3.0)
        require_ok("resume")
        session.wait_for_state("PLAYING", timeout=3.0)
        require_ok("eq bass")
        require_ok("eq flat")
        require_ok("mute on")
        require_ok("mute off")
        require_ok("stop")
        session.wait_for_state("STOPPED", timeout=4.0)

    screen_off = require_ok("screen off")
    if screen_off.fields.get("on") != "0":
        raise RuntimeError(f"expected screen on=0, got: {screen_off.raw_line}")
    screen_on = require_ok("screen on")
    if screen_on.fields.get("on") != "1":
        raise RuntimeError(f"expected screen on=1, got: {screen_on.raw_line}")

    final_status = require_ok("status")
    summary["final_status"] = final_status.fields
    faults = session.faults()
    summary["faults"] = faults
    if faults:
        raise RuntimeError(f"telemetry faults observed: {faults[0]}")
    return summary


def _open_serial(port_name: str, baud: int) -> Any:
    try:
        import serial  # type: ignore[import-untyped]
    except ImportError as exc:
        raise SystemExit("pyserial is required (pip install pyserial)") from exc
    return serial.Serial(port=port_name, baudrate=baud, timeout=0.2, write_timeout=2.0)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Control and monitor SY-RTOS MP3 Player over UART.")
    sub = parser.add_subparsers(dest="mode", required=True)

    def add_common(p: argparse.ArgumentParser) -> None:
        p.add_argument("--port", required=True, help="Serial port (e.g. COM5 or /dev/ttyACM0)")
        p.add_argument("--baud", type=int, default=115200, help="Baud rate (default: 115200)")
        p.add_argument("--log", type=pathlib.Path, help="Optional file path to record raw UART output")

    p_mon = sub.add_parser("monitor", help="Live UART monitor with interactive command prompt")
    add_common(p_mon)

    p_send = sub.add_parser("send", help="Send one command and print response while monitoring")
    add_common(p_send)
    p_send.add_argument("--timeout", type=float, default=3.0)
    p_send.add_argument("command", nargs="+", help="Command and arguments to send")

    p_smoke = sub.add_parser("smoke", help="Run automated UART RX/TX board smoke test")
    add_common(p_smoke)
    p_smoke.add_argument("--play-seconds", type=float, default=4.0)
    p_smoke.add_argument("--track", type=int, default=0)
    p_smoke.add_argument("--quiet", action="store_true", help="Suppress live UART line printing")

    args = parser.parse_args(argv)
    log_handle = args.log.open("w", encoding="utf-8") if args.log else None
    try:
        ser = _open_serial(args.port, args.baud)
        echo = not getattr(args, "quiet", False)
        with BoardSession(ser, echo=echo, log_file=log_handle) as session:
            if args.mode == "monitor":
                print("Monitoring UART TX; type commands and press Enter (Ctrl+C to exit).", flush=True)
                try:
                    for line in sys.stdin:
                        cmd = line.strip()
                        if cmd:
                            session.send_raw(cmd)
                except KeyboardInterrupt:
                    return 0
                return 0
            if args.mode == "send":
                cmd = " ".join(args.command)
                res = session.send_cmd(cmd, timeout=args.timeout)
                return 0 if res.ok else 1
            summary = run_smoke_test(session, play_seconds=args.play_seconds, track_index=args.track)
            print(json.dumps(summary, indent=2))
            return 0
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    finally:
        if log_handle is not None:
            log_handle.close()


if __name__ == "__main__":
    raise SystemExit(main())
