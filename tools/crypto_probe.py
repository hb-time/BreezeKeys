#!/usr/bin/env python3
"""crypto_probe.py - independent check of the optional encrypted transport.

Pure Python standard library implementation of:
  * ChaCha20-Poly1305 AEAD (RFC 8439)
  * the wifi-hid session key derivation (HMAC-SHA256)
  * the encrypted record layer: CRYPTO_REQUEST(0x05) / CRYPTO_ACCEPT(0x06),
    records Magic(57 4B) Version(81) Type(7F) Length(u16 LE) Seq(u64 LE)
    Ciphertext Tag(16), AAD = first 14 header bytes, nonce = 0x00000000||Seq

This is a third, independent implementation (native C and Rust sender are the
other two) so cross-implementation mistakes in the crypto or framing show up.

Usage:
  python crypto_probe.py vector
  python crypto_probe.py e2e --host 192.168.2.125 --port 37651 --psk-file psk.txt
"""

import argparse
import hashlib
import hmac
import os
import socket
import struct
import sys
import time

MAGIC = b"WK"
VERSION = 0x01
VERSION_ENCRYPTED = 0x81
HEADER = struct.Struct("<2sBBH")

MSG_AUTH_CHALLENGE = 0x01
MSG_AUTH_RESPONSE = 0x02
MSG_AUTH_RESULT = 0x03
MSG_DEV_CONFIG = 0x04
MSG_CRYPTO_REQUEST = 0x05
MSG_CRYPTO_ACCEPT = 0x06
MSG_KBD_REPORT = 0x10
MSG_KBD_LED = 0x11
MSG_MOUSE_REPORT = 0x20
MSG_PING = 0xFE
MSG_PONG = 0xFF
MSG_ENCRYPTED = 0x7F
CRYPTO_MODE = 0x01

ENCRYPTED_HEADER_LEN = 14  # 6 common header + 8 sequence
TAG_LEN = 16
RECORD_MIN = 6 + 8 + 6 + TAG_LEN
RECORD_MAX = 6 + 8 + 64 + TAG_LEN


class ProbeFailure(Exception):
    pass


# ---------------------------------------------------------------------------
# ChaCha20-Poly1305 (RFC 8439)
# ---------------------------------------------------------------------------

def _rotl32(v, n):
    return ((v << n) & 0xFFFFFFFF) | (v >> (32 - n))


def _quarter(x, a, b, c, d):
    x[a] = (x[a] + x[b]) & 0xFFFFFFFF; x[d] = _rotl32(x[d] ^ x[a], 16)
    x[c] = (x[c] + x[d]) & 0xFFFFFFFF; x[b] = _rotl32(x[b] ^ x[c], 12)
    x[a] = (x[a] + x[b]) & 0xFFFFFFFF; x[d] = _rotl32(x[d] ^ x[a], 8)
    x[c] = (x[c] + x[d]) & 0xFFFFFFFF; x[b] = _rotl32(x[b] ^ x[c], 7)


def chacha20_block(key, counter, nonce):
    state = [0x61707865, 0x3320646E, 0x79622D32, 0x6B206574]
    state += list(struct.unpack("<8I", key))
    state += [counter & 0xFFFFFFFF]
    state += list(struct.unpack("<3I", nonce))
    x = state[:]
    for _ in range(10):
        _quarter(x, 0, 4, 8, 12); _quarter(x, 1, 5, 9, 13)
        _quarter(x, 2, 6, 10, 14); _quarter(x, 3, 7, 11, 15)
        _quarter(x, 0, 5, 10, 15); _quarter(x, 1, 6, 11, 12)
        _quarter(x, 2, 7, 8, 13); _quarter(x, 3, 4, 9, 14)
    return b"".join(struct.pack("<I", (x[i] + state[i]) & 0xFFFFFFFF) for i in range(16))


