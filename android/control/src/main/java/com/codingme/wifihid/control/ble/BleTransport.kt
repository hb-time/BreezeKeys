package com.codingme.wifihid.control.ble

import com.codingme.wifihid.control.model.BleLinkState
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow

/** A nearby ESP32-C3 advertising the `wifihid-ctrl` GATT control service. */
data class BleDevice(
    val name: String,
    val address: String,
    val rssi: Int,
    val shortId: String = shortIdFor(name, address),
)

fun shortIdFor(name: String, address: String): String {
    val suffix = name.substringAfterLast('-', "").trim()
    if (suffix.length in 4..12 && suffix.any { it.isLetterOrDigit() }) return suffix.uppercase()
    return address.filter { it.isLetterOrDigit() }.takeLast(4).uppercase().ifEmpty { "0000" }
}

/**
 * Transport abstraction: the ViewModel only sees newline-delimited JSON frames.
 *
 *  - [RealBleTransport] talks to a real ESP32-C3 over BLE GATT (MTU negotiation,
 *    chunked writes, notification re-assembly, auto reconnect).
 *  - [MockEspTransport] is a protocol-accurate ESP32-C3 simulator used by the
 *    in-app "演示设备" mode so every screen and flow can be exercised without
 *    hardware. Both transports emit the exact same JSON frames.
 */
interface BleTransport {
    /** Complete frames (including trailing '\n') received from the ESP. */
    val incoming: SharedFlow<String>
    val linkState: StateFlow<BleLinkState>
    val linkError: StateFlow<String?>
    val scanResults: StateFlow<List<BleDevice>>
    val scanning: StateFlow<Boolean>
    val connectedDevice: StateFlow<BleDevice?>

    fun startScan()
    fun stopScan()
    fun connect(device: BleDevice)
    fun reconnect()
    fun disconnect()

    /** Frames one command; the transport handles MTU chunking. False if link is not ready. */
    fun send(frame: String): Boolean

    fun dispose() {}
}
