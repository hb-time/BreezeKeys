package com.codingme.wifihid.control.ble

import com.codingme.wifihid.control.model.DeviceInfo
import com.codingme.wifihid.control.model.DiscoveredHost
import com.codingme.wifihid.control.model.HostEntry
import com.codingme.wifihid.control.model.KbdCandidate
import com.codingme.wifihid.control.model.KeyboardInfo
import com.codingme.wifihid.control.model.KeyboardPhase
import com.codingme.wifihid.control.model.OtaInfo
import com.codingme.wifihid.control.model.OtaPhase
import com.codingme.wifihid.control.model.TextInputInfo
import com.codingme.wifihid.control.model.WifiInfo
import com.codingme.wifihid.control.model.WifiNetwork
import com.codingme.wifihid.control.model.WifiPhase
import org.json.JSONArray
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.util.UUID

/**
 * GATT profile of the ESP32-C3 control service (`wifihid-ctrl`).
 *
 *  - Service UUID:  77696669-6869-6400-6374-726c00000001
 *  - Write char:    77696669-6869-6400-6374-726c00000002  (App -> ESP, JSON commands)
 *  - Notify char:   77696669-6869-6400-6374-726c00000003  (ESP -> App, results + async events)
 *
 * The service UUID is derived from ASCII "wifihid\0ctrl\0\0\0\1" so it is easy to
 * recognise in nRF Connect / btsnoop logs.
 */
object ControlGatt {
    const val ADVERTISED_NAME = "wifihid-ctrl"

    val SERVICE_UUID: UUID = UUID.fromString("77696669-6869-6400-6374-726c00000001")
    val WRITE_CHAR_UUID: UUID = UUID.fromString("77696669-6869-6400-6374-726c00000002")
    val NOTIFY_CHAR_UUID: UUID = UUID.fromString("77696669-6869-6400-6374-726c00000003")
    val CCCD_UUID: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")

    /** ATT notification/write overhead: 1 byte opcode + 2 bytes handle. */
    const val ATT_OVERHEAD = 3
    const val DEFAULT_MTU = 23
    const val TARGET_MTU = 247
    const val MAX_MTU = 517

    /** Maximum GATT payload per write/notification for a negotiated MTU. */
    fun chunkSize(mtu: Int): Int =
        (mtu - ATT_OVERHEAD).coerceIn(DEFAULT_MTU - ATT_OVERHEAD, MAX_MTU - ATT_OVERHEAD)
}

/**
 * Frames are newline-terminated UTF-8 JSON objects. JSON escapes control
 * characters inside strings, so a raw `0x0A` byte is always a frame boundary.
 * Frames larger than the negotiated MTU are split with [FrameCodec.chunk] and
 * re-assembled by [FrameAssembler] on the other side.
 */
object FrameCodec {
    const val DELIMITER: Byte = 0x0A

    fun chunk(frame: String, mtu: Int): List<ByteArray> {
        val bytes = frame.toByteArray(Charsets.UTF_8)
        if (bytes.isEmpty()) return emptyList()
        val size = ControlGatt.chunkSize(mtu)
        val out = ArrayList<ByteArray>((bytes.size + size - 1) / size)
        var offset = 0
        while (offset < bytes.size) {
            val end = minOf(offset + size, bytes.size)
            out += bytes.copyOfRange(offset, end)
            offset = end
        }
        return out
    }
}

/** Incrementally rebuilds newline-delimited frames from arbitrary MTU chunks. */
class FrameAssembler(private val maxFrameBytes: Int = 16 * 1024) {
    private val buffer = ByteArrayOutputStream()
    private var discarding = false
    var droppedFrames: Int = 0
        private set

    fun feed(data: ByteArray, length: Int = data.size): List<String> {
        val out = ArrayList<String>(1)
        val end = minOf(length, data.size)
        for (i in 0 until end) {
            val b = data[i]
            when (b) {
                FrameCodec.DELIMITER -> {
                    if (discarding) {
                        // End of the oversized frame: resume cleanly with the next frame.
                        discarding = false
                        buffer.reset()
                    } else if (buffer.size() > 0) {
                        out += String(buffer.toByteArray(), Charsets.UTF_8).trim()
                        buffer.reset()
                    }
                }
                0x0D.toByte() -> Unit // ignore CR before LF
                else -> {
                    if (discarding) continue
                    if (buffer.size() >= maxFrameBytes) {
                        buffer.reset()
                        discarding = true
                        droppedFrames++
                    } else {
                        buffer.write(b.toInt())
                    }
                }
            }
        }
        return out
    }

    fun reset() {
        buffer.reset()
        discarding = false
    }
}

/** App -> ESP command encoder: `{"id":12,"cmd":"wifi_connect","args":{...}}\n`. */
object CommandCodec {
    fun encode(id: Long, cmd: String, args: Map<String, Any?> = emptyMap()): String {
        val root = JSONObject()
        root.put("id", id)
        root.put("cmd", cmd)
        if (args.isNotEmpty()) {
            val obj = JSONObject()
            for ((key, value) in args) {
                if (value != null) obj.put(key, value)
            }
            if (obj.length() > 0) root.put("args", obj)
        }
        return root.toString() + "\n"
    }
}

