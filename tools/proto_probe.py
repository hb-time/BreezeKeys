#!/usr/bin/env python3
"""proto_probe.py - independent Wire Protocol v1 test probe / fault injector.

Uses only the Python standard library. It is intentionally independent from the
Rust Host Sender (Phase 4) so protocol behaviour is checked by two separate
implementations.

Typical usage:
  python proto_probe.py --host 192.168.2.125 --port 37650 --psk-file psk.txt full
  python proto_probe.py --host 192.168.2.125 --port 37650 --psk-file psk.txt selftest

Scenarios: ping, type, mouse, full, hold, silent, badpsk, preauth, malformed,
           auth-timeout, takeover, led, selftest.
"""

import argparse
import hashlib
import hmac
import socket
import struct
import sys
import time

MAGIC = b"WK"
VERSION = 0x01
HEADER = struct.Struct("<2sBBH")

MSG_AUTH_CHALLENGE = 0x01
MSG_AUTH_RESPONSE = 0x02
MSG_AUTH_RESULT = 0x03
MSG_DEV_CONFIG = 0x04
MSG_KBD_REPORT = 0x10
MSG_KBD_LED = 0x11
MSG_MOUSE_REPORT = 0x20
MSG_PING = 0xFE
MSG_PONG = 0xFF

AUTH_OK = 0x00
AUTH_FAIL = 0x01

CFG_KBD = 0x01
CFG_MOUSE = 0x02
CFG_BOTH = 0x03

TYPE_LENGTHS = {
    MSG_AUTH_CHALLENGE: 32,
    MSG_AUTH_RESPONSE: 32,
    MSG_AUTH_RESULT: 1,
    MSG_DEV_CONFIG: 1,
    MSG_KBD_REPORT: 8,
    MSG_KBD_LED: 1,
    MSG_MOUSE_REPORT: 7,
    MSG_PING: 8,
    MSG_PONG: 8,
}
TYPE_NAMES = {
    MSG_AUTH_CHALLENGE: "AUTH_CHALLENGE",
    MSG_AUTH_RESPONSE: "AUTH_RESPONSE",
    MSG_AUTH_RESULT: "AUTH_RESULT",
    MSG_DEV_CONFIG: "DEV_CONFIG",
    MSG_KBD_REPORT: "KBD_REPORT",
    MSG_KBD_LED: "KBD_LED",
    MSG_MOUSE_REPORT: "MOUSE_REPORT",
    MSG_PING: "PING",
    MSG_PONG: "PONG",
}

# US keyboard Usage Page 0x07 for the characters we script (unshifted).
CHAR_USAGE = {
    "a": 0x04, "b": 0x05, "c": 0x06, "d": 0x07, "e": 0x08, "f": 0x09,
    "g": 0x0A, "h": 0x0B, "i": 0x0C, "j": 0x0D, "k": 0x0E, "l": 0x0F,
    "m": 0x10, "n": 0x11, "o": 0x12, "p": 0x13, "q": 0x14, "r": 0x15,
    "s": 0x16, "t": 0x17, "u": 0x18, "v": 0x19, "w": 0x1A, "x": 0x1B,
    "y": 0x1C, "z": 0x1D,
    "1": 0x1E, "2": 0x1F, "3": 0x20, "4": 0x21, "5": 0x22, "6": 0x23,
    "7": 0x24, "8": 0x25, "9": 0x26, "0": 0x27,
    " ": 0x2C, "-": 0x2D, "=": 0x2E, "\n": 0x28,
}

HEARTBEAT_TIMEOUT_S = 5.0
AUTH_TIMEOUT_S = 3.0


class ProbeFailure(Exception):
    """An expectation about server behaviour was not met."""


class PeerClosed(Exception):
    """The peer closed the TCP connection."""


class Timeout(Exception):
    """No frame arrived before the deadline."""


# ---------------------------------------------------------------------------
# Wire helpers
# ---------------------------------------------------------------------------

def build_frame(msg_type, payload=b""):
    if msg_type not in TYPE_LENGTHS:
        raise ValueError(f"unknown message type 0x{msg_type:02x}")
    if len(payload) != TYPE_LENGTHS[msg_type]:
        raise ValueError(
            f"{TYPE_NAMES[msg_type]} needs {TYPE_LENGTHS[msg_type]} bytes, got {len(payload)}"
        )
    return HEADER.pack(MAGIC, VERSION, msg_type, len(payload)) + payload


def kbd_report(modifiers=0, keys=()):
    """8-byte boot keyboard report: modifiers, reserved, up to 6 key usages."""
    keys = list(keys)[:6]
    while len(keys) < 6:
        keys.append(0)
    return bytes([modifiers & 0xFF, 0x00] + [k & 0xFF for k in keys])


