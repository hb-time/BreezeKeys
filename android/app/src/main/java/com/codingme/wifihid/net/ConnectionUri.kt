package com.codingme.wifihid.net

/**
 * Connection URI encoded in the QR code and understood by the Host Sender:
 *
 *   wifihid://<phone-ipv4>:<port>/?psk=<64 hex chars>&bus=<virtual|usb>[&enc=1]
 *
 * `enc=1` (optional, Phase 6) asks the Host Sender to negotiate the encrypted
 * ChaCha20-Poly1305 record layer after authentication. Without it the session
 * uses the plaintext v1 wire format.
 *
 * The PSK is a 32-byte random key generated for one service session and is
 * wiped from the app when the service stops.
 */
object ConnectionUri {
    const val SCHEME = "wifihid"

    fun build(host: String, port: Int, pskHex: String, useUsbBus: Boolean, encrypt: Boolean = false): String {
        val bus = if (useUsbBus) "usb" else "virtual"
        val enc = if (encrypt) "&enc=1" else ""
        return "$SCHEME://$host:$port/?psk=$pskHex&bus=$bus$enc"
    }
}
