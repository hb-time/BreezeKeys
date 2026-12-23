#!/usr/bin/env python3
"""Serial acceptance logger for the BLE keyboard auto-recovery path.

Runs for a fixed window, timestamps every console line, keeps the raw log and
prints a summary of what the firmware's single link state machine did:

  recovery scans, scan gaps (backoff), identity matches, open failures,
  successful recoveries, link drops and any unexpected MCU reboot.

Usage (ESP32-C3 native USB Serial/JTAG on COM3):

  python tools/esp_reconnect_test.py --port COM3 --seconds 180 --log reconnect.log
  python tools/esp_reconnect_test.py --port COM3 --seconds 60 --cmd "bt scan 8"

The keyboard identity in the summary is the address the firmware already stores;
no key material is printed by the firmware or by this tool.
"""
import argparse
import re
import sys
import time

import serial


SCAN_RE = re.compile(r"\[bt\] recovery scan #(\d+)")
MATCH_RE = re.compile(r"identity match=(yes|no)")
DROP_RE = re.compile(r"link drop handled: reason=0x([0-9a-f]+)")
RECOVER_RE = re.compile(r"auto-recovery complete in (\d+) ms")
FAIL_RE = re.compile(r"connect attempt (\d+) failed after (\d+) ms")
BOOT_RE = re.compile(r"=== wifi-hid ESP32-C3")
STATE_RE = re.compile(r"\[status\] ble link: state=(\w+) auto=(\w+)")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--seconds", type=float, default=60.0)
    ap.add_argument("--cmd", action="append", default=[],
                    help="extra console command sent at the start")
    ap.add_argument("--log", default="")
    args = ap.parse_args()

    out = []
    scans = []
    matches = 0
    drops = []
    recoveries = []
    failures = []
    boots = 0
    crashes = 0
    states = {}
    log_fp = open(args.log, "w", encoding="utf-8") if args.log else None

    def open_port():
        last = None
        for _ in range(30):
            try:
                s = serial.Serial(args.port, args.baud, timeout=0.1)
                s.dtr = False
                s.rts = False
                time.sleep(0.2)
                return s
            except Exception as exc:  # driver glitch during USB re-enumeration
                last = exc
                time.sleep(0.5)
        print("[logger] cannot reopen %s: %s" % (args.port, last))
        return None

    def stamp(line):
        text = line.rstrip("\r\n")
        out.append(text)
        if log_fp is not None:
            log_fp.write(text + "\n")
            log_fp.flush()

    ser = open_port()
    if ser is None:
        return 1

    try:
        start = time.time()
        for cmd in args.cmd:
            ser.write((cmd + "\n").encode("ascii"))
            ser.flush()

        while time.time() - start < args.seconds:
            try:
                chunk = ser.read(4096)
            except serial.SerialException as exc:
                stamp("%7.2f [logger] serial lost (%s); reopening"
                      % (time.time() - start, exc))
                try:
                    ser.close()
                except Exception:
                    pass
                time.sleep(1.0)
                ser = open_port()
                if ser is None:
                    break
                continue
            if not chunk:
                time.sleep(0.02)
                continue
            for raw in chunk.decode("utf-8", "replace").splitlines():
                t = time.time() - start
                line = raw.strip()
                if not line:
                    continue
                stamp("%7.2f %s" % (t, line))
                if BOOT_RE.search(line):
                    boots += 1
                if "Guru Meditation" in line:
                    crashes += 1
                m = SCAN_RE.search(line)
                if m:
                    scans.append(t)
                m = MATCH_RE.search(line)
                if m and m.group(1) == "yes" and "recovery scan done" in line:
                    matches += 1
                m = DROP_RE.search(line)
                if m:
                    drops.append((t, m.group(1)))
                m = RECOVER_RE.search(line)
                if m:
                    recoveries.append((t, int(m.group(1))))
                m = FAIL_RE.search(line)
                if m:
                    failures.append((t, int(m.group(2))))
                m = STATE_RE.search(line)
                if m:
                    states[m.group(1)] = states.get(m.group(1), 0) + 1
    finally:
        try:
            ser.close()
        except Exception:
            pass
        if log_fp is not None:
            log_fp.close()

    print()
    print("=== auto-recovery acceptance summary ===")
    print("window: %.1f s, console lines: %d" % (args.seconds, len(out)))
    print("MCU boots observed: %d (must be 1: boot at start; 0 means the reset "
          "was not captured)" % boots)
    print("crashes/panics observed: %d" % crashes)
    print("recovery scans: %d" % len(scans))
    if len(scans) > 1:
        gaps = [round(b - a, 2) for a, b in zip(scans, scans[1:])]
        print("scan gaps (s): %s" % ", ".join(str(g) for g in gaps[:20]))
    print("identity matches: %d" % matches)
    print("link drops: %d %s" % (len(drops), ["0x" + d[1] for d in drops]))
    print("failed connect attempts: %d" % len(failures))
    print("auto recoveries: %d %s" % (len(recoveries),
                                      ["%.2f s / %d ms" % (t, ms) for t, ms in recoveries]))
    if states:
        print("link states seen in status: %s" % states)
    if args.log:
        print("raw log: %s" % args.log)
    if boots > 1 or crashes > 0:
        print("FAIL: multiple boots / stack panic detected (reboot loop or crash)")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
