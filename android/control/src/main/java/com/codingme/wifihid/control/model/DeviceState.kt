package com.codingme.wifihid.control.model

import com.codingme.wifihid.control.ble.BleDevice

/**
 * Complete UI state model for the Wi-Fi HID Control Terminal.
 *
 * Orthogonal dimensions:
 *  1. [ble] — global BLE control link (top bar capsule + reconnect banner).
 *  2. [wifi] + [keyboard] — derive the device main state S1 ~ S3 via [DeviceState.mainState].
 *  3. [hosts] + [discoveredHosts] — host lifecycle from undiscovered to active.
 * Transitional / error sub-states (scanning, connecting, obtaining IP, auth failed ...)
 * are modelled as flags or phases so they never replace the main state.
 */
enum class BleLinkState(val label: String) {
    Disconnected("未连接"),
    Connecting("连接中"),
    Connected("已连接 ESP"),
    Reconnecting("断线自动重连中"),
    Failed("连接失败"),
}

enum class MainState(
    val code: String,
    val tag: String,
    val title: String,
    val guide: String,
) {
    S1("S1", "S1", "未配网 · 未连接键盘", "先给设备配网，或先连接 BLE 键盘"),
    S1_KEYBOARD("S1", "S1 变体", "未配网 · 已连接键盘", "键盘已就绪，还差一步 2.4G Wi-Fi 配网"),
    S2("S2", "S2", "已配网 · 未连接键盘", "网络已就绪，等待 BLE 键盘作为输入源"),
    S3("S3", "S3", "已配网 · 已连接键盘", "输入与网络均已就绪，随时快速切换主机"),
}

enum class WifiPhase(val wire: String) {
    Unprovisioned("unprovisioned"),
    Connected("connected"),
    Connecting("connecting"),
    ObtainingIp("obtaining_ip"),
    Failed("failed"),
    ;

    companion object {
        fun fromWire(value: String?): WifiPhase =
            entries.firstOrNull { it.wire == value } ?: Unprovisioned
    }
}

enum class KeyboardPhase(val wire: String) {
    Disconnected("disconnected"),
    Connecting("connecting"),
    Connected("connected"),
    Failed("failed"),
    ;

    companion object {
        fun fromWire(value: String?): KeyboardPhase =
            entries.firstOrNull { it.wire == value } ?: Disconnected
    }
}

enum class HostOp(val label: String) {
    Pairing("配对中…"),
    Connecting("连接中…"),
    Switching("切换中…"),
    Disconnecting("断开中…"),
}

enum class HostPhase(val label: String) {
    Undiscovered("未发现"),
    Discovered("已发现 · 未配对"),
    PairedOffline("已配对 · 离线"),
    OnlineInactive("在线 · 非活动"),
    OnlineActive("在线 · 活动中"),
    AuthFailed("认证失败"),
}

enum class HostTab(val route: String, val label: String) {
    Discover("discover", "发现与配对"),
    Manage("manage", "切换与管理"),
}

/** OTA lifecycle as reported by the device (docs/ota.md). */
enum class OtaPhase(val wire: String, val label: String) {
    Idle("IDLE", "空闲"),
    Checking("CHECKING", "检查更新"),
    Downloading("DOWNLOADING", "下载中"),
    Verifying("VERIFYING", "校验镜像"),
    Ready("READY", "等待重启"),
    Rebooting("REBOOTING", "重启中"),
    SelfTest("SELF_TEST", "新固件自检"),
    Success("SUCCESS", "升级成功"),
    Failed("FAILED", "升级失败"),
    RolledBack("ROLLED_BACK", "已回滚");

    companion object {
        fun fromWire(value: String?): OtaPhase =
            entries.firstOrNull { it.wire == value } ?: Idle
    }
}