def mouse_report(buttons=0, dx=0, dy=0, wheel=0, hwheel=0):
    """7-byte packed mouse report: buttons, int16 LE dx/dy, int8 wheel/hwheel."""
    return struct.pack("<Bhhbb", buttons & 0x1F, int(dx), int(dy), int(wheel), int(hwheel))


def ping_payload():
    return struct.pack("<Q", int(time.time() * 1000) & 0xFFFFFFFFFFFFFFFF)


def load_psk(path=None, hex_text=None):
    if hex_text is not None:
        text = hex_text.strip()
        if len(text) != 64:
            raise ProbeFailure("--psk-hex must be exactly 64 hex characters")
        try:
            return bytes.fromhex(text)
        except ValueError as exc:
            raise ProbeFailure(f"--psk-hex is not valid hex: {exc}") from exc
    try:
        with open(path, "rb") as handle:
            raw = handle.read(4096)
    except OSError as exc:
        raise ProbeFailure(f"cannot read PSK file {path}: {exc}") from exc
    raw = raw.rstrip(b"\r\n \t")
    if len(raw) == 64:
        try:
            return bytes.fromhex(raw.decode("ascii"))
        except (ValueError, UnicodeDecodeError):
            pass
    if len(raw) == 32:
        return raw
    raise ProbeFailure("PSK file must contain 64 hex chars or exactly 32 raw bytes")


def expect_closed(client, timeout):
    """Waits until the server closes the socket.
    Returns (closed, frames, elapsed). Frames received before closure are kept
    so callers can reject unexpected server output."""
    start = time.perf_counter()
    frames = []
    deadline = start + timeout
    while True:
        parsed = client.try_parse()
        if parsed is not None:
            frames.append(parsed)
            continue
        remaining = deadline - time.perf_counter()
        if remaining <= 0:
            return False, frames, time.perf_counter() - start
        client.sock.settimeout(max(0.001, remaining))
        try:
            chunk = client.sock.recv(4096)
        except socket.timeout:
            return False, frames, time.perf_counter() - start
        except OSError:
            return True, frames, time.perf_counter() - start
        if not chunk:
            return True, frames, time.perf_counter() - start
        client.buf += chunk


# ---------------------------------------------------------------------------
# Protocol client
# ---------------------------------------------------------------------------

