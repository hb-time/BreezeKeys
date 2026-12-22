#!/usr/bin/env python3
"""Phase 8 — BreezeKeys Control Terminal end-to-end UI flow (demo/mock ESP) on a real device.

Requires: adb device with the control APK installed (com.codingme.wifihid.control),
uiautomator available, and an English/Latin IME active for `input text`.

Covers:
  - launch → real BLE scan page → switch to demo simulator → connect (S1)
  - Flow A: wifi_scan → pick SSID → password sheet → connect → success → S2
  - Flow B: kbd_scan → B.O.W → connect → S3
  - Flow C: host_scan → pair BKL-AL20 + PC-Target via wifihid:// URI → host_connect
  - Flow D: use <idx> instant switch (old session stays online)
  - Flow E: disconnect active host → dashboard quick-switch offline card → 「重连并切换」
  - Flow F: factory reset (double confirm) → device returns to S1
Screenshots are written to tools/verify/.runtime/ctrl_*.png.
"""
import argparse
import os
import re
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

ADB = os.environ.get("ADB", "adb")
PSK = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
HERE = os.path.dirname(os.path.abspath(__file__))
RUNTIME = os.path.join(HERE, ".runtime")

parser = argparse.ArgumentParser()
parser.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL", ""))
parser.add_argument("--adb", default=os.environ.get("ADB", "adb"))
args = parser.parse_args()
ADB = args.adb
SERIAL = args.serial
if not SERIAL:
    parser.error("no adb device: pass --serial <device>:5555 or set ANDROID_SERIAL")

PASS, FAIL = [], []


def adb(*cmd, timeout=40):
    return subprocess.run([ADB, "-s", SERIAL, *cmd], capture_output=True, text=True,
                          encoding="utf-8", errors="replace", timeout=timeout)


def nodes():
    adb("shell", "uiautomator", "dump", "/sdcard/ctl_ui.xml")
    p = subprocess.run([ADB, "-s", SERIAL, "exec-out", "cat", "/sdcard/ctl_ui.xml"], capture_output=True)
    xml = p.stdout.decode("utf-8", "replace")
    i, j = xml.find("<?xml"), xml.find("</hierarchy>")
    if i < 0 or j < 0:
        return []
    try:
        root = ET.fromstring(xml[i:j + len("</hierarchy>")])
    except Exception:
        return []
    out = []
    for n in root.iter("node"):
        b = [int(x) for x in re.findall(r"\d+", n.get("bounds") or "")]
        out.append(dict(text=n.get("text") or "", desc=n.get("content-desc") or "",
                        cls=n.get("class") or "", bounds=b))
    return out


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(("PASS " if cond else "FAIL ") + name + ((" :: " + detail) if detail else ""), flush=True)


def find_texts(label, exact=True, ymax=2052, ymin=0):
    out = []
    for n in nodes():
        b = n["bounds"]
        if not b:
            continue
        hit = (n["text"] == label or n["desc"] == label) if exact else (label in n["text"] or label in n["desc"])
        cy = (b[1] + b[3]) // 2
        if hit and ymin <= cy <= ymax:
            out.append(n)
    return out


def has_text(sub, exact=False):
    for n in nodes():
        t, d = n["text"], n["desc"]
        if (t == sub or d == sub) if exact else (sub in t or sub in d):
            return True
    return False


def wait_text(sub, timeout=10, exact=False, interval=0.5):
    end = time.time() + timeout
    while time.time() < end:
        if has_text(sub, exact):
            return True
        time.sleep(interval)
    return False


def tap_xy(x, y, wait=0.0):
    adb("shell", "input", "tap", str(int(x)), str(int(y)))
    if wait:
        time.sleep(wait)


def tap_text(label, index=0, exact=True, timeout=10, ymax=2052, ymin=0):
    end = time.time() + timeout
    while time.time() < end:
        ms = find_texts(label, exact, ymax, ymin)
        if len(ms) > index:
            b = ms[index]["bounds"]
            cx, cy = (b[0] + b[2]) // 2, (b[1] + b[3]) // 2
            tap_xy(cx, cy)
            print(f"  tap {label!r} -> ({cx},{cy})", flush=True)
            return True
        time.sleep(0.4)
    print(f"  !! tap_text NOT FOUND {label!r}", flush=True)
    return False