/** Parsed ESP -> App notification frame. */
sealed interface Incoming {
    /** A response correlated to a command `id` (`event == "result"`). */
    data class Response(
        val id: Long?,
        val ok: Boolean,
        val data: JSONObject?,
        val error: String?,
        val message: String?,
    ) : Incoming

    /** An asynchronous event pushed by the ESP (`event != "result"`). */
    data class Event(val event: String, val data: JSONObject) : Incoming

    /** Not valid JSON / missing fields — kept for diagnostics. */
    data class Unknown(val raw: String) : Incoming
}

object IncomingParser {
    fun parse(raw: String): Incoming {
        val trimmed = raw.trim()
        return try {
            val obj = JSONObject(trimmed)
            val event = obj.stringOrNull("event") ?: ""
            val id = obj.longOrNull("id")
            val isResult = event == "result" || event == "ack" || event == "error" ||
                (id != null && (obj.has("ok") || obj.has("data") || obj.has("error")) && event.isEmpty())
            if (isResult) {
                Incoming.Response(
                    id = id,
                    ok = if (obj.has("ok")) obj.optBoolean("ok", false) else event != "error",
                    data = obj.optJSONObject("data"),
                    error = obj.stringOrNull("error"),
                    message = obj.stringOrNull("message"),
                )
            } else {
                Incoming.Event(
                    event = event.ifEmpty { "unknown" },
                    data = obj.optJSONObject("data") ?: JSONObject(),
                )
            }
        } catch (_: Throwable) {
            Incoming.Unknown(trimmed)
        }
    }
}

// ---- Safe org.json accessors (Android's optString returns "null" for JSON null) ----

fun JSONObject.stringOrNull(key: String): String? = if (!has(key) || isNull(key)) null else optString(key)

fun JSONObject.intOrNull(key: String): Int? = if (!has(key) || isNull(key)) null else optInt(key)

fun JSONObject.longOrNull(key: String): Long? = if (!has(key) || isNull(key)) null else optLong(key)

fun JSONObject.boolOrNull(key: String): Boolean? = if (!has(key) || isNull(key)) null else optBoolean(key)

/** Full state snapshot carried by `get_state` results and `state` events. */
data class Snapshot(
    val device: DeviceInfo? = null,
    val wifi: WifiInfo? = null,
    val keyboard: KeyboardInfo? = null,
    val hosts: List<HostEntry>? = null,
    val textInput: TextInputInfo? = null,
)

object StateCodec {
    fun hasSnapshot(data: JSONObject?): Boolean {
        if (data == null) return false
        return data.has("wifi") || data.has("keyboard") || data.has("hosts") ||
            data.has("device") || data.has("text_input")
    }

    fun parseSnapshot(data: JSONObject): Snapshot {
        val device = data.optJSONObject("device")?.let { d ->
            val ip = d.stringOrNull("ip")
            DeviceInfo(
                name = d.stringOrNull("name") ?: "wifihid-ctrl",
                firmware = d.stringOrNull("fw") ?: d.stringOrNull("firmware") ?: "0.8.0-ctrl",
                build = d.stringOrNull("fw_build"),
                hardware = d.stringOrNull("hw"),
                chip = d.stringOrNull("chip"),
                partition = d.stringOrNull("partition"),
                slotSize = d.longOrNull("slot_size") ?: 0L,
                mac = d.stringOrNull("mac") ?: "—",
                ip = ip,
                freeFlashBytes = d.intOrNull("free_flash"),
                freeHeapBytes = d.intOrNull("free_heap"),
                minFreeHeapBytes = d.intOrNull("min_free_heap"),
                largestFreeBlockBytes = d.intOrNull("largest_free"),
                resetReason = d.stringOrNull("reset_reason"),
                uptimeSec = d.longOrNull("uptime") ?: 0L,
                ota = parseOta(d.optJSONObject("ota")),
            )
        }
        val wifi = data.optJSONObject("wifi")?.let { w ->
            val provisioned = w.optBoolean("provisioned", false)
            val connected = w.optBoolean("connected", false)
            val phase = if (w.has("phase")) {
                WifiPhase.fromWire(w.stringOrNull("phase"))
            } else {
                when {
                    connected -> WifiPhase.Connected
                    provisioned -> WifiPhase.Failed
                    else -> WifiPhase.Unprovisioned
                }
            }
            val code = w.stringOrNull("reason") ?: w.stringOrNull("error")
            WifiInfo(
                provisioned = provisioned,
                connected = connected,
                ssid = w.stringOrNull("ssid"),
                ip = w.stringOrNull("ip"),
                rssi = w.intOrNull("rssi"),
                phase = phase,
                errorCode = code,
                errorMessage = w.stringOrNull("message"),
            )
        }
        val keyboard = data.optJSONObject("keyboard")?.let { k ->
            val connected = k.optBoolean("connected", false)
            val phase = if (k.has("phase")) {
                KeyboardPhase.fromWire(k.stringOrNull("phase"))
            } else {
                if (connected) KeyboardPhase.Connected else KeyboardPhase.Disconnected
            }
            KeyboardInfo(
                connected = connected,
                name = k.stringOrNull("name"),
                address = k.stringOrNull("address"),
                rssi = k.intOrNull("rssi"),
                battery = k.intOrNull("battery"),
                phase = phase,
                errorCode = k.stringOrNull("reason") ?: k.stringOrNull("error"),
                errorMessage = k.stringOrNull("message"),
            )
        }
        val hosts = data.optJSONArray("hosts")?.let { arr -> parseHosts(arr) }
        val textInput = data.optJSONObject("text_input")?.let { t ->
            TextInputInfo(
                supported = t.optBoolean("supported", false),
                unicode = t.optBoolean("unicode", false),
                maxChars = t.intOrNull("max_chars") ?: 128,
                maxBytes = t.intOrNull("max_bytes") ?: 384,
                defaultIntervalMs = t.intOrNull("default_interval_ms") ?: 30,
                minIntervalMs = t.intOrNull("min_interval_ms") ?: 4,
                maxIntervalMs = t.intOrNull("max_interval_ms") ?: 100,
                maxQueue = t.intOrNull("max_queue") ?: 2,
            )
        }
        return Snapshot(device, wifi, keyboard, hosts, textInput)
    }