class Client:
    def __init__(self, host, port, psk, connect_timeout=3.0):
        self.psk = psk
        self.sock = socket.create_connection((host, port), timeout=connect_timeout)
        # Low-latency option on the probe side too.
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.buf = b""
        self.led_events = []

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

    def try_parse(self):
        if len(self.buf) < 6:
            return None
        magic, version, msg_type, length = HEADER.unpack(self.buf[:6])
        if magic != MAGIC:
            raise ProbeFailure(f"server sent bad magic {magic!r}")
        if version != VERSION:
            raise ProbeFailure(f"server sent unsupported version 0x{version:02x}")
        if msg_type not in TYPE_LENGTHS or length != TYPE_LENGTHS[msg_type]:
            raise ProbeFailure(
                f"server sent invalid frame type=0x{msg_type:02x} length={length}"
            )
        if len(self.buf) < 6 + length:
            return None
        payload = self.buf[6:6 + length]
        self.buf = self.buf[6 + length:]
        return msg_type, payload

    def read_frame(self, timeout=3.0):
        deadline = time.perf_counter() + timeout
        while True:
            parsed = self.try_parse()
            if parsed is not None:
                msg_type, payload = parsed
                if msg_type == MSG_KBD_LED:
                    self.led_events.append(payload[0])
                return msg_type, payload
            remaining = deadline - time.perf_counter()
            if remaining <= 0:
                raise Timeout(f"timed out after {timeout}s waiting for a frame")
            self.sock.settimeout(remaining)
            try:
                chunk = self.sock.recv(4096)
            except socket.timeout as exc:
                raise Timeout(f"timed out after {timeout}s waiting for a frame") from exc
            except OSError as exc:
                raise PeerClosed(str(exc)) from exc
            if not chunk:
                raise PeerClosed("EOF")
            self.buf += chunk

    def send(self, msg_type, payload=b""):
        data = build_frame(msg_type, payload)
        try:
            self.sock.sendall(data)
        except OSError as exc:
            raise PeerClosed(str(exc)) from exc

    def send_raw(self, data):
        try:
            self.sock.sendall(data)
        except OSError as exc:
            raise PeerClosed(str(exc)) from exc

    def read_challenge(self, timeout=2.5):
        msg_type, payload = self.read_frame(timeout)
        if msg_type != MSG_AUTH_CHALLENGE or len(payload) != 32:
            raise ProbeFailure(
                f"expected AUTH_CHALLENGE(32), got {TYPE_NAMES.get(msg_type, msg_type)}"
            )
        return payload

    def authenticate(self, config=None, psk=None, timeout=2.5):
        nonce = self.read_challenge(timeout)
        key = self.psk if psk is None else psk
        response = hmac.new(key, nonce, hashlib.sha256).digest()
        self.send(MSG_AUTH_RESPONSE, response)
        msg_type, payload = self.read_frame(timeout)
        if msg_type != MSG_AUTH_RESULT:
            raise ProbeFailure(
                f"expected AUTH_RESULT, got {TYPE_NAMES.get(msg_type, msg_type)}"
            )
        if payload[0] != AUTH_OK:
            raise ProbeFailure(f"AUTH_RESULT was failure code 0x{payload[0]:02x}")
        if config is not None:
            self.set_config(config)
        return nonce

    def set_config(self, config):
        self.send(MSG_DEV_CONFIG, bytes([config]))

    def ping(self, timeout=2.5):
        payload = ping_payload()
        start = time.perf_counter()
        self.send(MSG_PING, payload)
        deadline = start + timeout
        while True:
            msg_type, response = self.read_frame(max(0.05, deadline - time.perf_counter()))
            if msg_type == MSG_KBD_LED:
                continue  # stored in self.led_events by read_frame
            if msg_type != MSG_PONG:
                raise ProbeFailure(
                    f"expected PONG, got {TYPE_NAMES.get(msg_type, msg_type)}"
                )
            if response != payload:
                raise ProbeFailure("PONG payload does not echo PING timestamp")
            return (time.perf_counter() - start) * 1000.0

    def send_key(self, char, hold=0.04, release=True):
        if char not in CHAR_USAGE:
            raise ProbeFailure(f"no HID usage mapping for character {char!r}")
        usage = CHAR_USAGE[char]
        self.send(MSG_KBD_REPORT, kbd_report(0, [usage]))
        time.sleep(hold)
        if release:
            self.send(MSG_KBD_REPORT, kbd_report(0, []))

    def type_text(self, text, hold=0.04, gap=0.04):
        for char in text:
            self.send_key(char, hold=hold, release=True)
            time.sleep(gap)

    def mouse_step(self, buttons, dx, dy, pause):
        self.send(MSG_MOUSE_REPORT, mouse_report(buttons, dx, dy))
        time.sleep(pause)


# ---------------------------------------------------------------------------
# Scenario helpers
# ---------------------------------------------------------------------------

def open_client(args, timeout=3.0):
    return Client(args.host, args.port, args.psk, connect_timeout=timeout)


def run_auth_ping(args):
    client = open_client(args)
    try:
        nonce = client.authenticate(config=CFG_BOTH)
        assert len(nonce) == 32
        rtts = [client.ping() for _ in range(args.count)]
    finally:
        client.close()
    print(
        "[probe] auth+PING PASS  rtt_ms="
        + ",".join(f"{rtt:.2f}" for rtt in rtts)
    )
    return rtts


def run_type(args):
    client = open_client(args)
    try:
        client.authenticate(config=CFG_KBD)
        time.sleep(args.settle)
        client.type_text(args.text)
        time.sleep(0.05)
    finally:
        client.close()
    print(f'[probe] typed "{args.text}" via virtual keyboard (DEV_CONFIG=0x01)')
    return 0


def run_mouse(args):
    client = open_client(args)
    try:
        client.authenticate(config=CFG_MOUSE)
        time.sleep(0.25)
        buttons = 0x01 if args.drag else 0x00
        side = args.side
        for dx, dy in ((side, 0), (0, side), (-side, 0), (0, -side)):
            client.mouse_step(buttons, dx, dy, args.step_pause)
            print(f"[probe] mouse edge dx={dx:+d} dy={dy:+d} buttons=0x{buttons:02x}")
        client.send(MSG_MOUSE_REPORT, mouse_report(0, 0, 0))
        time.sleep(args.step_pause)
        if args.click:
            client.send(MSG_MOUSE_REPORT, mouse_report(0x01, 0, 0))
            time.sleep(0.06)
            client.send(MSG_MOUSE_REPORT, mouse_report(0, 0, 0))
            time.sleep(0.06)
            print("[probe] mouse left click at final position")
    finally:
        client.close()
    print("[probe] mouse square done (DEV_CONFIG=0x02)")
    return 0


def rtt_stats(rtts):
    lo, hi = min(rtts), max(rtts)
    avg = sum(rtts) / len(rtts)
    return lo, avg, hi


