"""Receives the FM-1 flash dump from the ESP32-S3 flash tool firmware.

    python fm1_dump.py COM8 fm1_dump.bin [--compare ref.bin] [--timeout 300] [--write]

With --write, answers 'W' when the device prints its write plan (image taken
from the devkit's fwimg partition); without it, answers 'N' and nothing is
written.

Resets the devkit (RTS = EN), prints its console, then rebuilds the 1 MiB
image from the "D <addr> <hex> <sum>" lines, checks every line and the
CRC-32 sent by the device, and writes the .bin. With --compare, lists the
4 KiB sectors that differ from a reference dump (e.g. the M-Flasher one).
A full log is written next to the .bin (.log).
"""
import argparse
import hashlib
import sys
import time
import zlib

import serial


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port")
    ap.add_argument("out")
    ap.add_argument("--baud", type=int, default=921600)
    ap.add_argument("--timeout", type=float, default=300)
    ap.add_argument("--compare")
    ap.add_argument("--no-reset", action="store_true")
    ap.add_argument("--mode", choices=["D", "B", "L", "K", "T"], default="D",
                    help="D dump/restore (default), B library (log only), L capture the launcher (log only),"
                         " K library through the ROM key, T key timing test")
    ap.add_argument("--write", action="store_true",
                    help="answer 'W' to the device's write plan (image in the fwimg partition)")
    a = ap.parse_args()

    log = open(a.out + ".log", "w", encoding="utf-8")
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = a.port, a.baud, 0.2
    s.dtr = False
    s.rts = False
    s.open()
    if not a.no_reset:
        s.rts = True
        time.sleep(0.1)
        s.rts = False

    end = time.time() + a.timeout
    buf = b""
    img = None
    size = crc = None
    bad = 0
    tries = 0
    result = None
    while time.time() < end and result is None:
        buf += s.read(65536)
        while b"\n" in buf:
            raw, buf = buf.split(b"\n", 1)
            # Boot ROM noise at another baud rate: keep printable ASCII only,
            # so the Windows console encoding never fails on it.
            line = "".join(c if 32 <= ord(c) < 127 else "?"
                           for c in raw.decode("latin-1").rstrip("\r"))
            if line.startswith("D ") and img is not None:
                p = line.split(" ")
                try:
                    off = int(p[1], 16)
                    data = bytes.fromhex(p[2])
                    ok = len(data) == 64 and (sum(data) & 0xFF) == int(p[3], 16) and off + 64 <= size
                except (ValueError, IndexError):
                    ok = False
                if ok:
                    img[off:off + 64] = data
                    got[off // 64] = True
                else:
                    bad += 1
                continue
            log.write(line + "\n")
            print(line, flush=True)
            if line.startswith("MODE?"):
                s.write(a.mode.encode())
            elif line.startswith("== END ==") and a.mode != "D":
                result = b""
            elif line.startswith("PLAN_READY"):
                if a.write:
                    print("PC: --write: 'W' confirmation sent", flush=True)
                    s.write(b"W")
                else:
                    print("PC: no --write: nothing will be written", flush=True)
                    s.write(b"N")
            elif line.startswith("DUMP_BEGIN"):
                _, sz, cr = line.split()
                size, crc = int(sz, 16), int(cr, 16)
                img = bytearray(b"\xff" * size)
                got = [False] * (size // 64)
                bad = 0
                tries += 1
            elif line.startswith("DUMP_END") and img is not None:
                missing = got.count(False)
                c = zlib.crc32(img) & 0xFFFFFFFF
                print(f"PC: {bad} bad lines, {missing} missing, CRC-32 {c:08X} "
                      f"(device {crc:08X})", flush=True)
                if not bad and not missing and c == crc:
                    result = bytes(img)
                elif tries < 3:
                    print("PC: transfer errors, asking to send again", flush=True)
                    img = None
                    s.write(b"R")
                else:
                    print("PC: failed after 3 sends", flush=True)
                    sys.exit(1)
    s.close()

    if result is None:
        print("PC: timed out without a complete dump" if a.mode == "D" else "PC: timed out", flush=True)
        sys.exit(1)
    if a.mode != "D":
        return

    with open(a.out, "wb") as f:
        f.write(result)
    print(f"PC: {a.out} written, {len(result)} bytes, SHA-256 {hashlib.sha256(result).hexdigest()}")

    if a.compare:
        ref = open(a.compare, "rb").read()
        print(f"PC: reference {a.compare}, {len(ref)} bytes, SHA-256 {hashlib.sha256(ref).hexdigest()}")
        if ref == result:
            print("PC: IDENTICAL to the reference")
        else:
            n = min(len(ref), len(result))
            secs = [o for o in range(0, n, 4096) if ref[o:o + 4096] != result[o:o + 4096]]
            print(f"PC: DIFFERENT: {len(secs)} sectors of 4 KiB: "
                  + " ".join(f"{o:06X}" for o in secs[:64]))


if __name__ == "__main__":
    main()