    private fun parseHosts(arr: JSONArray): List<HostEntry> {
        val out = ArrayList<HostEntry>(arr.length())
        for (i in 0 until arr.length()) {
            val h = arr.optJSONObject(i) ?: continue
            val index = h.intOrNull("index") ?: i
            out += HostEntry(
                index = index,
                name = h.stringOrNull("name") ?: "Host-$index",
                host = h.stringOrNull("host") ?: "",
                port = h.intOrNull("port") ?: 37650,
                bus = h.stringOrNull("bus") ?: "virtual",
                enc = h.optBoolean("enc", true),
                paired = h.optBoolean("paired", true),
                connected = h.optBoolean("connected", false),
                active = h.optBoolean("active", false),
                rttMs = h.intOrNull("rtt_ms"),
                authFailed = h.optBoolean("auth_failed", false),
                error = h.stringOrNull("error"),
            )
        }
        return out
    }

    /** OTA status carried inside `device.ota` and every `ota_status` event. */
    fun parseOta(json: JSONObject?): OtaInfo {
        if (json == null) return OtaInfo()
        return OtaInfo(
            state = OtaPhase.fromWire(json.stringOrNull("state")),
            currentVersion = json.stringOrNull("current").orEmpty(),
            targetVersion = json.stringOrNull("version"),
            previousVersion = json.stringOrNull("previous"),
            channel = json.stringOrNull("channel"),
            notes = json.stringOrNull("notes"),
            errorCode = json.stringOrNull("error"),
            errorMessage = json.stringOrNull("message"),
            bytes = json.longOrNull("bytes") ?: 0L,
            totalBytes = json.longOrNull("total") ?: 0L,
            percent = json.intOrNull("percent") ?: 0,
            attempt = json.intOrNull("attempt") ?: 0,
            available = json.boolOrNull("available") ?: false,
            rollback = json.boolOrNull("rollback") ?: false,
            pendingVerify = json.boolOrNull("pending_verify") ?: false,
            capable = json.boolOrNull("capable") ?: true,
            busy = json.boolOrNull("busy") ?: false,
            partition = json.stringOrNull("partition"),
            slotSize = json.longOrNull("slot_size") ?: 0L,
        )
    }

    fun parseWifiNetwork(data: JSONObject): WifiNetwork? {
        val ssid = data.stringOrNull("ssid")?.takeIf { it.isNotBlank() } ?: return null
        return WifiNetwork(
            ssid = ssid,
            rssi = data.intOrNull("rssi") ?: -100,
            secured = data.optBoolean("secured", true),
        )
    }

    fun parseKbdCandidate(data: JSONObject): KbdCandidate? {
        val name = data.stringOrNull("name")?.takeIf { it.isNotBlank() } ?: return null
        val address = data.stringOrNull("address") ?: return null
        return KbdCandidate(
            name = name,
            address = address.uppercase(),
            rssi = data.intOrNull("rssi") ?: -100,
            isHid = data.optBoolean("is_hid", data.optBoolean("hid", true)),
        )
    }

    fun parseDiscoveredHost(data: JSONObject): DiscoveredHost? {
        val host = data.stringOrNull("host") ?: return null
        return DiscoveredHost(
            name = data.stringOrNull("name") ?: host,
            host = host,
            port = data.intOrNull("port") ?: 37650,
            bus = data.stringOrNull("bus") ?: "virtual",
            enc = data.optBoolean("enc", true),
        )
    }
}
