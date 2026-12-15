#!/usr/bin/env python3
"""Reset the board, wait for the finsh prompt, run one command, save the capture.

Why reset first: the board sleeps between BLE events and the console UART goes
silent; a pulse on RTS (wired to the reset pin on the SiFli USB2UART board)
reboots it, and the console is alive for the first seconds of boot.

Usage:
    python board_run.py --cmd "preflight_flash" --out ../../docs/evidence/P2.log
"""
import argparse
import sys
import time

import serial


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--baud", type=int, default=1_000_000)
    ap.add_argument("--cmd", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--boot-timeout", type=float, default=20.0)
    ap.add_argument("--run-timeout", type=float, default=30.0)
    ap.add_argument("--settle", type=float, default=1.0)
    args = ap.parse_args()

    sp = serial.Serial(args.port, args.baud, timeout=0.1)
    try:
        time.sleep(0.2)
        sp.reset_input_buffer()
        sp.rts = True
        time.sleep(0.15)
        sp.rts = False

        boot = bytearray()
        start = time.time()
        while time.time() - start < args.boot_timeout:
            chunk = sp.read(16384)
            if chunk:
                boot += chunk
                if b"msh />" in boot:
                    break
        if b"msh />" not in boot:
            print("ERROR: no finsh prompt after reset", file=sys.stderr)
            return 3

        sp.write(args.cmd.encode() + b"\r\n")
        time.sleep(args.settle)
        out = bytearray()
        start = time.time()
        last = start
        while time.time() - start < args.run_timeout:
            chunk = sp.read(16384)
            if chunk:
                out += chunk
                last = time.time()
            elif time.time() - last > 2.0:
                break
    finally:
        sp.close()

    text = out.decode("utf-8", "replace")
    with open(args.out, "w", encoding="utf-8") as f:
        f.write(text)
    print(f"saved {len(text)} chars -> {args.out}")
    for line in text.splitlines():
        if "[preflight]" in line or "selftest" in line or "focus_selftest" in line:
            print(line)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())