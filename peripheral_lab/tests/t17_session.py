#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""T-17 计时精度实测：一次连接、多个 25 min 会话，读固件里 START/DONE 两行打点。

为什么这么做：CH340 上每次打开串口都会让 DTR 跳变、把板子复位并清零 rt_tick，
而 RTC 又没有 VBAT——所以「跨连接」拿不到同一时基。固件因此在 START 和到点各打一行
    [focus] t17 start tick=<ms> rtc=<s> planned_s=<n>
    [focus] t17 done  tick=<ms> rtc=<s>
同一启动周期内两行相减，就是这次会话的板端实测时长，和手机秒表对比即可。

用法：
    python t17_session.py --minutes 25 --sessions 3 --out ..\\..\\docs\\evidence\\L5-T17-accuracy.txt
"""
import argparse
import json
import re
import sys
import time

import serial

RE_START = re.compile(rb"t17 start tick=(\d+) rtc=(\d+) planned_s=(\d+)")
RE_DONE = re.compile(rb"t17 done\s+tick=(\d+) rtc=(\d+)")


def pump(ser, deadline, patterns):
    """读到 deadline，返回 {name: match}；patterns 为 [(name, regex)]，全部命中即提前返回。"""
    buf = b""
    hits = {}
    while time.time() < deadline:
        chunk = ser.read(4096)
        if chunk:
            buf += chunk
            if len(buf) > 400000:
                buf = buf[-200000:]
            for name, rx in patterns:
                if name not in hits:
                    m = rx.search(buf)
                    if m:
                        hits[name] = m
            if len(hits) == len(patterns):
                break
    return hits


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--baud", type=int, default=1000000)
    ap.add_argument("--minutes", type=int, default=25)
    ap.add_argument("--sessions", type=int, default=1)
    ap.add_argument("--out", default="")
    args = ap.parse_args()

    ser = serial.Serial(args.port, args.baud, timeout=0.3)
    ser.dtr = False
    ser.rts = False
    rows = []
    try:
        print("等板子启动（这次 open 已经把板子复位了，正好从干净状态开始）…")
        time.sleep(6)
        ser.reset_input_buffer()

        for i in range(args.sessions):
            print("== 第 %d/%d 次：发 focus_cmd start %d" % (i + 1, args.sessions, args.minutes))
            ser.write(("\r\nfocus_cmd start %d\r\n" % args.minutes).encode())
            ser.flush()
            wall_send = time.time()
            h = pump(ser, time.time() + 120, [("start", RE_START)])
            if "start" not in h:
                print("FAIL: 没看到 start 打点：", h)
                return 2
            tick0, rtc0, planned = (int(x) for x in h["start"].groups())
            print("  start tick=%d rtc=%d planned_s=%d" % (tick0, rtc0, planned))

            wait_s = planned + 180
            h2 = pump(ser, time.time() + wait_s, [("done", RE_DONE)])
            if "done" not in h2:
                print("FAIL: %d s 内没等到 done 打点" % wait_s)
                return 2
            tick1, rtc1 = (int(x) for x in h2["done"].groups())
            d_tick = (tick1 - tick0) / 1000.0
            d_rtc = float(rtc1 - rtc0)
            row = {"n": i + 1, "planned_s": planned, "tick0": tick0, "tick1": tick1,
                   "rtc0": rtc0, "rtc1": rtc1, "delta_tick_s": round(d_tick, 3),
                   "delta_rtc_s": d_rtc, "err_ms": round((d_tick - planned) * 1000.0, 1)}
            rows.append(row)
            print("  done  tick=%d rtc=%d → Δtick=%.3f s Δrtc=%.0f s 误差=%+.1f ms"
                  % (tick1, rtc1, d_tick, d_rtc, row["err_ms"]))

            # 收尾：确认回到 IDLE，让下一次能重新 START
            ser.write(b"\r\nfocus_cmd confirm\r\n")
            ser.flush()
            time.sleep(2.0)

        print(json.dumps(rows, ensure_ascii=False, indent=2))
        if args.out:
            with open(args.out, "w", encoding="utf-8") as f:
                f.write("# T-17 计时精度实测（同一次启动周期，读固件 START/DONE 打点）\n")
                f.write("# 判据：N-01 单次会话误差 ≤ ±0.2%%（1500 s 即 ±3 s）\n")
                f.write(json.dumps(rows, ensure_ascii=False, indent=2) + "\n")
        return 0
    finally:
        ser.close()


if __name__ == "__main__":
    sys.exit(main())
