#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""T-17 计时精度：在同一启动周期内取两次 ``focus_selftest now``（tick 与 RTC）。

与 board_run.py 的区别：**不发 RTS 复位**，因为复位会把 rt_tick 和 RTC 一起清零，
跨 25 分钟的两个时基必须是同一个启动周期。

用法：
    python t17_measure.py --wait 1505 --out ..\\..\\docs\\evidence\\L5-T17-accuracy.txt

流程：读 t0（tick/RTC/本机墙钟）→ 等 --wait 秒 → 读 t1 → 打印三个差值。
板子在 BLE 空闲时会睡、吞串口字符，所以每次探测都重发到拿到回包为止（最多 --probe-timeout 秒）；
两次读数各自带本机墙钟，用来对齐手机秒表。
"""
import argparse
import json
import re
import sys
import time

import serial

RE_NOW = re.compile(rb"now tick_ms=(\d+)\s+rtc=(\d+)")


def probe(ser, timeout):
    """重发 focus_selftest now，直到拿到一行 now tick_ms=.. rtc=..；返回 (tick_ms, rtc, wall)。"""
    deadline = time.time() + timeout
    while time.time() < deadline:
        ser.reset_input_buffer()
        ser.write(b"\r\nfocus_selftest now\r\n")
        ser.flush()
        got = b""
        end = time.time() + 1.2
        while time.time() < end:
            chunk = ser.read(ser.in_waiting or 1)
            if chunk:
                got += chunk
                m = RE_NOW.search(got)
                if m:
                    return int(m.group(1)), int(m.group(2)), time.time()
        time.sleep(0.8)
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--baud", type=int, default=1000000)
    ap.add_argument("--wait", type=float, default=0.0, help="两次读数之间的秒数（0=只读一次）")
    ap.add_argument("--probe-timeout", type=float, default=120.0)
    ap.add_argument("--out", default="")
    args = ap.parse_args()

    ser = serial.Serial(args.port, args.baud, timeout=0.2)
    # 关键：CH340 上 DTR/RTS 默认拉低会把板子按在复位；放开它们才只是「读串口」，不复位、不清 tick
    ser.dtr = False
    ser.rts = False
    time.sleep(0.3)
    try:
        a = probe(ser, args.probe_timeout)
        if a is None:
            print("FAIL: 第一次读数没拿到（板子可能在睡，或固件没烧上 focus_selftest now）")
            return 2
        tick0, rtc0, wall0 = a
        print("t0 tick_ms=%d rtc=%d wall=%.3f" % (tick0, rtc0, wall0))

        if args.wait > 0:
            target = wall0 + args.wait
            while time.time() < target:
                ser.read(ser.in_waiting or 1)
                time.sleep(1.0)
            b = probe(ser, args.probe_timeout)
            if b is None:
                print("FAIL: 第二次读数没拿到")
                return 2
            tick1, rtc1, wall1 = b
            print("t1 tick_ms=%d rtc=%d wall=%.3f" % (tick1, rtc1, wall1))
            d_tick = (tick1 - tick0) / 1000.0
            d_rtc = float(rtc1 - rtc0)
            d_wall = wall1 - wall0
            res = {"tick0": tick0, "rtc0": rtc0, "wall0": wall0,
                   "tick1": tick1, "rtc1": rtc1, "wall1": wall1,
                   "delta_tick_s": d_tick, "delta_rtc_s": d_rtc, "delta_wall_s": d_wall}
            print(json.dumps(res, ensure_ascii=False, indent=2))
            if args.out:
                with open(args.out, "w", encoding="utf-8") as f:
                    f.write("# T-17 一次读数（同一启动周期，未复位）\n")
                    f.write(json.dumps(res, ensure_ascii=False, indent=2) + "\n")
        return 0
    finally:
        ser.close()


if __name__ == "__main__":
    sys.exit(main())