data class OtaInfo(
    val state: OtaPhase = OtaPhase.Idle,
    val currentVersion: String = "",
    val targetVersion: String? = null,
    val previousVersion: String? = null,
    val channel: String? = null,
    val notes: String? = null,
    val errorCode: String? = null,
    val errorMessage: String? = null,
    val bytes: Long = 0,
    val totalBytes: Long = 0,
    val percent: Int = 0,
    val attempt: Int = 0,
    val available: Boolean = false,
    val rollback: Boolean = false,
    val pendingVerify: Boolean = false,
    val capable: Boolean = true,
    val busy: Boolean = false,
    val partition: String? = null,
    val slotSize: Long = 0,
) {
    val inProgress: Boolean
        get() = busy || state == OtaPhase.Checking || state == OtaPhase.Downloading ||
            state == OtaPhase.Verifying || state == OtaPhase.Ready || state == OtaPhase.Rebooting ||
            state == OtaPhase.SelfTest

    /** Cancellation is offered only in the safe (pre-switch) phases. */
    val canCancel: Boolean
        get() = state == OtaPhase.Checking || state == OtaPhase.Downloading

    val percentLabel: String get() = "$percent%"

    val progressLabel: String
        get() = when {
            totalBytes > 0 -> "${bytes / 1024} / ${totalBytes / 1024} KB"
            else -> ""
        }
}

/**
 * True when the control link dropped after the device started the actual
 * upgrade (download/verify/reboot). The last percent snapshot is stale, so the
 * UI must show an offline-upgrade banner instead of a fake progress bar.
 */
fun OtaInfo.offlineInProgress(connected: Boolean): Boolean =
    !connected && state in OFFLINE_OTA_STATES

private val OFFLINE_OTA_STATES = setOf(
    OtaPhase.Downloading,
    OtaPhase.Verifying,
    OtaPhase.Ready,
    OtaPhase.Rebooting,
    OtaPhase.SelfTest,
)

data class DeviceInfo(
    val name: String = "wifihid-ctrl",
    val firmware: String = "0.8.0-ctrl",
    val build: String? = null,
    val hardware: String? = null,
    val chip: String? = null,
    val partition: String? = null,
    val slotSize: Long = 0,
    val mac: String = "02:00:00:00:00:00",
    val ip: String? = null,
    val freeFlashBytes: Int? = 785_680,
    val freeHeapBytes: Int? = 148_512,
    val minFreeHeapBytes: Int? = null,
    val largestFreeBlockBytes: Int? = null,
    val resetReason: String? = null,
    val uptimeSec: Long = 0,
    val ota: OtaInfo = OtaInfo(),
)

data class WifiInfo(
    val provisioned: Boolean = false,
    val connected: Boolean = false,
    val ssid: String? = null,
    val ip: String? = null,
    val rssi: Int? = null,
    val phase: WifiPhase = WifiPhase.Unprovisioned,
    val errorCode: String? = null,
    val errorMessage: String? = null,
) {
    val inProgress: Boolean get() = phase == WifiPhase.Connecting || phase == WifiPhase.ObtainingIp
}

data class WifiNetwork(val ssid: String, val rssi: Int, val secured: Boolean)

data class KeyboardInfo(
    val connected: Boolean = false,
    val name: String? = null,
    val address: String? = null,
    val rssi: Int? = null,
    val battery: Int? = null,
    val phase: KeyboardPhase = KeyboardPhase.Disconnected,
    val errorCode: String? = null,
    val errorMessage: String? = null,
) {
    val inProgress: Boolean get() = phase == KeyboardPhase.Connecting
}

data class KbdCandidate(
    val name: String,
    val address: String,
    val rssi: Int,
    val isHid: Boolean,
)

/** Static text-input capability advertised by `get_state` (docs/control-text-input.md). */
data class TextInputInfo(
    val supported: Boolean = false,
    val unicode: Boolean = false,
    val maxChars: Int = 128,
    val maxBytes: Int = 384,
    val defaultIntervalMs: Int = 30,
    val minIntervalMs: Int = 4,
    val maxIntervalMs: Int = 100,
    val maxQueue: Int = 2,
)

