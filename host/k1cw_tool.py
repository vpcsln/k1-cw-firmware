#!/usr/bin/env python3
"""Host USB CDC utility for K1-CW Transceiver & Morse Trainer Firmware.

Addresses the radio strictly via /dev/serial/by-id/ (or $K1_PORT).
Supports:
  - info            : read firmware version, multiboot slot/bank, callsign, freq, WPM
  - stats           : read and display Morse trainer progress & statistics
  - set-call CALL   : program operator callsign
  - set-mem N TEXT  : program CW memory slot N (1..8)
  - upload-text F   : upload a plain-text practice file (up to 1024 B) to K1-CW File Player
  - cat CMD         : send a Kenwood TS-480 CW CAT command (e.g. 'FA;', 'KY CQ TEST;')
  - monitor         : live serial CW monitor (displays decoded/keyed CW stream)
"""

import argparse
import glob
import os
import sys
import time

try:
    import serial
except ImportError:
    serial = None


def resolve_port(explicit=None):
    if explicit:
        return explicit
    env_p = os.environ.get("K1_PORT")
    if env_p:
        return env_p
    matches = sorted(glob.glob("/dev/serial/by-id/usb-UV-K1_*"))
    if not matches:
        matches = sorted(glob.glob("/dev/serial/by-id/usb-PUYA_*"))
    if not matches:
        sys.exit("No UV-K1 / K1-CW USB serial port found under /dev/serial/by-id/ (set --port or $K1_PORT)")
    return matches[0]


def open_ser(port):
    if serial is None:
        sys.exit("pyserial is required: pip install pyserial")
    ser = serial.Serial(port, 115200, timeout=1.0)
    ser.dtr = True
    time.sleep(0.05)
    ser.reset_input_buffer()
    return ser


def send_cmd(ser, line):
    ser.write((line.strip() + "\r\n").encode("ascii"))
    ser.flush()
    return ser.readline().decode("ascii", errors="replace").strip()


def cmd_upload_text(ser, path):
    with open(path, "r", encoding="utf-8", errors="ignore") as f:
        raw = " ".join(f.read().upper().split())
    if not raw:
        sys.exit("Input text file is empty")
    raw = raw[:1000]
    r = send_cmd(ser, "!FILEBEGIN")
    if not r.startswith("OK"):
        sys.exit(f"Radio rejected !FILEBEGIN: {r}")
    for i in range(0, len(raw), 80):
        chunk = raw[i:i + 80]
        r = send_cmd(ser, f"!F {chunk}")
        if not r.startswith("OK"):
            sys.exit(f"Upload failed at offset {i}: {r}")
    r = send_cmd(ser, "!FILEEND")
    print(r)


def cmd_monitor(ser):
    print("Monitoring K1-CW serial output (Ctrl+C to stop)...")
    try:
        while True:
            b = ser.read(1)
            if b:
                sys.stdout.write(b.decode("ascii", errors="replace"))
                sys.stdout.flush()
    except KeyboardInterrupt:
        print()


def main():
    ap = argparse.ArgumentParser(description="K1-CW Host Utility")
    ap.add_argument("--port", help="Serial port path (/dev/serial/by-id/...)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info")
    sub.add_parser("stats")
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

    port = resolve_port(args.port)
    ser = open_ser(port)
    try:
        if args.cmd == "info":
            print(send_cmd(ser, "!INFO"))
        elif args.cmd == "stats":
            print(send_cmd(ser, "!STATS"))
        elif args.cmd == "set-call":
            print(send_cmd(ser, f"!CALL {args.callsign.upper()}"))
        elif args.cmd == "set-mem":
            print(send_cmd(ser, f"!MEM {args.slot} {args.text.upper()}"))
        elif args.cmd == "upload-text":
            cmd_upload_text(ser, args.file)
        elif args.cmd == "cat":
            cmd = args.command.strip()
            if not cmd.endswith(";"):
                cmd += ";"
            ser.write(cmd.encode("ascii"))
            ser.flush()
            time.sleep(0.1)
            print(ser.read(ser.in_waiting or 64).decode("ascii", errors="replace"))
        elif args.cmd == "monitor":
            cmd_monitor(ser)
    finally:
        ser.close()


if __name__ == "__main__":
    main()
