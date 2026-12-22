package com.codingme.wifihid.bridge;

// Minimal control surface between the app process and the Shizuku
// UserService process (uid 2000 / shell, or uid 0 when Shizuku runs as root).
// Only start/stop/status cross this interface. HID reports are received by
// the native server inside the UserService process and written to /dev/uhid
// there; they never pass through Binder.
interface IUhidBridge {

    // Reserved transaction defined by the Shizuku server (16777114 in AIDL):
    // called on the old UserService when it must be destroyed (version
    // mismatch, unbind with remove=true, ...). Must release all inputs.
    void destroy() = 16777114;

    // Starts the native TCP + UHID server.
    //   bindAddr : IPv4 dotted quad; empty string means 0.0.0.0
    //   port     : 0 lets the kernel choose (actual port via getStatus())
    //   psk      : exactly 32 bytes; copied into native memory and wiped on stop
    // Returns 0 on success or a non-zero uhid_server_error code (see
    // BridgeStatus / status.h); getLastError() then describes the failure.
    int start(String bindAddr, int port, in byte[] psk, boolean useUsbBus) = 1;

    // Stops the server: all-zero reports -> UHID_DESTROY -> close(fd) for
    // every open virtual device, then closes the listening socket.
    void stop() = 2;

    // Numeric status snapshot; layout documented in BridgeStatus.fromNative().
    long[] getStatus() = 3;

    // "a.b.c.d:port" of the currently authenticated client, or "" when none.
    String getClientAddress() = 4;

    // Human readable description of the last start() failure.
    String getLastError() = 5;

    // Environment self-check executed inside the UserService process:
    // can this uid open /dev/uhid read-write? Does not create any device.
    // Returns 0 = OK, 1 = node missing (CONFIG_UHID), 2 = permission denied,
    // 3 = uhid driver unavailable, 4 = other error.
    int selfCheck() = 6;

    // Human readable diagnostic for the last selfCheck() call (includes uid,
    // errno text and node permissions when available).
    String selfCheckMessage() = 7;
}