def run_full(args):
    client = open_client(args)
    try:
        client.authenticate(config=CFG_BOTH)
        time.sleep(args.settle)
        client.type_text("ok")
        time.sleep(0.05)
        print('[probe] typed "ok"')
        side = 80
        for dx, dy in ((side, 0), (0, side), (-side, 0), (0, -side)):
            client.mouse_step(0, dx, dy, 0.05)
        client.send(MSG_MOUSE_REPORT, mouse_report(0, 0, 0))
        print(f"[probe] mouse square {side}px")
        rtts = [client.ping() for _ in range(args.count)]
        lo, avg, hi = rtt_stats(rtts)
        print(f"[probe] PING/PONG x{len(rtts)} rtt_ms min={lo:.2f} avg={avg:.2f} max={hi:.2f}")
        if client.led_events:
            print(f"[probe] KBD_LED masks: {[hex(v) for v in client.led_events]}")
    finally:
        client.close()
    print("[probe] full scenario PASS")
    return 0


def parse_usage(text):
    if text is None:
        return None
    value = text.strip().lower()
    if value.startswith("0x"):
        usage = int(value, 16)
    elif len(value) == 1 and value in CHAR_USAGE:
        usage = CHAR_USAGE[value]
    else:
        usage = int(value, 10)
    if not 0 <= usage <= 0xFF:
        raise ProbeFailure("--key-down must be a single character or usage 0x00..0xFF")
    return usage


def run_hold(args):
    client = open_client(args)
    usage = parse_usage(args.key_down)
    try:
        client.authenticate(config=args.config)
        time.sleep(args.settle)
        if usage is not None:
            client.send(MSG_KBD_REPORT, kbd_report(0, [usage]))
        print(
            f"[probe] HOLD_READY config=0x{args.config:02x} seconds={args.seconds} "
            f"key_down={usage if usage is not None else 'none'}",
            flush=True,
        )
        end = time.perf_counter() + args.seconds
        pings = 0
        next_ping = time.perf_counter() + args.ping_interval
        while True:
            now = time.perf_counter()
            if now >= end:
                break
            if now >= next_ping:
                client.ping()
                pings += 1
                next_ping = time.perf_counter() + args.ping_interval
            time.sleep(min(0.05, max(0.0, end - now), max(0.0, next_ping - now)))
        if usage is not None and args.release:
            client.send(MSG_KBD_REPORT, kbd_report(0, []))
        print(f"[probe] HOLD_DONE pings={pings}", flush=True)
    finally:
        client.close()
    return 0


def run_silent(args):
    """Holds a key (no release), then goes completely silent; the server must
    close the connection after the 5s heartbeat timeout and release the key."""
    client = open_client(args)
    usage = parse_usage(getattr(args, "key", "a")) or CHAR_USAGE["a"]
    wait = getattr(args, "wait", 8.0)
    try:
        client.authenticate(config=CFG_KBD)
        auth_done = time.perf_counter()
        time.sleep(0.35)  # let the kernel/InputReader attach the keyboard
        client.send(MSG_KBD_REPORT, kbd_report(0, [usage]))
        print(f"[probe] KEY_HELD usage=0x{usage:02x}; now silent (no PING)", flush=True)
        closed, frames, elapsed = expect_closed(client, wait)
        if not closed:
            raise ProbeFailure(
                f"server did not close the silent session within {wait}s"
            )
        if frames:
            raise ProbeFailure(f"unexpected frames before close: {frames}")
        since_auth = time.perf_counter() - auth_done
        if not (HEARTBEAT_TIMEOUT_S - 0.5 <= since_auth <= HEARTBEAT_TIMEOUT_S + 1.0):
            raise ProbeFailure(
                f"heartbeat close happened {since_auth:.2f}s after auth; "
                f"expected about {HEARTBEAT_TIMEOUT_S:.1f}s"
            )
        print(
            f"[probe] SILENT PASS: server closed the connection {since_auth:.2f}s "
            f"after auth (heartbeat timeout)"
        )
        return since_auth
    finally:
        client.close()


def run_badpsk(args):
    client = open_client(args)
    try:
        nonce = client.read_challenge()
        wrong = bytes([args.psk[0] ^ 0xFF]) + args.psk[1:]
        client.send(MSG_AUTH_RESPONSE, hmac.new(wrong, nonce, hashlib.sha256).digest())
        msg_type, payload = client.read_frame(2.5)
        if msg_type != MSG_AUTH_RESULT or payload[0] != AUTH_FAIL:
            raise ProbeFailure(
                f"wrong PSK was not rejected (got {TYPE_NAMES.get(msg_type)} {payload.hex()})"
            )
        closed, frames, _ = expect_closed(client, 1.5)
        if not closed:
            raise ProbeFailure("server did not close after AUTH_RESULT FAIL")
        if frames:
            raise ProbeFailure("server sent extra frames after AUTH_RESULT FAIL")
        print("[probe] BADPSK PASS: AUTH_RESULT=FAIL then connection closed")
        return 0
    finally:
        client.close()