enum class TextPhase(val wire: String) {
    Idle("idle"),
    Typing("typing"),
    Done("done"),
    Aborted("aborted"),
    Error("error"),
    ;

    companion object {
        fun fromWire(value: String?): TextPhase =
            entries.firstOrNull { it.wire == value } ?: Idle
    }
}

/** Progress of the remote text pipeline; events are per chunk. */
data class TextSendState(
    val phase: TextPhase = TextPhase.Idle,
    val sent: Int = 0,
    val total: Int = 0,
    val remaining: Int = 0,
    val queuedChunks: Int = 0,
    /** Snapshot of the active host when the send started; never drifts. */
    val targetIndex: Int? = null,
    val targetName: String? = null,
    val reason: String? = null,
    val message: String? = null,
) {
    val active: Boolean get() = phase == TextPhase.Typing
}

data class DiscoveredHost(
    val name: String,
    val host: String,
    val port: Int = 37650,
    val bus: String = "virtual",
    val enc: Boolean = true,
)

/** A paired host stored in the ESP32-C3 host table (slot index 0..7). */
data class HostEntry(
    val index: Int,
    val name: String,
    val host: String,
    val port: Int = 37650,
    val bus: String = "virtual",
    val enc: Boolean = true,
    val paired: Boolean = true,
    val connected: Boolean = false,
    val active: Boolean = false,
    val rttMs: Int? = null,
    val op: HostOp? = null,
    val authFailed: Boolean = false,
    val error: String? = null,
) {
    val phase: HostPhase
        get() = when {
            authFailed -> HostPhase.AuthFailed
            connected && active -> HostPhase.OnlineActive
            connected -> HostPhase.OnlineInactive
            else -> HostPhase.PairedOffline
        }

    val endpoint: String get() = "$host:$port"
}

/** Merged view over paired slots and freshly discovered (unpaired) LAN hosts. */
data class HostRow(
    val key: String,
    val index: Int?,
    val name: String,
    val host: String,
    val port: Int,
    val bus: String,
    val enc: Boolean,
    val paired: Boolean,
    val connected: Boolean,
    val active: Boolean,
    val discovered: Boolean,
    val rttMs: Int?,
    val op: HostOp?,
    val authFailed: Boolean,
    val error: String?,
) {
    val endpoint: String get() = "$host:$port"

    val phase: HostPhase
        get() = when {
            authFailed -> HostPhase.AuthFailed
            connected && active -> HostPhase.OnlineActive
            connected -> HostPhase.OnlineInactive
            paired -> HostPhase.PairedOffline
            discovered -> HostPhase.Discovered
            else -> HostPhase.Undiscovered
        }
}

/** Scenario switches for the built-in ESP32-C3 simulator (mock transport only). */
enum class WifiOutcome(val label: String) {
    Success("连接成功"),
    WrongPassword("密码错误"),
    ApNotFound("AP 不存在"),
    Timeout("获取 IP 超时"),
}

enum class KbdScanOutcome(val label: String) { Normal("正常返回设备"), Empty("扫描无结果") }

enum class KbdConnectOutcome(val label: String) {
    Success("连接成功"),
    Timeout("连接超时"),
    NotHid("非 HID 设备"),
}

enum class HostScanOutcome(val label: String) { Normal("正常发现主机"), Empty("发现为空") }

enum class HostAuthOutcome(val label: String) { Normal("认证正常"), RotatedPsk("PSK 已轮换") }

enum class OtaOutcome(val label: String) {
    Success("升级成功"),
    DownloadFailure("下载失败"),
    Rollback("自检失败并回滚"),
    NoUpdate("已是最新版本"),
}

data class MockScenarios(
    val wifiOutcome: WifiOutcome = WifiOutcome.Success,
    val kbdScanOutcome: KbdScanOutcome = KbdScanOutcome.Normal,
    val kbdConnectOutcome: KbdConnectOutcome = KbdConnectOutcome.Success,
    val hostScanOutcome: HostScanOutcome = HostScanOutcome.Normal,
    val hostAuthOutcome: HostAuthOutcome = HostAuthOutcome.Normal,
    val otaOutcome: OtaOutcome = OtaOutcome.Success,
)