def chacha20_xor(key, counter, nonce, data):
    out = bytearray()
    for off in range(0, len(data), 64):
        block = chacha20_block(key, counter + (off // 64), nonce)
        chunk = data[off:off + 64]
        out.extend(a ^ b for a, b in zip(chunk, block))
    return bytes(out)


def poly1305_mac(key, msg):
    r = int.from_bytes(key[:16], "little") & 0x0FFFFFFC0FFFFFFC0FFFFFFC0FFFFFFF
    s = int.from_bytes(key[16:32], "little")
    p = (1 << 130) - 5
    acc = 0
    for off in range(0, len(msg), 16):
        chunk = msg[off:off + 16]
        n = int.from_bytes(chunk + b"\x01", "little")
        acc = ((acc + n) * r) % p
    return ((acc + s) % (1 << 128)).to_bytes(16, "little")


def _pad16(data):
    return b"\x00" * ((16 - (len(data) % 16)) % 16)


def aead_encrypt(key, nonce, aad, plaintext):
    otk = chacha20_block(key, 0, nonce)[:32]
    ciphertext = chacha20_xor(key, 1, nonce, plaintext)
    mac_data = aad + _pad16(aad) + ciphertext + _pad16(ciphertext) + \
        struct.pack("<QQ", len(aad), len(ciphertext))
    tag = poly1305_mac(otk, mac_data)
    return ciphertext + tag


def aead_decrypt(key, nonce, aad, ciphertext_and_tag):
    if len(ciphertext_and_tag) < TAG_LEN:
        raise ProbeFailure("ciphertext too short")
    ciphertext, tag = ciphertext_and_tag[:-TAG_LEN], ciphertext_and_tag[-TAG_LEN:]
    otk = chacha20_block(key, 0, nonce)[:32]
    mac_data = aad + _pad16(aad) + ciphertext + _pad16(ciphertext) + \
        struct.pack("<QQ", len(aad), len(ciphertext))
    expected = poly1305_mac(otk, mac_data)
    if not hmac.compare_digest(expected, tag):
        raise ProbeFailure("AEAD tag mismatch")
    return chacha20_xor(key, 1, nonce, ciphertext)


def derive_session_keys(psk, nonce):
    prk = hmac.new(psk, b"wifihid/v1/session-key" + nonce, hashlib.sha256).digest()
    c2s = hmac.new(prk, b"c2s\x01", hashlib.sha256).digest()
    s2c = hmac.new(prk, b"s2c\x01", hashlib.sha256).digest()
    return c2s, s2c


# ---------------------------------------------------------------------------
# Self test (RFC 8439 vectors + KDF vector shared with the C/Rust tests)
# ---------------------------------------------------------------------------

def cmd_vector(_args):
    key = bytes(range(0x80, 0xA0))
    nonce = bytes.fromhex("070000004041424344454647")
    aad = bytes.fromhex("50515253c0c1c2c3c4c5c6c7")
    plaintext = (b"Ladies and Gentlemen of the class of '99: If I could offer you only one tip "
                 b"for the future, sunscreen would be it.")
    expected_ct = bytes.fromhex(
        "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d6"
        "3dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b36"
        "92ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc"
        "3ff4def08e4b7a9de576d26586cec64b6116")
    expected_tag = bytes.fromhex("1ae10b594f09e26a7e902ecbd0600691")
    result = aead_encrypt(key, nonce, aad, plaintext)
    if result[:-16] != expected_ct or result[-16:] != expected_tag:
        print("[crypto_probe] FAIL RFC 8439 2.8.2 AEAD vector")
        return 1
    if aead_decrypt(key, nonce, aad, result) != plaintext:
        print("[crypto_probe] FAIL AEAD decrypt roundtrip")
        return 1
    tampered = bytearray(result)
    tampered[10] ^= 1
    try:
        aead_decrypt(key, nonce, aad, bytes(tampered))
        print("[crypto_probe] FAIL tampered ciphertext was accepted")
        return 1
    except ProbeFailure:
        pass
    # Poly1305 vector (RFC 8439 2.5.2)
    pkey = bytes.fromhex("85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b")
    tag = poly1305_mac(pkey, b"Cryptographic Forum Research Group")
    if tag.hex() != "a8061dc1305136c6c22b8baf0c0127a9":
        print("[crypto_probe] FAIL RFC 8439 2.5.2 Poly1305 vector:", tag.hex())
        return 1
    # Session key derivation vector (same as native/tests and sender tests).
    psk = bytes(range(32))
    nonce32 = bytes(range(32))
    c2s, s2c = derive_session_keys(psk, nonce32)
    if c2s.hex() != "58c0c25e54dc89006c42af719f42a1c75322cd6c2483caaf541f55a8d0ba9096" or \
       s2c.hex() != "ef83ef30baf39c4ff91eb1f5552ad34e3a9b3e549aca910ba9cf48258f09522c":
        print("[crypto_probe] FAIL session key derivation vector")
        return 1
    print("[crypto_probe] vector PASS: RFC 8439 AEAD+Poly1305 and session KDF vectors match")
    return 0


# ---------------------------------------------------------------------------
# Wire helpers
# ---------------------------------------------------------------------------

def build_frame(msg_type, payload=b""):
    return HEADER.pack(MAGIC, VERSION, msg_type, len(payload)) + payload


def load_psk(path):
    with open(path, "rb") as handle:
        raw = handle.read(4096).rstrip(b"\r\n \t")
    if len(raw) == 64:
        return bytes.fromhex(raw.decode("ascii"))
    if len(raw) == 32:
        return raw
    raise ProbeFailure("PSK file must contain 64 hex chars or 32 raw bytes")


def recv_exact(sock, n, timeout=2.0):
    sock.settimeout(timeout)
    data = b""
    while len(data) < n:
        try:
            chunk = sock.recv(n - len(data))
        except socket.timeout as exc:
            raise ProbeFailure("timed out waiting for data") from exc
        except OSError as exc:
            raise ProbeFailure(f"recv failed: {exc}") from exc
        if not chunk:
            raise ProbeFailure("connection closed by server")
        data += chunk
    return data


def recv_frame(sock):
    header = recv_exact(sock, 6)
    magic, version, msg_type, length = HEADER.unpack(header)
    if magic != MAGIC or version != VERSION:
        raise ProbeFailure(f"unexpected frame header {header.hex()}")
    payload = recv_exact(sock, length) if length else b""
    return msg_type, payload


def expect_closed(sock, timeout=2.0):
    """True when the server closed the connection (or reset it) within timeout."""
    deadline = time.perf_counter() + timeout
    while time.perf_counter() < deadline:
        sock.settimeout(max(0.01, deadline - time.perf_counter()))
        try:
            chunk = sock.recv(256)
        except socket.timeout:
            return False, b""
        except OSError:
            return True, b""
        if not chunk:
            return True, b""
        if len(chunk) >= 2 and chunk[:2] == b"W\x4b" and len(chunk) >= 3 and chunk[2] == VERSION_ENCRYPTED:
            # A record right before the close is fine (e.g. PONG); keep draining.
            continue
        return True, chunk
    return False, b""


# ---------------------------------------------------------------------------
# Encrypted probe client
# ---------------------------------------------------------------------------

class EncryptedClient:
    def __init__(self, host, port, psk, encrypt=True):
        self.psk = psk
        self.sock = socket.create_connection((host, port), timeout=3.0)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.encrypted = False
        self.c2s = None
        self.s2c = None
        self.tx_seq = 0
        self.rx_seq = 0
        self.rbuf = b""
        self.recv_frames = []

        msg_type, nonce = recv_frame(self.sock)
        if msg_type != MSG_AUTH_CHALLENGE or len(nonce) != 32:
            raise ProbeFailure("expected AUTH_CHALLENGE(32)")
        self.nonce = nonce
        response = hmac.new(psk, nonce, hashlib.sha256).digest()
        self.sock.sendall(build_frame(MSG_AUTH_RESPONSE, response))
        msg_type, payload = recv_frame(self.sock)
        if msg_type != MSG_AUTH_RESULT or payload != b"\x00":
            raise ProbeFailure("authentication failed")
        if encrypt:
            self.sock.sendall(build_frame(MSG_CRYPTO_REQUEST, bytes([CRYPTO_MODE])))
            msg_type, payload = recv_frame(self.sock)
            if msg_type != MSG_CRYPTO_ACCEPT or payload != bytes([CRYPTO_MODE]):
                raise ProbeFailure(f"CRYPTO_ACCEPT missing (got type 0x{msg_type:02x})")
            self.c2s, self.s2c = derive_session_keys(psk, nonce)
            self.encrypted = True

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

    def make_record(self, inner, seq, key=None, tamper=None):
        key = self.c2s if key is None else key
        body = 8 + len(inner) + TAG_LEN
        header = MAGIC + bytes([VERSION_ENCRYPTED, MSG_ENCRYPTED]) + struct.pack("<H", body) + struct.pack("<Q", seq)
        assert len(header) == ENCRYPTED_HEADER_LEN
        nonce = b"\x00" * 4 + struct.pack("<Q", seq)
        sealed = bytearray(aead_encrypt(key, nonce, header, inner))
        if tamper is not None:
            sealed[tamper] ^= 0x01
        return header + bytes(sealed)

    def send_inner(self, inner, seq=None, key=None, tamper=None):
        if seq is None:
            seq = self.tx_seq
        record = self.make_record(inner, seq, key=key, tamper=tamper)
        self.tx_seq = max(self.tx_seq, seq + 1)
        self.sock.sendall(record)
        return record

    def read_record(self, timeout=2.0):
        while True:
            if len(self.rbuf) >= 6:
                if self.rbuf[:2] != MAGIC or self.rbuf[2] != VERSION_ENCRYPTED or self.rbuf[3] != MSG_ENCRYPTED:
                    raise ProbeFailure(f"unexpected record header {self.rbuf[:6].hex()}")
                body = struct.unpack("<H", self.rbuf[4:6])[0]
                if body < 8 + 6 + TAG_LEN or body > 8 + 64 + TAG_LEN:
                    raise ProbeFailure(f"bad record length {body}")
                total = 6 + body
                if len(self.rbuf) >= total:
                    record, self.rbuf = self.rbuf[:total], self.rbuf[total:]
                    seq = struct.unpack("<Q", record[6:14])[0]
                    nonce = b"\x00" * 4 + struct.pack("<Q", seq)
                    plain = aead_decrypt(self.s2c, nonce, record[:ENCRYPTED_HEADER_LEN], record[ENCRYPTED_HEADER_LEN:])
                    if seq != self.rx_seq:
                        raise ProbeFailure(f"server sequence mismatch: got {seq}, expected {self.rx_seq}")
                    self.rx_seq += 1
                    m, v, t, ln = HEADER.unpack(plain[:6])
                    if m != MAGIC or v != VERSION or len(plain) != 6 + ln:
                        raise ProbeFailure("malformed inner frame from server")
                    return t, plain[6:]
            self.sock.settimeout(timeout)
            try:
                chunk = self.sock.recv(4096)
            except socket.timeout as exc:
                raise ProbeFailure("timed out waiting for a record") from exc
            if not chunk:
                raise ProbeFailure("connection closed by server")
            self.rbuf += chunk

    def ping(self, timeout=2.0):
        ts = int(time.time() * 1000) & 0xFFFFFFFFFFFFFFFF
        start = time.perf_counter()
        self.send_inner(build_frame(MSG_PING, struct.pack("<Q", ts)))
        while True:
            msg_type, payload = self.read_record(timeout)
            if msg_type == MSG_PONG:
                if payload != struct.pack("<Q", ts):
                    raise ProbeFailure("PONG payload mismatch")
                return (time.perf_counter() - start) * 1000.0
            if msg_type == MSG_KBD_LED:
                continue
            raise ProbeFailure(f"unexpected inner frame type 0x{msg_type:02x}")


# ---------------------------------------------------------------------------
# End-to-end checks
# ---------------------------------------------------------------------------

def one_encrypted_roundtrip(host, port, psk):
    c = EncryptedClient(host, port, psk)
    try:
        rtts = [c.ping() for _ in range(5)]
        c.send_inner(build_frame(MSG_KBD_REPORT, bytes([0, 0, 0x12, 0, 0, 0, 0, 0])))
        c.send_inner(build_frame(MSG_KBD_REPORT, bytes([0] * 8)))
        return rtts
    finally:
        c.close()


def check_tampered(host, port, psk):
    c = EncryptedClient(host, port, psk)
    try:
        c.send_inner(build_frame(MSG_PING, struct.pack("<Q", 1)), tamper=3)
        closed, _ = expect_closed(c.sock, 1.5)
        if not closed:
            raise ProbeFailure("server accepted a record with a tampered ciphertext byte")
    finally:
        c.close()


def check_wrong_key(host, port, psk):
    c = EncryptedClient(host, port, psk)
    try:
        # Seal with the server->client key instead of client->server.
        c.send_inner(build_frame(MSG_PING, struct.pack("<Q", 1)), key=c.s2c)
        closed, _ = expect_closed(c.sock, 1.5)
        if not closed:
            raise ProbeFailure("server accepted a record sealed with the wrong direction key")
    finally:
        c.close()


def check_replay(host, port, psk):
    c = EncryptedClient(host, port, psk)
    try:
        record = c.send_inner(build_frame(MSG_PING, struct.pack("<Q", 7)))
        c.rx_seq = 0
        # Read the encrypted PONG, then replay the exact same client record.
        msg_type, _ = c.read_record(2.0)
        if msg_type != MSG_PONG:
            raise ProbeFailure("expected encrypted PONG before replay")
        c.sock.sendall(record)  # seq 0 again -> server must reject (sequence mismatch)
        closed, _ = expect_closed(c.sock, 1.5)
        if not closed:
            raise ProbeFailure("server accepted a replayed record (sequence not enforced)")
    finally:
        c.close()


def check_plaintext_after_accept(host, port, psk):
    c = EncryptedClient(host, port, psk)
    try:
        c.sock.sendall(build_frame(MSG_PING, struct.pack("<Q", 9)))
        closed, _ = expect_closed(c.sock, 1.5)
        if not closed:
            raise ProbeFailure("server accepted a plaintext frame in an encrypted session")
    finally:
        c.close()


def check_plaintext_still_works(host, port, psk):
    c = EncryptedClient(host, port, psk, encrypt=False)
    try:
        ts = 1234567
        c.sock.sendall(build_frame(MSG_PING, struct.pack("<Q", ts)))
        msg_type, payload = recv_frame(c.sock)
        if msg_type != MSG_PONG or payload != struct.pack("<Q", ts):
            raise ProbeFailure("plaintext PING/PONG failed (v1 compatibility broken)")
        # The old behaviour must remain: plaintext sessions stay plaintext.
        c.sock.sendall(build_frame(MSG_DEV_CONFIG, bytes([0])))
    finally:
        c.close()


def cmd_e2e(args):
    psk = load_psk(args.psk_file)
    checks = []

    def run(name, fn):
        try:
            detail = fn()
            checks.append((name, True, detail or ""))
            print(f"[crypto_probe] PASS  {name} {detail or ''}".rstrip(), flush=True)
        except Exception as exc:  # noqa: BLE001
            checks.append((name, False, f"{type(exc).__name__}: {exc}"))
            print(f"[crypto_probe] FAIL  {name}: {type(exc).__name__}: {exc}", flush=True)

    def roundtrip():
        rtts = one_encrypted_roundtrip(args.host, args.port, psk)
        return "rtt_ms=" + ",".join(f"{r:.2f}" for r in rtts)

    run("encrypted session: CRYPTO_REQUEST/ACCEPT + ChaCha20-Poly1305 PING/PONG x5 + KBD_REPORT", roundtrip)
    run("tampered ciphertext rejected, session dropped", lambda: check_tampered(args.host, args.port, psk) or "")
    run("record sealed with wrong direction key rejected", lambda: check_wrong_key(args.host, args.port, psk) or "")
    run("replayed record (sequence mismatch) rejected", lambda: check_replay(args.host, args.port, psk) or "")
    run("plaintext frame in encrypted session rejected", lambda: check_plaintext_after_accept(args.host, args.port, psk) or "")
    run("v1 plaintext session still works (backward compatible)", lambda: check_plaintext_still_works(args.host, args.port, psk) or "")

    failed = [n for n, ok, _ in checks if not ok]
    print(f"[crypto_probe] SUMMARY: {len(checks) - len(failed)}/{len(checks)} checks passed")
    return 0 if not failed else 1


def main(argv=None):
    parser = argparse.ArgumentParser(description="Encrypted transport probe (pure stdlib).")
    sub = parser.add_subparsers(dest="command", required=True)

    p_vec = sub.add_parser("vector", help="RFC 8439 + session KDF self-test")
    p_vec.set_defaults(func=cmd_vector)

    p_e2e = sub.add_parser("e2e", help="encrypted transport checks against a running server")
    p_e2e.add_argument("--host", default="127.0.0.1")
    p_e2e.add_argument("--port", type=int, required=True)
    p_e2e.add_argument("--psk-file", required=True)
    p_e2e.set_defaults(func=cmd_e2e)

    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except ProbeFailure as exc:
        print(f"[crypto_probe] FAIL: {exc}", file=sys.stderr)
        return 1
    except OSError as exc:
        print(f"[crypto_probe] FAIL: network error: {exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    sys.exit(main())
