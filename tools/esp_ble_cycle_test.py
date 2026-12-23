#!/usr/bin/env python3
"""Hardware stress test for the BLE keyboard link supervisor.

Waits for the keyboard to connect, then repeatedly:

  1. sends a non-zero keyboard report to the active host (Shift down),
  2. drops the live BLE link with the `bt drop` test hook (auto intent stays on),
  3. waits for the firmware to recover the link on its own,
  4. checks that the drop released the held key with an all-zero report.

This exercises the stuck-key release path and the rapid-disconnect guard without
needing a BLE keyboard gesture, as long as the keyboard is awake (it normally
re-advertises after the central closes the link).

Usage:
  python tools/esp_ble_cycle_test.py --port COM3 --cycles 10 --log cycles.log

Summary fields: cycles, recoveries, recovery latency (min/max), zero-report
releases, stale/failed attempts, boots and panics.
"""
import argparse
import re
import sys
import time

import serial

CONNECTED_RE = re.compile(r"\[bt\] keyboard connected")
RECOVERED_RE = re.compile(r"auto-recovery complete in (\d+) ms")
RELEASE_KEY_RE = re.compile(r"stuck-key release: all-zero keyboard report .*rc=(-?\d+)")
RELEASE_MOUSE_RE = re.compile(r"stuck-key release: all-zero mouse report .*rc=(-?\d+)")
BOOT_RE = re.compile(r"=== wifi-hid ESP32-C3")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--cycles", type=int, default=10)
    ap.add_argument("--connect-timeout", type=float, default=30.0)
    ap.add_argument("--recover-timeout", type=float, default=90.0)
    ap.add_argument("--log", default="")
    ap.add_argument("--key-report", default="0200000000000000",
                    help="16-hex boot report to hold before the drop (default: Shift)")
    args = ap.parse_args()

    ser = serial.Serial(args.port, args.baud, timeout=0.1)
    lines = []
    latencies = []
    releases_kbd = []
    releases_mouse = []
    boots = 0
    panics = 0
    connects = 0

    def log(msg):
        lines.append(msg)

    def pump(seconds, until=None, deadline=None):
        """Read for up to `seconds`, optionally stopping when `until` matches."""
        end = time.time() + seconds
        while time.time() < end:
            chunk = ser.read(4096)
            if not chunk:
                time.sleep(0.02)
                continue
            for raw in chunk.decode("utf-8", "replace").splitlines():
                line = raw.strip()
                if not line:
                    continue
                log(line)
                if BOOT_RE.search(line):
                    nonlocal boots
                    boots += 1
                if "Guru Meditation" in line:
                    nonlocal panics
                    panics += 1
                if CONNECTED_RE.search(line):
                    nonlocal connects
                    connects += 1
                m = RECOVERED_RE.search(line)
                if m:
                    latencies.append(int(m.group(1)))
                m = RELEASE_KEY_RE.search(line)
                if m:
                    releases_kbd.append(int(m.group(1)))
                m = RELEASE_MOUSE_RE.search(line)
                if m:
                    releases_mouse.append(int(m.group(1)))
                if until is not None and until.search(line):
                    return True
                if deadline is not None and time.time() > deadline:
                    return False
        return False

    def command(text):
        ser.write((text + "\n").encode("ascii"))
        ser.flush()

    try:
        ser.dtr = False
        ser.rts = False
        time.sleep(0.2)
        print("[cycle] waiting for a live keyboard link (boot recovery)...")
        if not pump(args.connect_timeout, until=CONNECTED_RE):
            print("[cycle] keyboard did not connect; wake it and rerun")
            return 2

        done = 0
        for i in range(args.cycles):
            print("[cycle] %d/%d: hold key, drop link" % (i + 1, args.cycles))
            command("keyhold " + args.key_report)
            time.sleep(1.2)
            command("bt drop")
            if not pump(args.recover_timeout, until=RECOVERED_RE):
                print("[cycle] %d did not recover within %.0f s" %
                      (i + 1, args.recover_timeout))
                break
            done += 1
            # let the fresh link settle before the next cycle
            pump(1.5)

        print()
        print("=== BLE link cycle summary ===")
        print("cycles completed: %d / %d" % (done, args.cycles))
        print("keyboard connects seen: %d" % connects)
        print("boots: %d, panics: %d" % (boots, panics))
        print("auto recoveries: %d" % len(latencies))
        if latencies:
            print("recovery latency (ms): min=%d max=%d last=%d" %
                  (min(latencies), max(latencies), latencies[-1]))
        print("all-zero keyboard releases: %d (rc=%s)" %
              (len(releases_kbd), releases_kbd))
        print("all-zero mouse releases: %d (rc=%s)" %
              (len(releases_mouse), releases_mouse))
        if args.log:
            with open(args.log, "w", encoding="utf-8") as fp:
                fp.write("\n".join(lines) + "\n")
            print("raw log: %s" % args.log)
        if panics or boots > 1:
            print("FAIL: panic or reboot during the cycle test")
            return 1
        if done < args.cycles:
            return 1
        if len(releases_kbd) < done:
            print("FAIL: a drop did not emit the all-zero keyboard release")
            return 1
        return 0
    finally:
        ser.close()


if __name__ == "__main__":
    sys.exit(main())
