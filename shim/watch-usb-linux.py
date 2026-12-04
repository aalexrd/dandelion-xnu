#!/usr/bin/env python3
"""Persistent, reconnecting CDC-ACM CLOG receiver for Linux.

Captures raw binary trace frames from the MT6765 MUSB CDC-ACM shim
(default USB VID 1209, PID 0001), asserting DTR/RTS on open so the
shim flushes its buffered trace ring. Writes one session-*.bin file
per USB attachment and an events.log in the capture directory.
"""
import argparse
import datetime
import errno
import fcntl
import os
from pathlib import Path
import select
import struct
import subprocess
import sys
import termios
import time
import tty

DEFAULT_VID = "1209"
DEFAULT_PID = "0001"
DEFAULT_OUTPUT_ROOT = Path(__file__).resolve().parents[2] / "usb-captures"
DECODER_PATH = Path(__file__).resolve().parent / "decode-cactus-usb.py"


def find_matching_port(vid: str, pid: str, explicit_port: str | None) -> str | None:
    if explicit_port:
        return explicit_port if os.path.exists(explicit_port) else None

    want_vid = vid.lower().lstrip("0x").zfill(4)
    want_pid = pid.lower().lstrip("0x").zfill(4)
    sys_tty = Path("/sys/class/tty")
    if not sys_tty.exists():
        return None

    for entry in sorted(sys_tty.glob("ttyACM*")):
        dev_link = entry / "device"
        if not dev_link.exists():
            continue
        cur = dev_link.resolve()
        for _ in range(6):
            v_file = cur / "idVendor"
            p_file = cur / "idProduct"
            if v_file.is_file() and p_file.is_file():
                try:
                    v = v_file.read_text(encoding="utf-8").strip().lower()
                    p = p_file.read_text(encoding="utf-8").strip().lower()
                except OSError:
                    break
                if v == want_vid and p == want_pid:
                    dev_node = f"/dev/{entry.name}"
                    if os.path.exists(dev_node):
                        return dev_node
                break
            if cur.parent == cur:
                break
            cur = cur.parent
    return None


