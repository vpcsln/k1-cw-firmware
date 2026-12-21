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
  - backup [DIR]    : export the radio's whole CW data bank (settings + progress) to a file
  - show FILE       : decode a backup file on the PC (no radio needed)
"""

import argparse
import glob
import os
import select
import struct
import sys
import termios
import time
import zlib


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


# ---- Binary frames (F4HWN / k1ctl framing) & data-bank backup ---------------
OBF = bytes([0x16, 0x6C, 0x14, 0xE6, 0x2E, 0x91, 0x0D, 0x40,
             0x21, 0x35, 0xD5, 0x40, 0x13, 0x03, 0xE9, 0x80])
SESSION_TS = 0x6457396A
BANK_SIZE = 0x10000
READ_CHUNK = 128


def _xor(b: bytes) -> bytes:
    return bytes(c ^ OBF[i & 15] for i, c in enumerate(b))


def _crc16(b: bytes) -> int:
    crc = 0
    for c in b:
        crc ^= c << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def _read_exact(port: RawPort, n: int, deadline: float) -> bytes:
    out = b""
    while len(out) < n:
        left = deadline - time.monotonic()
        if left <= 0 or not select.select([port.fd], [], [], left)[0]:
            raise TimeoutError("no answer from the radio")
        out += os.read(port.fd, n - len(out))
    return out


def bin_call(port: RawPort, cmd: int, body: bytes, timeout=1.5) -> bytes:
    """One request/reply; every command used here only reads, so a retry is safe."""
    payload = struct.pack("<HH", cmd, len(body)) + body
    frame = (b"\xAB\xCD" + struct.pack("<H", len(payload)) +
             _xor(payload + struct.pack("<H", _crc16(payload))) + b"\xDC\xBA")
    if len(frame) % 64 == 0:
        frame += b"\x00"
    last = None
    for _ in range(3):
        try:
            port.write(frame)
            deadline = time.monotonic() + timeout
            while True:
                if _read_exact(port, 1, deadline) != b"\xAB":
                    continue
                if _read_exact(port, 1, deadline) != b"\xCD":
                    continue
                n = struct.unpack("<H", _read_exact(port, 2, deadline))[0]
                if n > 256:
                    continue
                rep = _xor(_read_exact(port, n, deadline))
                _read_exact(port, 4, deadline)
                rid, size = struct.unpack_from("<HH", rep)
                if rid == cmd + 1:
                    return rep[4:4 + size]
        except TimeoutError as e:
            last = e
            termios.tcflush(port.fd, termios.TCIOFLUSH)
    raise SystemExit(f"radio did not answer command 0x{cmd:04x}: {last}")


def bin_hello(port: RawPort) -> str:
    rep = bin_call(port, 0x0514, struct.pack("<I", SESSION_TS))
    return rep[:16].split(b"\0")[0].decode("ascii", "replace")


def read_flash(port: RawPort, addr: int, size: int) -> bytes:
    out = b""
    while len(out) < size:
        a, n = addr + len(out), min(READ_CHUNK, size - len(out))
        rep = bin_call(port, 0x0738, struct.pack("<IHI", a, n, SESSION_TS))
        ra, rn, st = struct.unpack_from("<IHB", rep)
        if st != 0 or ra != a or rn != n or len(rep) < 7 + n:
            raise SystemExit(f"flash read failed at 0x{a:06x} (status {st})")
        out += rep[7:7 + n]
    return out


COURSES = ["M32", "LCWO", "CWA", "LICW", "CUST"]
SYMS = ([chr(65 + i) for i in range(26)] + [chr(48 + i) for i in range(10)] +
        list(".,:-/=?@+") + ["<AS>", "<KA>", "<KN>", "<SK>", "<VE>", "<BK>"])
REC_AREAS = [("settings A", 0xB000, b"K1CS"), ("settings B", 0xC000, b"K1CS"),
             ("progress A", 0xD000, b"K1CP"), ("progress B", 0xE000, b"K1CP"),
             ("text file", 0xF000, b"K1CF"),
             ("learning A", 0x4000, b"K1CL"), ("learning B", 0x5000, b"K1CL"),
             ("options A", 0x6000, b"K1CO"), ("options B", 0x7000, b"K1CO")]


def parse_record(bank: bytes, off: int, magic: bytes):
    """Returns (seq, body) for a record whose checksum is right, else None."""
    m, ver, ln, seq, crc = struct.unpack_from("<4sHHII", bank, off)
    if m != magic or ver != 1 or ln == 0 or ln > 4080:
        return None
    body = bank[off + 16:off + 16 + ln]
    return (seq, body) if zlib.crc32(body) == crc else None


def newest(bank: bytes, a: int, b: int, magic: bytes):
    recs = [r for r in (parse_record(bank, a, magic), parse_record(bank, b, magic)) if r]
    return max(recs, key=lambda r: r[0]) if recs else None


def decode_progress(p: bytes) -> dict:
    """Field offsets of cw_progress_t (400 B, identical on ARM and x86-64)."""
    u32 = lambda o: struct.unpack_from("<I", p, o)[0]
    u16 = lambda o: struct.unpack_from("<H", p, o)[0]
    d = {"once": p[0], "lesson": list(p[1:6]), "stage": list(p[6:11]), "win_n": p[11],
         "newest_n": p[12], "tries": list(p[13:64]), "right": list(p[64:115]),
         "heard": list(struct.unpack_from("<51H", p, 116)), "newest_win": u32(220),
         "win": struct.unpack_from("<Q", p, 224)[0], "total_prompts": u32(232),
         "total_right": u32(236), "total_sessions": u16(240), "total_minutes": u16(242),
         "best_streak": u16(244), "cur_streak": u16(246), "qso_completed": u16(248),
         "file_word_ptr": u16(250), "practice_set": list(p[253:253 + min(p[252], 24)]),
         "custom_course": list(p[278:278 + min(p[277], 51)]), "guided_step": list(p[329:334]),
         "guided_trial": list(p[334:339]), "guided_intro_idx": list(p[339:344]),
         "sym_weight": list(p[344:395]), "last_mode": p[395]}
    return d


def decode_learn(p: bytes) -> dict:
    """Field offsets of cw_learn_t (records written by v1.1.0 and later)."""
    u16 = lambda o: struct.unpack_from("<H", p, o)[0]
    n = u16(86)
    hist = [tuple(p[387 + 4 * (i % 32):391 + 4 * (i % 32)]) for i in range(max(0, n - 32), n)]
    mix = sorted((tuple(p[351 + 3 * i:354 + 3 * i]) for i in range(12)), key=lambda m: -m[2])
    return {"today": u16(84), "hist_n": n, "hist": hist, "qso_asked": u16(88), "qso_right": u16(90),
            "rt_ms": [20 * v for v in p[198:249]], "mix": [m for m in mix if m[2] >= 2]}


def cmd_compare(old_path: str, new_path: str):
    """Exit status 1 unless settings and progress are exactly the same in both backups."""
    banks = []
    for path in (old_path, new_path):
        with open(path, "rb") as f:
            banks.append(f.read())
    bad = False
    for name, a, b, magic in (("settings", 0xB000, 0xC000, b"K1CS"), ("progress", 0xD000, 0xE000, b"K1CP")):
        x, y = (newest(bank, a, b, magic) for bank in banks)
        if not x or not y:
            print(f"{name}: record missing or damaged")
            bad = True
        elif x[1] != y[1]:
            print(f"{name}: DIFFERENT")
            bad = True
            if magic == b"K1CP":
                dx, dy = decode_progress(x[1]), decode_progress(y[1])
                for k in dx:
                    if dx[k] != dy[k]:
                        print(f"  {k}: {dx[k]} -> {dy[k]}")
        else:
            print(f"{name}: identical ({len(x[1])} B)")
    changed = [f"0x{o:04X}" for o in range(0, BANK_SIZE, 4096) if banks[0][o:o + 4096] != banks[1][o:o + 4096]]
    print("flash sectors changed: " + (", ".join(changed) or "none"))
    if bad:
        raise SystemExit(1)


def cmd_history(port: RawPort):
    port.write(b"!HIST\r")
    rows = []
    while True:
        line = port.readline().strip()
        if line.startswith("HIST "):
            rows.append(line)
        elif line.startswith("OK HIST="):
            break
        elif not line:
            raise SystemExit("no answer: this needs K1-CW v1.1.0 or later")
    print("test  accuracy        pace     recognition  right chars/min")
    for r in rows:
        f = r.split()
        v = {k: int(x) for k, x in (i.split("=") for i in f[2:])}
        rt = f"{v['RT'] / 1000:.2f} s" if v["RT"] else "-"
        print(f"{f[1]:>4}  {v['ACC']:3d}% {'#' * (v['ACC'] // 10):10s} {v['PACE']:2d} WPM  {rt:>9}  {v['CPM']:8d}")
    print(line)


def print_backup(bank: bytes):
    for name, off, magic in REC_AREAS:
        r = parse_record(bank, off, magic)
        blank = bank[off:off + 16] == b"\xff" * 16
        print(f"  {name:11s} " + (f"OK   seq {r[0]}, {len(r[1])} B" if r
                                  else ("empty" if blank else "DAMAGED")))
    cfg = newest(bank, 0xB000, 0xC000, b"K1CS")
    pro = newest(bank, 0xD000, 0xE000, b"K1CP")
    if cfg:
        c = cfg[1]
        print(f"  call {c[17:29].split(bytes(1))[0].decode('ascii', 'replace')}, "
              f"course {COURSES[c[50] % 5]}, listen {c[59]} WPM, pace {c[60]} WPM, "
              f"key {c[61]} WPM, save progress {'ON' if c[81] else 'OFF (guest)'}")
    if pro:
        d = decode_progress(pro[1])
        print("  lessons     " + ", ".join(f"{n} {l}" for n, l in zip(COURSES, d["lesson"])))
        n = d["win_n"]
        r = bin(d["win"] & ((1 << n) - 1)).count("1") if n else 0
        print(f"  last {n} answers: {r} right; all time {d['total_right']}/{d['total_prompts']}; "
              f"{d['total_minutes']} min in {d['total_sessions']} sessions; "
              f"best streak {d['best_streak']}; QSOs {d['qso_completed']}")
        rows = [(d["right"][i] * 100 // t, SYMS[i], d["right"][i], t)
                for i, t in enumerate(d["tries"]) if t]
        print("  per character: " + ("  ".join(f"{s} {p}% ({a}/{t})" for p, s, a, t in sorted(rows))
                                     or "none yet"))
    lrn = newest(bank, 0x4000, 0x5000, b"K1CL")
    if lrn:
        d = decode_learn(lrn[1])
        print(f"  Today sessions {d['today']}, speed tests {d['hist_n']}, "
              f"QSO details copied {d['qso_right']}/{d['qso_asked']}")
        rt = [f"{SYMS[i]} {v / 1000:.2f}s" for i, v in enumerate(d["rt_ms"]) if v]
        print("  recognition time: " + ("  ".join(rt) or "none yet"))


def cmd_backup(port: RawPort, folder: str) -> str:
    ver = bin_hello(port)
    if not ver.startswith("K1-CW"):
        raise SystemExit(f"the radio is running {ver!r}, not K1-CW: hold MENU at power-on and pick K1-CW")
    termios.tcflush(port.fd, termios.TCIFLUSH)
    info = send_cmd(port, "!INFO")
    if "BANK=" not in info:
        raise SystemExit(f"unexpected !INFO reply: {info!r}")
    bank_no = int(info.split("BANK=")[1].split()[0])
    base = 0 if bank_no == 0 else 0xC0000 + (bank_no - 1) * BANK_SIZE
    print(info)
    first = read_flash(port, base, BANK_SIZE)
    if read_flash(port, base, BANK_SIZE) != first:
        raise SystemExit("two reads of the data bank differ: nothing saved, try again")
    os.makedirs(folder, exist_ok=True)
    path = os.path.join(folder, time.strftime(f"k1cw-bank{bank_no}-%Y%m%d-%H%M%S.bin"))
    with open(path, "xb") as f:
        f.write(first)
    print(f"saved {path} ({len(first)} B, read twice, identical)")
    print_backup(first)
    if not newest(first, 0xD000, 0xE000, b"K1CP") or not newest(first, 0xB000, 0xC000, b"K1CS"):
        raise SystemExit("WARNING: a settings or progress record is missing or damaged")
    return path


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
    p_bak = sub.add_parser("backup")
    p_bak.add_argument("folder", nargs="?", default=os.path.expanduser("~/k1cw-backups"))
    p_show = sub.add_parser("show")
    p_show.add_argument("file")
    p_cmp = sub.add_parser("compare", help="check that two backups hold the same settings and progress")
    p_cmp.add_argument("old")
    p_cmp.add_argument("new")
    sub.add_parser("history", help="speed tests of the Today sessions")
    args = ap.parse_args()

    if args.cmd == "show":
        with open(args.file, "rb") as f:
            print_backup(f.read())
        return
    if args.cmd == "compare":
        cmd_compare(args.old, args.new)
        return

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
        elif args.cmd == "backup":
            cmd_backup(port, args.folder)
        elif args.cmd == "history":
            cmd_history(port)
        elif args.cmd == "monitor":
            cmd_monitor(port)
    finally:
        port.close()


if __name__ == "__main__":
    main()