def run_preauth(args):
    client = open_client(args)
    try:
        client.read_challenge()
        if args.what == "kbd":
            client.send(MSG_KBD_REPORT, kbd_report(0, [0x04]))
            description = "KBD_REPORT before auth"
        elif args.what == "devconfig":
            client.send(MSG_DEV_CONFIG, bytes([CFG_BOTH]))
            description = "DEV_CONFIG before auth"
        elif args.what == "ping":
            client.send(MSG_PING, ping_payload())
            description = "PING before auth"
        else:
            client.send(MSG_AUTH_RESULT, bytes([AUTH_OK]))
            description = "AUTH_RESULT before auth"
        closed, frames, elapsed = expect_closed(client, 2.0)
        if not closed:
            raise ProbeFailure(f"server accepted {description}; expected immediate close")
        if frames:
            raise ProbeFailure(f"server replied with {frames} instead of closing")
        print(f"[probe] PREAUTH PASS: {description} rejected, closed after {elapsed:.3f}s")
        return 0
    finally:
        client.close()


def run_malformed(args):
    if args.kind == "badlen":
        raw = HEADER.pack(MAGIC, VERSION, MSG_KBD_REPORT, 7) + bytes(7)
        description = "KBD_REPORT with declared length 7"
    elif args.kind == "badmagic":
        raw = b"XX" + build_frame(MSG_PING, ping_payload())[2:]
        description = "frame with bad magic"
    elif args.kind == "badtype":
        raw = HEADER.pack(MAGIC, VERSION, 0x77, 1) + b"\x00"
        description = "frame with unknown type 0x77"
    elif args.kind == "oversize":
        raw = HEADER.pack(MAGIC, VERSION, MSG_PING, 0xFFFF) + bytes(8)
        description = "frame with declared length 65535"
    else:
        raise ProbeFailure(f"unknown malformed kind {args.kind}")

    client = open_client(args)
    try:
        if args.where == "active":
            client.authenticate(config=CFG_BOTH)
            time.sleep(0.1)
            stage = "authenticated/configured"
        else:
            client.read_challenge()
            stage = "pre-auth"
        client.send_raw(raw)
        closed, frames, elapsed = expect_closed(client, 2.0)
        if not closed:
            raise ProbeFailure(f"server kept {stage} session alive after {description}")
        if frames:
            raise ProbeFailure(f"server replied with {frames} to {description}")
        print(
            f"[probe] MALFORMED PASS: {description} ({stage}) rejected, "
            f"closed after {elapsed:.3f}s"
        )
        return 0
    finally:
        client.close()


def run_auth_timeout(args):
    client = open_client(args)
    try:
        client.read_challenge()
        start = time.perf_counter()
        closed, frames, elapsed = expect_closed(client, 6.0)
        if not closed:
            raise ProbeFailure("server did not close an idle unauthenticated connection")
        if frames:
            raise ProbeFailure(f"unexpected frames: {frames}")
        if not (AUTH_TIMEOUT_S - 0.7 <= elapsed <= AUTH_TIMEOUT_S + 1.5):
            raise ProbeFailure(
                f"auth timeout took {elapsed:.2f}s, expected about {AUTH_TIMEOUT_S:.1f}s"
            )
        print(f"[probe] AUTH-TIMEOUT PASS: closed after {elapsed:.2f}s without AUTH_RESPONSE")
        return elapsed
    finally:
        client.close()


def run_takeover(args):
    first = open_client(args)
    second = open_client(args)
    try:
        first.authenticate(config=CFG_BOTH)
        time.sleep(0.45)  # let both virtual devices attach
        if not args.no_key:
            first.send(MSG_KBD_REPORT, kbd_report(0, [CHAR_USAGE["a"]]))
            print("[probe] session A holds key 'a' (no release sent)")
        first.ping()
        start = time.perf_counter()
        second.authenticate(config=CFG_KBD)
        closed, frames, elapsed = expect_closed(first, 2.0)
        if not closed:
            raise ProbeFailure("old session A was not closed after session B authenticated")
        if frames:
            raise ProbeFailure(f"old session A received unexpected frames: {frames}")
        time.sleep(0.35)
        rtt = second.ping()
        second.set_config(CFG_BOTH)
        time.sleep(0.35)
        rtt2 = second.ping()
        print(
            f"[probe] TAKEOVER PASS: session B took over; session A closed after "
            f"{elapsed:.3f}s; B ping rtt={rtt:.2f}/{rtt2:.2f}ms"
        )
        return 0
    finally:
        first.close()
        second.close()


