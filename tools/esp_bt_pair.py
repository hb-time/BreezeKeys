#!/usr/bin/env python3
"""BLE scan + open helper for the ESP32-C3 wifi-hid controller.

Keeps one serial session open across `bt scan` and `bt open` (opening the port
resets the C3, and scan results live in RAM only).

Usage:
  python tools/esp_bt_pair.py --port COM3 --scan-only
  python tools/esp_bt_pair.py --port COM3 --addr 11:ee:5f:a0:e3:37
  python tools/esp_bt_pair.py --port COM3 --index 3
  python tools/esp_bt_pair.py --port COM3 --index 3 --hold 15
"""
import argparse
import re
import sys
import time

import serial

SCAN_RE = re.compile(
    r'\[bt\] scan\[(\d+)\] (\w+)\s+([0-9a-fA-F:]+) name="(.*?)" usage=(\w+) rssi=(-?\d+)'
)


def read_until(ser, needles, timeout, echo=True):
    buf = bytearray()
    start = time.time()
    while time.time() - start < timeout:
        data = ser.read(4096)
        if data:
            buf.extend(data)
            if echo:
                sys.stdout.buffer.write(data)
                sys.stdout.flush()
            if any(n in bytes(buf) for n in needles):
                break
        else:
            time.sleep(0.01)
    return bytes(buf)


def read_for(ser, seconds, echo=True):
    buf = bytearray()
    start = time.time()
    while time.time() - start < seconds:
        data = ser.read(4096)
        if data:
            buf.extend(data)
            if echo:
                sys.stdout.buffer.write(data)
                sys.stdout.flush()
        else:
            time.sleep(0.01)
    return bytes(buf)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--seconds", type=int, default=6)
    ap.add_argument("--index", type=int)
    ap.add_argument("--addr")
    ap.add_argument("--name", help="pick the device whose advertised name contains this text")
    ap.add_argument("--pick-new", action="store_true",
                    help="pick strongest unnamed random device that is not a known persistent neighbor")
    ap.add_argument("--scan-only", action="store_true")
    ap.add_argument("--pre", action="append", default=[],
                    help="command to run after boot and before bt scan (repeatable), e.g. --pre 'connect 0'")
    ap.add_argument("--hold", type=float, default=10.0)
    args = ap.parse_args()

    ser = serial.Serial(args.port, args.baud, timeout=0.1)
    try:
        ser.dtr = False
        ser.rts = False
        time.sleep(0.1)
        # Boot: wait for the prompt (Wi-Fi connect + active host reconnect ~5s).
        boot = read_for(ser, 5.5)
        if b"wh>" not in boot:
            read_until(ser, [b"wh>"], 4.0)
        for cmd in args.pre:
            ser.write((cmd + "\n").encode())
            ser.flush()
            read_for(ser, 1.2)
        ser.write(f"bt scan {args.seconds}\n".encode())
        ser.flush()
        out = read_until(ser, [b"[bt] scan done", b"[bt] scan failed", b"[bt] scan already"],
                         args.seconds + 10.0)
        text = out.decode("utf-8", "replace")
        devices = [(int(m.group(1)), m.group(2), m.group(3), m.group(4),
                    m.group(5), int(m.group(6))) for m in SCAN_RE.finditer(text)]
        print("\n=== parsed scan results ===")
        for idx, tr, addr, name, usage, rssi in devices:
            print(f"{idx:2d}  {tr:3s}  {addr}  rssi={rssi:4d}  usage={usage}  name={name!r}")
        if args.scan_only:
            return 0
        chosen = args.index
        if chosen is None and args.addr:
            for idx, tr, addr, name, usage, rssi in devices:
                if addr.lower() == args.addr.lower():
                    chosen = idx
                    break
        if chosen is None and args.name:
            needle = args.name.lower()
            for idx, tr, addr, name, usage, rssi in devices:
                if needle in name.lower():
                    chosen = idx
                    break
        if chosen is None and args.pick_new:
            known = {
                "ef:a5:5b:00:24:15", "c8:ac:ec:00:bd:0f", "e8:fd:f8:32:6c:88",
                "c9:9a:6b:8a:47:f3", "80:3e:4f:07:4e:2d", "88:f2:bd:b7:12:12",
                "b0:78:39:19:ff:61", "18:41:c3:31:f6:ff", "18:41:c3:31:f8:c5",
                "14:57:90:9d:28:b7", "54:92:6a:11:b3:ab", "a4:c1:38:73:58:18",
                "e0:72:a1:d2:9d:b2",
            }
            cands = [(rssi, idx) for idx, tr, addr, name, usage, rssi in devices
                     if name in ("(unnamed)", "") and addr.lower() not in known and rssi >= -75]
            if cands:
                cands.sort(reverse=True)
                chosen = cands[0][1]
                print(f"pick-new candidate: index {chosen} rssi={cands[0][0]}")
        if chosen is None:
            print("No --index/--addr match; pass --index <n> or --addr <mac>")
            return 2
        print(f"\n=== opening keyboard index {chosen} ===")
        ser.write(f"bt open {chosen}\n".encode())
        ser.flush()
        read_for(ser, args.hold)
        return 0
    finally:
        ser.close()


if __name__ == "__main__":
    sys.exit(main())
