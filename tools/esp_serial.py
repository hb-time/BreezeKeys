#!/usr/bin/env python3
"""Serial helper for the ESP32-C3 wifi-hid controller console.

Usage:
  python tools/esp_serial.py --port COM3 --read-sec 3
  python tools/esp_serial.py --port COM3 --cmd "status" --cmd "scan" --wait 2.5
"""
import argparse
import sys
import time

import serial


def read_for(ser, seconds, idle_timeout=None):
    out = bytearray()
    start = time.time()
    last = start
    while time.time() - start < seconds:
        chunk = ser.read(4096)
        if chunk:
            out.extend(chunk)
            last = time.time()
        else:
            if idle_timeout is not None and out and (time.time() - last) > idle_timeout:
                break
            time.sleep(0.02)
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--read-sec", type=float, default=2.0)
    ap.add_argument("--cmd", action="append", default=[])
    ap.add_argument("--wait", type=float, default=2.0)
    ap.add_argument("--idle", type=float, default=0.0)
    ap.add_argument("--quiet", action="store_true")
    args = ap.parse_args()

    ser = serial.Serial(args.port, args.baud, timeout=0.1)
    try:
        # ESP32-C3 native USB Serial/JTAG: keep DTR/RTS de-asserted; the
        # Windows usbser.sys default line state can suppress console output.
        ser.dtr = False
        ser.rts = False
        time.sleep(0.1)
        data = read_for(ser, args.read_sec)
        if data and not args.quiet:
            sys.stdout.write(data.decode("utf-8", "replace"))
            sys.stdout.flush()
        for cmd in args.cmd:
            ser.write((cmd + "\n").encode("ascii"))
            ser.flush()
            data = read_for(ser, args.wait, idle_timeout=(args.idle if args.idle > 0 else None))
            if data:
                sys.stdout.write(data.decode("utf-8", "replace"))
                sys.stdout.flush()
    finally:
        ser.close()


if __name__ == "__main__":
    main()