data class PairUiState(
    val busy: Boolean = false,
    val error: String? = null,
    val done: PairDone? = null,
)

data class PairDone(val index: Int, val name: String, val autoConnect: Boolean)

data class OfflinePrompt(val index: Int, val name: String, val authFailed: Boolean)

data class ToastEvent(val id: Long, val text: String)

enum class LogDir { Tx, Rx, Sys }

data class GattLog(
    val seq: Long,
    val time: String,
    val dir: LogDir,
    val text: String,
)

data class DeviceState(
    // --- Orthogonal BLE control link ---
    val ble: BleLinkState = BleLinkState.Disconnected,
    val bleDeviceName: String? = null,
    val bleDeviceId: String? = null,
    val bleError: String? = null,
    val mockMode: Boolean = false,
    // --- BLE control device scan (Scan & Connect page) ---
    val bleScanning: Boolean = false,
    val bleScanResults: List<BleDevice> = emptyList(),
    // --- Device main state inputs ---
    val wifi: WifiInfo = WifiInfo(),
    val keyboard: KeyboardInfo = KeyboardInfo(),
    // --- Remote text input through the ESP (docs/control-text-input.md) ---
    val textInput: TextInputInfo = TextInputInfo(),
    val textSend: TextSendState = TextSendState(),
    // --- Hosts ---
    val hosts: List<HostEntry> = emptyList(),
    val discoveredHosts: List<DiscoveredHost> = emptyList(),
    // --- Transitional / scan flags ---
    val wifiScanning: Boolean = false,
    val wifiScanDone: Boolean = false,
    val wifiNetworks: List<WifiNetwork> = emptyList(),
    val kbdScanning: Boolean = false,
    val kbdScanDone: Boolean = false,
    val kbdCandidates: List<KbdCandidate> = emptyList(),
    val hostScanning: Boolean = false,
    val hostScanDone: Boolean = false,
    // --- Diagnostics / misc ---
    val device: DeviceInfo = DeviceInfo(),
    val inFlight: Int = 0,
    val offlinePrompt: OfflinePrompt? = null,
    val mockScenarios: MockScenarios = MockScenarios(),
    /** Epoch millis of the last accepted ESP snapshot; drives Stale rendering. */
    val lastStateAt: Long? = null,
) {
    val mainState: MainState
        get() = when {
            !wifi.provisioned && keyboard.connected -> MainState.S1_KEYBOARD
            !wifi.provisioned -> MainState.S1
            !keyboard.connected -> MainState.S2
            else -> MainState.S3
        }

    val connected: Boolean get() = ble == BleLinkState.Connected

    val activeHost: HostEntry? get() = hosts.firstOrNull { it.active && it.connected }

    val onlineHosts: List<HostEntry> get() = hosts.filter { it.connected }

    val offlineHosts: List<HostEntry> get() = hosts.filter { !it.connected }

    val pairedHosts: List<HostEntry> get() = hosts.filter { it.paired }

    val onlineCount: Int get() = hosts.count { it.connected }

    val pairedCount: Int get() = hosts.count { it.paired }

    /**
     * Paired slots in index order followed by discovered-but-unpaired hosts.
     * A discovered host matching a paired slot is only shown once (as paired).
     */
    val hostRows: List<HostRow>
        get() {
            val paired = hosts
                .filter { it.paired }
                .sortedBy { it.index }
                .map { h ->
                    HostRow(
                        key = "slot-${h.index}",
                        index = h.index,
                        name = h.name,
                        host = h.host,
                        port = h.port,
                        bus = h.bus,
                        enc = h.enc,
                        paired = true,
                        connected = h.connected,
                        active = h.active,
                        discovered = discoveredHosts.any { it.host == h.host && it.port == h.port },
                        rttMs = h.rttMs,
                        op = h.op,
                        authFailed = h.authFailed,
                        error = h.error,
                    )
                }
            val unpaired = discoveredHosts
                .filter { d -> hosts.none { it.host == d.host && it.port == d.port } }
                .map { d ->
                    HostRow(
                        key = "disc-${d.host}:${d.port}",
                        index = null,
                        name = d.name,
                        host = d.host,
                        port = d.port,
                        bus = d.bus,
                        enc = d.enc,
                        paired = false,
                        connected = false,
                        active = false,
                        discovered = true,
                        rttMs = null,
                        op = null,
                        authFailed = false,
                        error = null,
                    )
                }
            return paired + unpaired
        }

    val discoveredUnpaired: List<HostRow> get() = hostRows.filter { !it.paired }
}