def tap_bottom(which, wait=0.0):
    x, y = {"home": (189, 1986), "wifi": (423, 1986), "kbd": (657, 1986), "hosts": (891, 1986)}[which]
    tap_xy(x, y, wait)


def swipe_up(amount=1100, wait=0.7):
    adb("shell", "input", "swipe", "540", "1750", "540", str(1750 - amount), "300")
    time.sleep(wait)


def swipe_down(amount=1100, wait=0.7):
    adb("shell", "input", "swipe", "540", "600", "540", str(600 + amount), "300")
    time.sleep(wait)


def shot(name):
    os.makedirs(RUNTIME, exist_ok=True)
    p = subprocess.run([ADB, "-s", SERIAL, "exec-out", "screencap", "-p"], capture_output=True)
    with open(os.path.join(RUNTIME, name), "wb") as f:
        f.write(p.stdout)


def pair_uri(host, port):
    if not tap_text("配对", 0):
        return False
    if not wait_text("配对主机", 10):
        print("  sheet did not open")
        return False
    edit = None
    end = time.time() + 8
    while time.time() < end and edit is None:
        edit = next((n for n in nodes() if n["cls"].endswith("EditText") and n["bounds"]), None)
        if edit is None:
            time.sleep(0.4)
    if edit is None:
        print("  no edit field")
        return False
    b = edit["bounds"]
    tap_xy((b[0] + b[2]) // 2, (b[1] + b[3]) // 2, 0.9)
    uri = f"wifihid://{host}:{port}/?psk={PSK}&bus=virtual&enc=1"
    adb("shell", "input", "text", "'" + uri + "'")
    time.sleep(1.4)
    adb("shell", "input", "keyevent", "4")
    time.sleep(0.9)
    if not wait_text("已识别配对 URI", 6):
        print("  parsed preview missing")
        return False
    if not tap_text("配对并连接", 0):
        return False
    time.sleep(3.2)
    return True


def main():
    print("== Phase 8 control terminal flow ==", flush=True)
    adb("shell", "am force-stop com.codingme.wifihid.control")
    adb("shell", "pm clear com.codingme.wifihid.control")
    adb("shell", "am start -n com.codingme.wifihid.control/.MainActivity")
    time.sleep(3.2)
    check("launch: real BLE scan/connect page", wait_text("连接控制设备", 15))
    tap_text("演示设备", 0)
    check("demo mode: scan lists wifihid-ctrl-A720", wait_text("wifihid-ctrl-A720", 10))
    shot("ctrl_02_scan_demo.png")
    tap_text("连接", 0)
    check("Flow A1: BLE connected -> dashboard S1", wait_text("设备主状态 · S1", 14))
    shot("ctrl_03_dashboard_s1.png")

    # Flow A — provisioning
    tap_text("开始配网")
    check("Flow A2: Wi-Fi page 2.4G scan", wait_text("LabNet-2.4", 14))
    shot("ctrl_04_wifi_list.png")
    tap_text("LabNet-2.4", 0)
    check("Flow A3: Wi-Fi bottom sheet opened", wait_text("Wi-Fi 密码", 10))
    edit = next((n for n in nodes() if n["cls"].endswith("EditText") and n["bounds"]), None)
    if edit is not None:
        b = edit["bounds"]
        tap_xy((b[0] + b[2]) // 2, (b[1] + b[3]) // 2, 0.9)
        adb("shell", "input", "text", "test-pass-1234")
        time.sleep(0.6)
        adb("shell", "input", "keyevent", "66")  # IME Done -> connect
    else:
        check("Flow A3b: password EditText found", False)
    check("Flow A4: Wi-Fi connect success sheet (配网成功)", wait_text("配网成功", 14))
    shot("ctrl_21_wifi_success_sheet.png")
    tap_text("完成", 0)
    time.sleep(1.2)
    check("Flow A5: Wi-Fi page shows IP 192.168.2.244", wait_text("192.168.2.244", 10))
    tap_bottom("home", 1.6)
    check("Flow A6: dashboard S2", wait_text("设备主状态 · S2", 12))
    shot("ctrl_29_dashboard_s2.png")

    # Flow B — keyboard
    tap_text("连接 BLE 键盘", 0)
    check("Flow B1: keyboard page opened", wait_text("开始扫描", 12))
    shot("ctrl_07_keyboard_idle.png")
    tap_text("开始扫描", 0)
    check("Flow B2: kbd_scan lists B.O.W", wait_text("B.O.W", 14))
    shot("ctrl_22_keyboard_scan.png")
    tap_text("连接", 0)
    check("Flow B3: keyboard connected (B.O.W)", wait_text("BLE 地址", 12))
    shot("ctrl_24_keyboard_connected.png")
    tap_bottom("home", 1.6)
    check("Flow B4: dashboard S3", wait_text("设备主状态 · S3", 12))
    shot("ctrl_14_dashboard_s3.png")

    # Flow C — discover & pair hosts
    tap_text("切换主机", 0)
    check("Flow C1: manage tab empty state", wait_text("去发现主机", 12))
    tap_text("去发现主机", 0)
    check("Flow C2: discover tab opened", wait_text("扫描局域网", 12))
    tap_text("扫描局域网", 0)
    check("Flow C3: host_scan discovers 3 LAN hosts", wait_text("局域网主机 · 3", 14))
    shot("ctrl_09_hosts_discover.png")
    check("Flow C3b: discovered list contains PC-Target", wait_text("PC-Target", 8))
    ok = pair_uri("192.168.2.125", 37650)
    check("Flow C4: pair BKL-AL20 via URI", ok)
    check("Flow C5: BKL-AL20 online & active", wait_text("在线 · 活动中", 10))
    shot("ctrl_11_hosts_paired.png")
    swipe_up(450)
    ok = pair_uri("192.168.2.204", 37650)
    check("Flow C6: pair PC-Target via URI", ok)
    check("Flow C7: PC-Target online (inactive)", wait_text("在线 · 点击切换", 10))

    # Flow D — instant switch
    ok = tap_text("切换", 0)
    check("Flow D1: switch active host to PC-Target",
          ok and (wait_text("已切换到 PC-Target", 10) or wait_text("在线 · 活动中", 8)))
    shot("ctrl_13_hosts_switched.png")
    tap_bottom("home", 1.6)
    check("Flow D2: dashboard S3 active host PC-Target", wait_text("PC-Target", 10))

    # Flow E — offline target → reconnect & switch
    tap_text("切换主机", 0)
    check("Flow E1: manage tab opened", wait_text("当前活动主机", 12))
    tap_text("断开", 0)
    check("Flow E2: PC-Target disconnected -> offline group", wait_text("离线主机 · 1", 12))
    shot("ctrl_15_hosts_manage.png")
    tap_bottom("home", 1.6)
    swipe_up(1100)
    swipe_up(1100)
    check("Flow E3: quick switch shows offline PC-Target", wait_text("离线 · 点击重连", 10))
    shot("ctrl_27_dashboard_quick_switch.png")
    tap_text("PC-Target", 0, ymax=1900)
    check("Flow E4: offline prompt dialog", wait_text("目标离线", 10))
    shot("ctrl_30_offline_dialog.png")
    tap_text("重连并切换", 0)
    check("Flow E5: reconnect & switch to PC-Target",
          wait_text("已切换到 PC-Target", 6) or wait_text("活动主机", 10, exact=True))
    shot("ctrl_13b_reconnected_switched.png")

    # Flow F — factory reset
    swipe_down(1100)
    swipe_down(1100)
    tap_text("设置", 0)
    check("Flow F1: settings page", wait_text("设置与诊断", 12))
    shot("ctrl_16_settings.png")
    swipe_up(1200)
    tap_text("恢复出厂设置", 0)
    check("Flow F2: factory reset confirm dialog", wait_text("恢复出厂设置？", 10))
    shot("ctrl_31_factory_confirm.png")
    tap_text("清空并重启", 0)
    check("Flow F3: device back to S1 after reset", wait_text("设备主状态 · S1", 16))
    check("Flow F4: dashboard shows 未配网", wait_text("未配网", 8))
    shot("ctrl_32_dashboard_s1_after_reset.png")

    print("== SUMMARY ==", flush=True)
    print(f"PASS={len(PASS)} FAIL={len(FAIL)}", flush=True)
    for f in FAIL:
        print("  FAILED:", f, flush=True)
    return 0 if not FAIL else 1


if __name__ == "__main__":
    sys.exit(main())
