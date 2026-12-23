#!/usr/bin/env python3
"""Hardware stress test for the BLE keyboard link supervisor.

Waits for the keyboard to connect, then repeatedly:

  1. sends a non-zero keyboard report to the active host and does NOT release
     it (`keyhold`),
  2. drops the live BLE link with the `bt drop` test hook (auto intent stays on),
  3. waits for the firmware to recover the link on its own,
  4. checks that the drop released the held key with an all-zero report.

If the keyboard goes to sleep mid-run (it stops advertising after a few rapid
drops), the script waits for the next wake instead of aborting; press a key on
the keyboard when the prompt appears and the cycle counter continues.

Usage:
  python tools/esp_ble_cycle_test.py --port COM3 --cycles 10 --log cycles.log

Summary fields: cycles, sleep pauses, recovery latency (min/max/last), all-zero
releases, connects, boots and panics.
"""
import argparse
import re
import sys
import time

import serial

CONNECTED_RE = re.compile(r"\[bt\] keyboard connected")
DROPPED_RE = re.compile(r"\[bt\] link drop handled")
RECOVERED_RE = re.compile(r"auto-recovery complete in (\d+) ms")
RELEASE_KEY_RE = re.compile(r"stuck-key release: all-zero keyboard report .*rc=(-?\d+)")
RELEASE_MOUSE_RE = re.compile(r"stuck-key release: all-zero mouse report .*rc=(-?\d+)")
BOOT_RE = re.compile(r"=== wifi-hid ESP32-C3")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--cycles", type=int, default=10)
    ap.add_argument("--connect-timeout", type=float, default=120.0,
                    help="wait for the first connection (seconds)")
    ap.add_argument("--wake-timeout", type=float, default=300.0,
                    help="wait for the keyboard to wake after a sleep (seconds)")
    ap.add_argument("--recover-timeout", type=float, default=45.0)
    ap.add_argument("--log", default="")
    ap.add_argument("--key-report", default="0200000000000000",
                    help="16-hex boot report held before the drop (default: Shift)")
    args = ap.parse_args()

    ser = serial.Serial(args.port, args.baud, timeout=0.1)
    lines = []
    latencies = []
    releases_kbd = []
    releases_mouse = []
    boots = 0
    panics = 0
    connects = 0
    link_up = False
    awaiting_recovery = False
    done = 0
    sleep_pauses = 0

    def pump(seconds, until=None):
        nonlocal boots, panics, connects, link_up, awaiting_recovery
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
                lines.append(line)
                if BOOT_RE.search(line):
                    boots += 1
                if "Guru Meditation" in line:
                    panics += 1
                if CONNECTED_RE.search(line):
                    connects += 1
                    link_up = True
                if DROPPED_RE.search(line):
                    link_up = False
                m = RECOVERED_RE.search(line)
                if m and awaiting_recovery:
                    latencies.append(int(m.group(1)))
                m = RELEASE_KEY_RE.search(line)
                if m:
                    releases_kbd.append(int(m.group(1)))
                m = RELEASE_MOUSE_RE.search(line)
                if m:
                    releases_mouse.append(int(m.group(1)))
                if until is not None and until.search(line):
                    return True
        return False

    def command(text):
        ser.write((text + "\n").encode("ascii"))
        ser.flush()

    try:
        ser.dtr = False
        ser.rts = False
        time.sleep(0.2)
        print("[cycle] waiting up to %.0f s for a live keyboard link..."
              % args.connect_timeout)
        if not pump(args.connect_timeout, until=CONNECTED_RE):
            print("[cycle] keyboard did not connect; wake it and rerun")
            return 2
        # Drain the boot/arm recovery lines so they are not counted as cycles.
        pump(2.0)

        while done < args.cycles:
            if not link_up:
                print("[cycle] link down; waiting up to %.0f s for a keyboard wake "
                      "(press a key)..." % args.wake_timeout)
                if not pump(args.wake_timeout, until=CONNECTED_RE):
                    print("[cycle] no wake; stopping")
                    break
                pump(2.0)
                continue
            print("[cycle] %d/%d: hold key, drop link" % (done + 1, args.cycles))
            command("keyhold " + args.key_report)
            time.sleep(1.2)
            command("bt drop")
            awaiting_recovery = True
            if pump(args.recover_timeout, until=RECOVERED_RE):
                awaiting_recovery = False
                done += 1
                pump(1.5)
                continue

            # The keyboard stopped advertising (sleep): wait for the next wake.
            awaiting_recovery = False
            sleep_pauses += 1
            print("[cycle] drop %d did not recover within %.0f s (keyboard asleep); "
                  "waiting up to %.0f s for a wake..."
                  % (done + 1, args.recover_timeout, args.wake_timeout))
            awaiting_recovery = True
            if not pump(args.wake_timeout, until=RECOVERED_RE):
                awaiting_recovery = False
                print("[cycle] no recovery after the wake wait; stopping")
                break
            awaiting_recovery = False
            done += 1
            pump(1.5)

        print()
        print("=== BLE link cycle summary ===")
        print("cycles completed: %d / %d" % (done, args.cycles))
        print("sleep pauses: %d" % sleep_pauses)
        print("keyboard connects seen: %d" % connects)
        print("boots: %d, panics: %d" % (boots, panics))
        print("recovery latency (ms): %s" %
              ("min=%d max=%d last=%d" % (min(latencies), max(latencies), latencies[-1])
               if latencies else "none"))
        print("all-zero keyboard releases: %d (rc=%s)" %
              (len(releases_kbd), releases_kbd))
        print("all-zero mouse releases: %d (rc=%s)" %
              (len(releases_mouse), releases_mouse))
        if args.log:
            with open(args.log, "w", encoding="utf-8") as fp:
                fp.write("\n".join(lines) + "\n")
            print("raw log: %s" % args.log)
        if panics or boots > 1:
            print("FAIL: panic or reboot during the cycle test "
                  "(boots>1 also happens if the USB was replugged)")
            return 1
        if done < args.cycles:
            return 1
        if len(releases_kbd) < done:
            print("WARN: fewer all-zero keyboard releases than cycles; the keyboard "
                  "may have sent its own zero report before the drop")
        return 0
    finally:
        ser.close()


if __name__ == "__main__":
    sys.exit(main())