fun wifiErrorText(code: String?, fallback: String? = null): String = when (code) {
    "wrong_password" -> "密码错误，请检查后重试"
    "ap_not_found" -> "找不到该热点（AP 不存在或不在范围内）"
    "timeout" -> "连接超时，请靠近路由器后重试"
    else -> fallback ?: "配网失败，请重试"
}

fun kbdErrorText(code: String?, fallback: String? = null): String = when (code) {
    "timeout" -> "连接超时，请确认键盘处于 BLE 配对模式并靠近设备"
    "not_hid" -> "该设备不是 HID 输入设备，无法作为键盘使用"
    else -> fallback ?: "键盘连接失败，请重试"
}

/** Signal strength 0..4 bars for a RSSI value (dBm). */
fun rssiBars(rssi: Int?): Int = when {
    rssi == null -> 0
    rssi >= -55 -> 4
    rssi >= -67 -> 3
    rssi >= -78 -> 2
    rssi >= -88 -> 1
    else -> 0
}

fun formatUptime(seconds: Long): String {
    val s = seconds.coerceAtLeast(0)
    val h = s / 3600
    val m = (s % 3600) / 60
    val sec = s % 60
    return when {
        h > 0 -> "${h}h ${m.toString().padStart(2, '0')}m"
        m > 0 -> "${m}m ${sec.toString().padStart(2, '0')}s"
        else -> "${sec}s"
    }
}

fun maskPsk(psk: String): String {
    val clean = psk.trim()
    if (clean.length <= 12) return "•".repeat(clean.length)
    return clean.take(6) + "…" + clean.takeLast(4) + " (${clean.length})"
}

/** The firmware rejects CR; the app normalizes both CRLF and lone CR to LF. */
fun normalizeTextForEsp(raw: String): String =
    raw.replace("\r\n", "\n").replace('\r', '\n')

/** Zero-based UTF-16 index of the first character the ESP cannot send, or null. */
fun findUnsupportedTextIndex(text: String): Int? {
    var i = 0
    while (i < text.length) {
        val cp = text.codePointAt(i)
        val allowed = cp == '\n'.code || cp == '\t'.code || cp == '\b'.code ||
            (cp in 0x20..0xFFFF && cp != 0x7F && !Character.isISOControl(cp))
        if (!allowed) return i
        i += Character.charCount(cp)
    }
    return null
}

/** True when the text contains at least one non-ASCII code point. */
fun hasNonAsciiText(text: String): Boolean {
    var i = 0
    while (i < text.length) {
        val cp = text.codePointAt(i)
        if (cp >= 0x80) return true
        i += Character.charCount(cp)
    }
    return false
}

/** Splits text into <= maxChars code-point chunks (UTF-16 surrogate pairs stay intact). */
fun splitTextChunks(text: String, maxChars: Int): List<String> {
    if (text.isEmpty()) return emptyList()
    val limit = maxChars.coerceAtLeast(1)
    val out = ArrayList<String>()
    var start = 0
    var count = 0
    var i = 0
    while (i < text.length) {
        if (count == limit) {
            out.add(text.substring(start, i))
            start = i
            count = 0
        }
        val cp = text.codePointAt(i)
        i += Character.charCount(cp)
        count++
    }
    if (start < text.length) out.add(text.substring(start))
    return out
}