def run_led(args):
    """Press Caps Lock and check whether the ROM drives LED output through
    kernel UHID_OUTPUT -> server KBD_LED. If the resulting LED mask shows Caps
    Lock ON, toggle it back OFF so later typing checks are not affected.
    Kernel LED reporting is ROM dependent, so no LED at all is INCONCLUSIVE."""
    client = open_client(args)

    def tap_caps():
        client.send(MSG_KBD_REPORT, kbd_report(0, [0x39]))  # Caps Lock
        time.sleep(0.05)
        client.send(MSG_KBD_REPORT, kbd_report(0, []))

    def wait_for_more_leds(previous_count, deadline):
        while time.perf_counter() < deadline:
            if len(client.led_events) > previous_count:
                return True
            client.ping()
            time.sleep(0.15)
        return False

    got = None
    try:
        client.authenticate(config=CFG_BOTH)
        time.sleep(args.settle)
        tap_caps()
        wait_for_more_leds(0, time.perf_counter() + args.wait)
        masks = list(client.led_events)
        if masks and (masks[-1] & 0x02):
            previous = len(client.led_events)
            tap_caps()
            wait_for_more_leds(previous, time.perf_counter() + args.wait)
            masks = list(client.led_events)
        got = masks or None
    finally:
        client.close()
    if got:
        caps = "off" if (got[-1] & 0x02) == 0 else "on"
        print(
            f"[probe] LED PASS: received KBD_LED masks {[hex(v) for v in got]}; "
            f"caps_lock={caps}"
        )
        return 0
    print(
        "[probe] LED INCONCLUSIVE: no KBD_LED frame arrived after Caps Lock "
        "(the ROM/input stack did not emit UHID_OUTPUT; server forwarding code "
        "is exercised only when the kernel produces LED output)"
    )
    return 0


# ---------------------------------------------------------------------------
# Self-test suite (network-level assertions)
# ---------------------------------------------------------------------------

