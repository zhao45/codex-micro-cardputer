"""Display the shortest reported Codex window on Cardputer ADV over USB."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
from datetime import datetime
import json
import math
import os
import queue
import shutil
import struct
import subprocess
import sys
import threading
import time

VID, PID = 0x303A, 0x8360
PAGE, USAGE = 0xFF42, 1
REFRESH = 120
MAX_AGE = 420
# HID report ID, magic, window minutes, remaining %, local MM DD hh mm, TTL, padding.
REPORT = struct.Struct("<B4sIBBBBBHx")


@dataclass(frozen=True)
class Window:
    minutes: int
    left: int
    reset: int | None


def shortest(result: dict, now: float) -> Window | None:
    buckets = result.get("rateLimitsByLimitId")
    if not isinstance(buckets, dict) or not buckets:
        buckets = {"codex": result.get("rateLimits")}
    choices = []
    for name, bucket in buckets.items():
        if not isinstance(bucket, dict):
            continue
        for key in ("primary", "secondary"):
            w = bucket.get(key)
            if not isinstance(w, dict):
                continue
            mins, used, reset = (w.get(k) for k in
                                 ("windowDurationMins", "usedPercent", "resetsAt"))
            if type(mins) is not int or not 0 < mins <= 0xFFFFFFFF:
                continue
            if type(used) not in (float, int) or not 0 <= used <= 100:
                continue
            if reset is not None:
                if type(reset) is not int or reset <= now or reset > 253402300799:
                    continue
            choices.append((Window(mins, math.floor(100 - used), reset), name))
    if not choices:
        return None
    # A short window always wins. Prefer the ordinary Codex bucket on ties.
    return min(choices, key=lambda p: (p[0].minutes, p[1] != "codex",
                                       p[0].left, p[0].reset or math.inf, p[1]))[0]


def packet(w: Window | None, now: float) -> bytes:
    if w is None or (w.reset is not None and w.reset <= now):
        return REPORT.pack(1, b"CQU1", 0, 0, 0, 0, 0, 0, 0)
    month = day = hour = minute = 0
    ttl = MAX_AGE
    if w.reset is not None:
        local = datetime.fromtimestamp(w.reset)
        month, day, hour, minute = local.month, local.day, local.hour, local.minute
        ttl = min(ttl, math.ceil(w.reset - now))
    return REPORT.pack(1, b"CQU1", w.minutes, w.left, month, day, hour, minute, ttl)


def find_codex() -> str | None:
    exe = shutil.which("codex")
    if exe:
        return exe
    if sys.platform != "win32":
        return None
    # The Microsoft Store/WinGet desktop package installs the CLI inside its
    # protected package directory and may not create a codex.exe PATH alias.
    try:
        result = subprocess.run(
            ["powershell.exe", "-NoProfile", "-NonInteractive", "-Command",
             "(Get-AppxPackage -Name OpenAI.Codex | Select-Object -First 1 -ExpandProperty InstallLocation)"],
            check=True, capture_output=True, text=True, timeout=10,
        )
    except (OSError, subprocess.SubprocessError):
        return None
    install = result.stdout.strip()
    if not install:
        return None
    candidate = os.path.join(install, "app", "resources", "codex.exe")
    return candidate if os.path.isfile(candidate) else None


def read_limits(command=None, timeout=25) -> dict:
    if command is None:
        exe = find_codex()
        if not exe:
            raise RuntimeError("Codex CLI missing. Install OpenAI Codex and run codex login.")
        command = [exe, "app-server", "--listen", "stdio://"]
    # Read only the current CLI account. Never read auth.json or forward credentials.
    proc = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.DEVNULL, text=True, encoding="utf-8")
    messages = queue.Queue()

    def reader():
        try:
            for line in proc.stdout:
                try:
                    msg = json.loads(line)
                except ValueError:
                    continue
                if isinstance(msg, dict) and "id" in msg and "method" not in msg:
                    messages.put(msg)
        finally:
            messages.put(None)

    thread = threading.Thread(target=reader, daemon=True)
    thread.start()

    def send(obj):
        proc.stdin.write(json.dumps(obj) + "\n")
        proc.stdin.flush()

    def receive(request_id):
        deadline = time.monotonic() + timeout
        while True:
            try:
                msg = messages.get(timeout=max(0, deadline - time.monotonic()))
            except queue.Empty as exc:
                raise RuntimeError("Codex app-server timed out.") from exc
            if msg is None:
                raise RuntimeError("Codex app-server closed unexpectedly.")
            if msg["id"] != request_id:
                continue
            if "error" in msg or not isinstance(msg.get("result"), dict):
                raise RuntimeError("Usage unavailable. Check codex login status and network.")
            return msg["result"]

    try:
        send({"method": "initialize", "id": 1, "params": {
            "clientInfo": {"name": "cardputer_usage", "title": "Cardputer", "version": "1.0"},
            "capabilities": None}})
        receive(1)
        send({"method": "initialized", "params": {}})
        send({"method": "account/rateLimits/read", "id": 2})
        return receive(2)
    finally:
        try:
            proc.stdin.close()
        except OSError:
            pass
        try:
            proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        thread.join(timeout=1)
        if not thread.is_alive():
            proc.stdout.close()


def find_device(hid):
    paths = [d["path"] for d in hid.enumerate(VID, PID)
             if d.get("usage_page") == PAGE and d.get("usage") == USAGE]
    if len(paths) > 1:
        raise RuntimeError("Multiple Cardputers. Connect only the intended display.")
    return paths[0] if paths else None


def transmit(hid, path, data):
    device = hid.device()
    try:
        device.open_path(path)
        if device.send_feature_report(data) != len(data):
            raise OSError("Incomplete usage report.")
    finally:
        device.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dry-run", action="store_true", help="read once without USB")
    parser.add_argument("--once", action="store_true", help="send once and exit")
    args = parser.parse_args()
    if not args.dry_run:
        try:
            import hid
        except ImportError:
            sys.exit("Install hidapi with: py -m pip install hidapi")
    next_read = 0
    previous = None
    while True:
        try:
            path = None if args.dry_run else find_device(hid)
            if not args.dry_run and path is None:
                if previous is not None or not next_read:
                    print("Waiting for Cardputer usage HID over USB.", flush=True)
                previous, next_read = None, 1
                if args.once:
                    return 1
                time.sleep(3)
                continue
            if path != previous or time.monotonic() >= next_read:
                previous = path
                try:
                    result = read_limits()
                    w = shortest(result, time.time())
                    data = packet(w, time.time())
                except (RuntimeError, OSError, ValueError, OverflowError):
                    if not args.dry_run:
                        transmit(hid, path, packet(None, time.time()))
                    raise
                if not args.dry_run:
                    transmit(hid, path, data)
                delay = REFRESH
                if w is None:
                    print("No valid timed allowance. Display cleared.", flush=True)
                else:
                    reset = datetime.fromtimestamp(w.reset).strftime("%m/%d %H:%M") if w.reset else "--"
                    print(f"{w.minutes} min | {w.left}% left | reset {reset}", flush=True)
                    if w.reset:
                        delay = min(delay, max(2, w.reset - time.time() + 1))
                next_read = time.monotonic() + delay
                if args.once or args.dry_run:
                    return 0
            time.sleep(3)
        except (OSError, RuntimeError, ValueError, OverflowError) as exc:
            print(f"Usage update failed: {exc}", file=sys.stderr)
            if args.once or args.dry_run:
                return 1
            next_read = 0
            time.sleep(30)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        pass