def open_cdc_raw(port_path: str) -> int:
    fd = os.open(port_path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        tty.setraw(fd, when=termios.TCSANOW)
        attrs = termios.tcgetattr(fd)
        attrs[2] |= termios.CLOCAL | termios.CREAD
        if hasattr(termios, "cfsetspeed"):
            termios.cfsetspeed(attrs, termios.B115200)
        else:
            attrs[4] = termios.B115200
            attrs[5] = termios.B115200
        attrs[6][termios.VMIN] = 0
        attrs[6][termios.VTIME] = 0
        termios.tcsetattr(fd, termios.TCSANOW, attrs)
        termios.tcflush(fd, termios.TCIOFLUSH)
        # Assert DTR and RTS so the shim's MUSB CDC driver detects a host terminal.
        bits = struct.pack("I", termios.TIOCM_DTR | termios.TIOCM_RTS)
        fcntl.ioctl(fd, termios.TIOCMBIS, bits)
    except Exception:
        os.close(fd)
        raise
    return fd


def main() -> int:
    ap = argparse.ArgumentParser(description="Capture raw MUSB CDC CLOG frames on Linux")
    ap.add_argument("--seconds", type=int, default=0, help="Capture duration in seconds (0 = until Ctrl-C)")
    ap.add_argument("--vid", default=DEFAULT_VID, help="USB Vendor ID hex (default: 1209)")
    ap.add_argument("--pid", default=DEFAULT_PID, help="USB Product ID hex (default: 0001)")
    ap.add_argument("--port", default=None, help="Explicit tty device path (e.g. /dev/ttyACM0)")
    ap.add_argument("--output-dir", type=Path, default=None, help="Directory for session captures and events.log")
    ap.add_argument("--poll-ms", type=int, default=100, help="Device discovery poll interval in ms (default: 100)")
    ap.add_argument("--skip-decode", action="store_true", help="Do not invoke decode-cactus-usb.py after each session")
    args = ap.parse_args()

    if args.seconds < 0 or args.poll_ms < 20:
        ap.error("--seconds must be >= 0 and --poll-ms must be >= 20")

    started = datetime.datetime.now()
    if args.output_dir is not None:
        run_dir = args.output_dir
    else:
        run_dir = DEFAULT_OUTPUT_ROOT / f"stage-dandelion-{started.strftime('%Y%m%d-%H%M%S-%f')[:-3]}"
    run_dir.mkdir(parents=True, exist_ok=True)
    events_path = run_dir / "events.log"

    deadline = None if args.seconds == 0 else time.monotonic() + args.seconds
    session_idx = 0
    total_bytes = 0

    with events_path.open("a", encoding="utf-8") as log_f:
        def log_event(msg: str) -> None:
            ts = datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]
            line = f"{ts} {msg}"
            log_f.write(line + "\n")
            log_f.flush()
            print(line, flush=True)

        log_event(
            f"START dir={run_dir} seconds={args.seconds} vid={args.vid} pid={args.pid}"
            + (f" port={args.port}" if args.port else "")
        )

        fd: int | None = None
        out_f = None
        session_path: Path | None = None
        session_bytes = 0
        active_port: str | None = None

        def close_session(reason: str) -> None:
            nonlocal fd, out_f, session_path, session_bytes, active_port
            if fd is not None:
                try:
                    os.close(fd)
                except OSError:
                    pass
                fd = None
            if out_f is not None:
                out_f.flush()
                out_f.close()
                out_f = None
            if session_path is not None:
                log_event(f"CLOSE session={session_idx} port={active_port} bytes={session_bytes} reason={reason}")
                if session_bytes > 0 and not args.skip_decode and DECODER_PATH.is_file():
                    res = subprocess.run(
                        [sys.executable, str(DECODER_PATH), str(session_path), "--show", "90"],
                        text=True,
                        capture_output=True,
                    )
                    if res.stdout:
                        print(res.stdout, end="", flush=True)
                    if res.stderr:
                        print(res.stderr, end="", file=sys.stderr, flush=True)
                session_path = None
                session_bytes = 0
                active_port = None

        try:
            while deadline is None or time.monotonic() < deadline:
                if fd is None:
                    port = find_matching_port(args.vid, args.pid, args.port)
                    if port is not None:
                        try:
                            fd = open_cdc_raw(port)
                            session_idx += 1
                            ts = datetime.datetime.now().strftime("%H%M%S-%f")[:-3]
                            session_path = run_dir / f"session-{session_idx:03d}-{ts}.bin"
                            out_f = session_path.open("wb")
                            active_port = port
                            session_bytes = 0
                            log_event(f"OPEN session={session_idx} port={port} file={session_path.name}")
                        except OSError as exc:
                            log_event(f"OPEN_ERR port={port} err={exc}")
                            if fd is not None:
                                os.close(fd)
                                fd = None
                            time.sleep(args.poll_ms / 1000.0)
                    else:
                        time.sleep(args.poll_ms / 1000.0)
                else:
                    wait_s = 0.2
                    if deadline is not None:
                        wait_s = max(0.0, min(wait_s, deadline - time.monotonic()))
                    rlist, _, _ = select.select([fd], [], [], wait_s)
                    if rlist:
                        try:
                            chunk = os.read(fd, 8192)
                        except BlockingIOError:
                            continue
                        except OSError as exc:
                            if exc.errno in (errno.EAGAIN, errno.EWOULDBLOCK):
                                continue
                            close_session(f"read_err:{exc.errno}")
                            continue
                        if not chunk:
                            close_session("eof")
                            continue
                        out_f.write(chunk)
                        out_f.flush()
                        session_bytes += len(chunk)
                        total_bytes += len(chunk)
        except KeyboardInterrupt:
            close_session("sigint")
            log_event(f"STOP sigint sessions={session_idx} total_bytes={total_bytes}")
            return 0

        close_session("timeout")
        log_event(f"STOP timeout sessions={session_idx} total_bytes={total_bytes}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