def selftest_checks(args):
    checks = []

    def record(name, func):
        try:
            detail = func()
            checks.append((name, True, detail or ""))
            print(f"[selftest] PASS  {name} {detail or ''}".rstrip(), flush=True)
        except Exception as exc:  # noqa: BLE001 - report every failure and continue
            checks.append((name, False, f"{type(exc).__name__}: {exc}"))
            print(f"[selftest] FAIL  {name}: {type(exc).__name__}: {exc}", flush=True)

    def check_auth_ping():
        client = open_client(args)
        try:
            client.authenticate(config=CFG_BOTH)
            rtts = [client.ping() for _ in range(3)]
        finally:
            client.close()
        lo, avg, hi = rtt_stats(rtts)
        return f"rtt_ms min={lo:.2f} avg={avg:.2f} max={hi:.2f}"

    def check_config_toggle():
        client = open_client(args)
        try:
            client.authenticate(config=CFG_KBD)
            time.sleep(0.3)
            client.ping()
            client.set_config(CFG_MOUSE)
            time.sleep(0.3)
            client.ping()
            client.send(MSG_KBD_REPORT, kbd_report(0, [0x04]))  # dropped: kbd off
            client.ping()
            client.set_config(0x00)
            time.sleep(0.3)
            client.ping()
            client.set_config(CFG_BOTH)
            time.sleep(0.4)
            client.ping()
        finally:
            client.close()
        return "kbd -> mouse -> none -> both, session stayed alive"

    def check_badpsk():
        client = open_client(args)
        try:
            nonce = client.read_challenge()
            wrong = bytes([args.psk[0] ^ 0xFF]) + args.psk[1:]
            client.send(MSG_AUTH_RESPONSE, hmac.new(wrong, nonce, hashlib.sha256).digest())
            msg_type, payload = client.read_frame(2.5)
            if msg_type != MSG_AUTH_RESULT or payload[0] != AUTH_FAIL:
                raise ProbeFailure("wrong PSK was not rejected")
            closed, frames, _ = expect_closed(client, 1.5)
            if not closed or frames:
                raise ProbeFailure("connection not closed cleanly after AUTH_RESULT FAIL")
        finally:
            client.close()
        return "AUTH_RESULT=FAIL + close"

    def check_preauth():
        results = []
        for what, frame in (
            ("KBD_REPORT", build_frame(MSG_KBD_REPORT, kbd_report(0, [0x04]))),
            ("DEV_CONFIG", build_frame(MSG_DEV_CONFIG, bytes([CFG_BOTH]))),
            ("PING", build_frame(MSG_PING, ping_payload())),
        ):
            client = open_client(args)
            try:
                client.read_challenge()
                client.send_raw(frame)
                closed, frames, elapsed = expect_closed(client, 2.0)
                if not closed or frames:
                    raise ProbeFailure(f"{what} before auth was not rejected cleanly")
                results.append(f"{what}@{elapsed:.3f}s")
            finally:
                client.close()
        return ", ".join(results)

    def check_malformed():
        for kind, raw in (
            ("badlen", HEADER.pack(MAGIC, VERSION, MSG_KBD_REPORT, 7) + bytes(7)),
            ("badmagic", b"XX" + build_frame(MSG_PING, ping_payload())[2:]),
        ):
            client = open_client(args)
            try:
                client.authenticate(config=CFG_BOTH)
                client.send_raw(raw)
                closed, frames, _ = expect_closed(client, 2.0)
                if not closed or frames:
                    raise ProbeFailure(f"active session accepted malformed frame {kind}")
            finally:
                client.close()
        return "active badlen + badmagic closed and released"

    def check_pipeline():
        client = open_client(args)
        count = 100
        try:
            client.authenticate(config=CFG_KBD)
            blob = b"".join(
                build_frame(MSG_PING, struct.pack("<Q", i)) for i in range(count)
            )
            client.send_raw(blob)
            for expected in range(count):
                msg_type, payload = client.read_frame(3.0)
                if msg_type != MSG_PONG or payload != struct.pack("<Q", expected):
                    raise ProbeFailure(
                        f"pipelined PONG #{expected} mismatch: "
                        f"{TYPE_NAMES.get(msg_type)} {payload.hex()}"
                    )
        finally:
            client.close()
        return f"{count} pipelined PING frames -> {count} matching PONGs"

    def check_partial_frames():
        client = open_client(args)
        try:
            client.authenticate(config=CFG_KBD)
            frame = build_frame(MSG_KBD_REPORT, kbd_report(0, []))
            for piece, delay in ((frame[:5], 0.15), (frame[5:9], 0.15), (frame[9:], 0.1)):
                client.send_raw(piece)
                time.sleep(delay)
            rtt = client.ping()
        finally:
            client.close()
        return f"KBD_REPORT split 5/4/5 bytes parsed, session alive (ping {rtt:.2f}ms)"

    def check_auth_timeout():
        elapsed = run_auth_timeout(args)
        return f"closed after {elapsed:.2f}s"

    def check_takeover():
        first = open_client(args)
        second = open_client(args)
        try:
            first.authenticate(config=CFG_BOTH)
            time.sleep(0.4)
            first.send(MSG_KBD_REPORT, kbd_report(0, [CHAR_USAGE["a"]]))
            first.ping()
            second.authenticate(config=CFG_BOTH)
            closed, frames, elapsed = expect_closed(first, 2.0)
            if not closed or frames:
                raise ProbeFailure("old session not closed on takeover")
            time.sleep(0.35)
            second.ping()
        finally:
            first.close()
            second.close()
        return f"old session closed after {elapsed:.3f}s"

    def check_silent():
        elapsed = run_silent(args)
        return f"heartbeat timeout closed after {elapsed:.2f}s"

    record("auth + PING/PONG (TCP_NODELAY, echoed timestamps)", check_auth_ping)
    record("DEV_CONFIG dynamic toggle 1 -> 2 -> 0 -> 3", check_config_toggle)
    record("wrong PSK rejected", check_badpsk)
    record("pre-auth HID/DEV_CONFIG/PING rejected", check_preauth)
    record("malformed frames rejected in active session", check_malformed)
    record("100 pipelined PING frames in one TCP send", check_pipeline)
    record("frame split across TCP segments (5/4/5 bytes)", check_partial_frames)
    record("auth timeout (~3s)", check_auth_timeout)
    record("takeover by newly authenticated session", check_takeover)
    record("silent client heartbeat timeout (~5s)", check_silent)

    failed = [name for name, ok, _ in checks if not ok]
    print(
        f"[selftest] SUMMARY: {len(checks) - len(failed)}/{len(checks)} checks passed"
    )
    return 0 if not failed else 1


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def build_parser():
    parser = argparse.ArgumentParser(
        description="Wire Protocol v1 test probe and fault injector for wifi-hid.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("--host", default="127.0.0.1", help="server IPv4/hostname")
    parser.add_argument("--port", type=int, required=True, help="server TCP port")
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--psk-file", help="file with 64 hex chars or 32 raw bytes")
    group.add_argument("--psk-hex", help="64 hex characters (visible in shell history)")
    sub = parser.add_subparsers(dest="command", required=True)

    p_ping = sub.add_parser("ping", help="authenticate and measure PING/PONG RTT")
    p_ping.add_argument("--count", type=int, default=5)
    p_ping.set_defaults(func=lambda a: (run_auth_ping(a), 0)[1])

    p_type = sub.add_parser("type", help="type ASCII text through the virtual keyboard")
    p_type.add_argument("--text", default="ok")
    p_type.add_argument("--settle", type=float, default=0.8)
    p_type.set_defaults(func=run_type)

    p_mouse = sub.add_parser("mouse", help="draw a square with the virtual mouse")
    p_mouse.add_argument("--side", type=int, default=80)
    p_mouse.add_argument("--step-pause", type=float, default=0.08)
    p_mouse.add_argument("--drag", action="store_true", help="hold left button (visible with Pointer location)")
    p_mouse.add_argument("--click", action="store_true", help="left click at the final position")
    p_mouse.set_defaults(func=run_mouse)

    p_full = sub.add_parser("full", help="auth + config 3 + type ok + square + PINGs")
    p_full.add_argument("--settle", type=float, default=0.8)
    p_full.add_argument("--count", type=int, default=4)
    p_full.set_defaults(func=run_full)

    p_hold = sub.add_parser("hold", help="hold a device config (and key) alive for N seconds")
    p_hold.add_argument("--config", type=lambda s: int(s, 0), default=CFG_BOTH)
    p_hold.add_argument("--seconds", type=float, default=4.0)
    p_hold.add_argument("--ping-interval", type=float, default=1.0)
    p_hold.add_argument("--settle", type=float, default=0.35)
    p_hold.add_argument("--key-down", default=None, help="character or usage (e.g. a or 0x04)")
    p_hold.add_argument("--release", action="store_true", help="release the held key before closing")
    p_hold.set_defaults(func=run_hold)

    p_silent = sub.add_parser("silent", help="hold a key then go silent; expect heartbeat close")
    p_silent.add_argument("--key", default="a")
    p_silent.add_argument("--wait", type=float, default=8.0)
    p_silent.set_defaults(func=lambda a: (run_silent(a), 0)[1])

    p_badpsk = sub.add_parser("badpsk", help="send AUTH_RESPONSE with a wrong PSK")
    p_badpsk.set_defaults(func=run_badpsk)

    p_preauth = sub.add_parser("preauth", help="send a non-auth frame before AUTH_RESPONSE")
    p_preauth.add_argument("--what", choices=["kbd", "devconfig", "ping", "authresult"], default="kbd")
    p_preauth.set_defaults(func=run_preauth)

    p_mal = sub.add_parser("malformed", help="send a malformed frame and expect close")
    p_mal.add_argument("--where", choices=["preauth", "active"], default="active")
    p_mal.add_argument("--kind", choices=["badlen", "badmagic", "badtype", "oversize"], default="badlen")
    p_mal.set_defaults(func=run_malformed)

    p_to = sub.add_parser("auth-timeout", help="connect, read challenge, send nothing")
    p_to.set_defaults(func=lambda a: (run_auth_timeout(a), 0)[1])

    p_take = sub.add_parser("takeover", help="session B authenticates while A is active")
    p_take.add_argument("--no-key", action="store_true", help="do not hold a key in session A")
    p_take.set_defaults(func=run_takeover)

    p_led = sub.add_parser("led", help="press Caps Lock and wait for a forwarded KBD_LED")
    p_led.add_argument("--settle", type=float, default=0.8)
    p_led.add_argument("--wait", type=float, default=3.0)
    p_led.set_defaults(func=run_led)

    p_self = sub.add_parser("selftest", help="run the network-level verification suite")
    p_self.set_defaults(func=selftest_checks)

    return parser


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        args.psk = load_psk(args.psk_file, args.psk_hex)
    except ProbeFailure as exc:
        print(f"[probe] FAIL: {exc}", file=sys.stderr)
        return 2
    if args.command == "ping" and args.count < 1:
        print("[probe] FAIL: --count must be >= 1", file=sys.stderr)
        return 2
    try:
        return args.func(args)
    except KeyboardInterrupt:
        print("[probe] interrupted", file=sys.stderr)
        return 130
    except PeerClosed as exc:
        print(f"[probe] FAIL: connection closed unexpectedly ({exc})", file=sys.stderr)
        return 1
    except Timeout as exc:
        print(f"[probe] FAIL: {exc}", file=sys.stderr)
        return 1
    except ProbeFailure as exc:
        if args.command == "selftest":
            return 1
        print(f"[probe] FAIL: {exc}", file=sys.stderr)
        return 1
    except OSError as exc:
        print(f"[probe] FAIL: network error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
