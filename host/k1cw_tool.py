#!/usr/bin/env python3
"""Host USB CDC utility for K1-CW Transceiver & Morse Trainer Firmware.

Zero external dependencies (uses Python stdlib termios + select).
Addresses the radio strictly via /dev/serial/by-id/ (or $K1_PORT).
Supports:
  - info            : read firmware version, multiboot slot/bank, callsign, freq, WPM
  - stats           : read and display Morse trainer progress & statistics
  - dsp             : read live RX Goertzel DSP peak pitch, offset, SNR, lock & RSSI
  - zbt             : trigger one-touch Auto-Zero-Beat onto incoming CW carrier
  - jack            : read live 3.5mm TRS paddle, SIDE1/2, PTT & BK4829 REG_64 telemetry
  - set-call CALL   : program operator callsign
  - set-mem N TEXT  : program CW memory slot N (1..8)
  - upload-text F   : upload a plain-text practice file (up to 1020 B) to File Player
  - cat CMD         : send a Kenwood TS-480 CW CAT command (e.g. 'FA;', 'KY CQ TEST;')
  - monitor         : live serial CW monitor (displays decoded/keyed CW stream)
"""

import argparse
import glob
import os
import select
import sys
import termios
import time


def resolve_port(explicit=None):
    if explicit:
        return explicit
    env_p = os.environ.get("K1_PORT")
    if env_p:
        return env_p
    matches = sorted(glob.glob("/dev/serial/by-id/usb-UV-K1_UV-K1_CW_*"))
    if not matches:
        matches = sorted(glob.glob("/dev/serial/by-id/usb-UV-K1_*"))
    if not matches:
        matches = sorted(glob.glob("/dev/serial/by-id/usb-PUYA_*"))
    if not matches:
        sys.exit("No UV-K1 / K1-CW USB serial port found under /dev/serial/by-id/ (set --port or $K1_PORT)")
    return matches[0]


class RawPort:
    def __init__(self, path, timeout=1.5):
        self.timeout = timeout
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
        attrs = termios.tcgetattr(self.fd)
        attrs[0] = 0
        attrs[1] = 0
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        attrs[3] = 0
        attrs[4] = attrs[5] = termios.B115200
        attrs[6][termios.VMIN] = 0
        attrs[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, attrs)
        termios.tcflush(self.fd, termios.TCIOFLUSH)

    def close(self):
        os.close(self.fd)

    def write(self, data: bytes):
        view = memoryview(data)
        while view:
            n = os.write(self.fd, view)
            view = view[n:]

    def readline(self, timeout=None) -> str:
        tmo = self.timeout if timeout is None else timeout
        buf = bytearray()
        deadline = time.monotonic() + tmo
        while time.monotonic() < deadline:
            left = max(0.0, deadline - time.monotonic())
            r, _, _ = select.select([self.fd], [], [], left)
            if not r:
                break
            ch = os.read(self.fd, 1)
            if not ch:
                break
            if ch == b"\n":
                break
            if ch != b"\r":
                buf.extend(ch)
        return buf.decode("ascii", errors="replace").strip()

    def read_until_semicolon(self, timeout=0.8) -> str:
        buf = bytearray()
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            left = max(0.0, deadline - time.monotonic())
            r, _, _ = select.select([self.fd], [], [], left)
            if not r:
                break
            chunk = os.read(self.fd, 64)
            if not chunk:
                break
            buf.extend(chunk)
            if b";" in chunk:
                break
        return buf.decode("ascii", errors="replace").strip()


def send_cmd(port: RawPort, line: str) -> str:
    port.write((line.strip() + "\r\n").encode("ascii"))
    return port.readline()


def cmd_upload_text(port: RawPort, path: str):
    with open(path, "r", encoding="utf-8", errors="ignore") as f:
        words = f.read().upper().split()
    if not words:
        sys.exit("Input text file is empty")

    # Pack chunks <= 76 chars strictly on word boundaries (total <= 1000 B)
    chunks = []
    cur = ""
    total = 0
    for w in words:
        add_len = len(w) + (1 if cur else 0)
        if total + add_len + 1 > 1000:
            break
        if cur and len(cur) + 1 + len(w) > 76:
            chunks.append(cur)
            cur = w
            total += len(w) + 1
        else:
            cur = f"{cur} {w}" if cur else w
            total += add_len
    if cur:
        chunks.append(cur)

    r = send_cmd(port, "!FILEBEGIN")
    if not r.startswith("OK"):
        sys.exit(f"Radio rejected !FILEBEGIN: {r}")
    for idx, chunk in enumerate(chunks):
        r = send_cmd(port, f"!F {chunk}")
        if not r.startswith("OK"):
            sys.exit(f"Upload failed at chunk {idx}: {r}")
    print(send_cmd(port, "!FILEEND"))


def cmd_monitor(port: RawPort):
    print("Monitoring K1-CW serial output (Ctrl+C to stop)...")
    try:
        while True:
            r, _, _ = select.select([port.fd], [], [], 0.2)
            if r:
                data = os.read(port.fd, 64)
                if data:
                    sys.stdout.write(data.decode("ascii", errors="replace"))
                    sys.stdout.flush()
    except KeyboardInterrupt:
        print()


def main():
    ap = argparse.ArgumentParser(description="K1-CW Host Utility")
    ap.add_argument("--port", help="Serial port path (/dev/serial/by-id/...)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info")
    sub.add_parser("stats")
    sub.add_parser("dsp")
    sub.add_parser("zbt")
    sub.add_parser("jack")
    p_call = sub.add_parser("set-call")
    p_call.add_argument("callsign")
    p_mem = sub.add_parser("set-mem")
    p_mem.add_argument("slot", type=int, choices=range(1, 9))
    p_mem.add_argument("text")
    p_up = sub.add_parser("upload-text")
    p_up.add_argument("file")
    p_cat = sub.add_parser("cat")
    p_cat.add_argument("command")
    sub.add_parser("monitor")
    args = ap.parse_args()

    port_path = resolve_port(args.port)
    port = RawPort(port_path)
    try:
        if args.cmd == "info":
            print(send_cmd(port, "!INFO"))
        elif args.cmd == "stats":
            print(send_cmd(port, "!STATS"))
        elif args.cmd == "dsp":
            print(send_cmd(port, "!DSP"))
        elif args.cmd == "zbt":
            print(send_cmd(port, "!ZBT"))
        elif args.cmd == "jack":
            print(send_cmd(port, "!JACK"))
        elif args.cmd == "set-call":
            print(send_cmd(port, f"!CALL {args.callsign.upper()}"))
        elif args.cmd == "set-mem":
            print(send_cmd(port, f"!MEM {args.slot} {args.text.upper()}"))
        elif args.cmd == "upload-text":
            cmd_upload_text(port, args.file)
        elif args.cmd == "cat":
            cmd = args.command.strip()
            if not cmd.endswith(";"):
                cmd += ";"
            port.write(cmd.encode("ascii"))
            print(port.read_until_semicolon())
        elif args.cmd == "monitor":
            cmd_monitor(port)
    finally:
        port.close()


if __name__ == "__main__":
    main()
