#!/usr/bin/env python3
"""Send one finsh command over the board console and capture the output.

Usage:
    python board_cmd.py --port COM7 --cmd "preflight_flash" --out evidence/P2.log

Console: uart1 @ 1,000,000 baud (see build rtconfig: RT_SERIAL_DEFAULT_BAUDRATE).
Reads until the line has been quiet for --idle seconds (default 1.5) or --timeout.
Exit code 0 = capture succeeded (command result itself must be judged by a human /
the caller); 2 = open/IO error.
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
    ap.add_argument("--out", default=None)
    ap.add_argument("--timeout", type=float, default=45.0)
    ap.add_argument("--idle", type=float, default=1.5)
    args = ap.parse_args()

    try:
        sp = serial.Serial(args.port, args.baud, timeout=0.1)
    except Exception as e:  # noqa: BLE001 - CLI boundary
        print(f"OPEN FAILED {args.port}@{args.baud}: {e}", file=sys.stderr)
        return 2

    try:
        sp.reset_input_buffer()
        time.sleep(0.3)
        # The board sleeps between BLE events and the console UART goes silent.
        # A pulse on RTS wakes it (the SiFli USB2UART debug board wires RTS to the
        # wake pin). Without this the command is simply dropped.
        sp.rts = True
        time.sleep(0.15)
        sp.rts = False
        time.sleep(0.4)
        sp.reset_input_buffer()
        sp.write(args.cmd.encode() + b"\r\n")
        start = time.time()
        last = start
        buf = bytearray()
        while time.time() - start < args.timeout:
            chunk = sp.read(4096)
            if chunk:
                buf += chunk
                last = time.time()
            elif time.time() - last > args.idle:
                break
    finally:
        sp.close()

    text = buf.decode("utf-8", "replace")
    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(text)
        print(f"saved {len(text)} chars -> {args.out}")
    print(text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())