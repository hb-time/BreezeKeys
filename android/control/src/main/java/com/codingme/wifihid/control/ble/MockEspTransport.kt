package com.codingme.wifihid.control.ble

import com.codingme.wifihid.control.model.BleLinkState
import com.codingme.wifihid.control.model.HostAuthOutcome
import com.codingme.wifihid.control.model.HostOp
import com.codingme.wifihid.control.model.HostScanOutcome
import com.codingme.wifihid.control.model.HostUri
import com.codingme.wifihid.control.model.KbdConnectOutcome
import com.codingme.wifihid.control.model.KbdScanOutcome
import com.codingme.wifihid.control.model.KeyboardInfo
import com.codingme.wifihid.control.model.KeyboardPhase
import com.codingme.wifihid.control.model.MockScenarios
import com.codingme.wifihid.control.model.OtaOutcome
import com.codingme.wifihid.control.model.OtaPhase
import com.codingme.wifihid.control.model.WifiInfo
import com.codingme.wifihid.control.model.WifiNetwork
import com.codingme.wifihid.control.model.WifiOutcome
import com.codingme.wifihid.control.model.WifiPhase
import com.codingme.wifihid.control.model.kbdErrorText
import com.codingme.wifihid.control.model.wifiErrorText
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.launch
import org.json.JSONArray
import org.json.JSONObject

/**
 * Protocol-accurate ESP32-C3 simulator. It produces the same async JSON frames
 * described in docs/control-gatt.md so the UI/ViewModel code path is identical
 * for demo mode and real hardware.
 */
class MockEspTransport : BleTransport {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)

    private val _incoming = MutableSharedFlow<String>(replay = 0, extraBufferCapacity = 256)
    override val incoming: SharedFlow<String> = _incoming

    private val _linkState = MutableStateFlow(BleLinkState.Disconnected)
    override val linkState: StateFlow<BleLinkState> = _linkState

    private val _linkError = MutableStateFlow<String?>(null)
    override val linkError: StateFlow<String?> = _linkError

    private val _scanResults = MutableStateFlow<List<BleDevice>>(emptyList())
    override val scanResults: StateFlow<List<BleDevice>> = _scanResults

    private val _scanning = MutableStateFlow(false)
    override val scanning: StateFlow<Boolean> = _scanning

    private val _connectedDevice = MutableStateFlow<BleDevice?>(null)
    override val connectedDevice: StateFlow<BleDevice?> = _connectedDevice

    /** Fault-injection switches controlled from Settings (demo mode only). */
    val scenarios = MutableStateFlow(MockScenarios())

    private val mockDevices = listOf(
        BleDevice("wifihid-ctrl-A720", "AA:BB:CC:DD:A7:20", -46, "A720"),
        BleDevice("wifihid-ctrl-3F1C", "AA:BB:CC:DD:3F:1C", -71, "3F1C"),
    )

    private data class MockHost(
        val index: Int,
        val name: String,
        val host: String,
        val port: Int,
        val bus: String,
        val enc: Boolean,
        var connected: Boolean = false,
        var active: Boolean = false,
        var rttMs: Int? = null,
        var op: HostOp? = null,
        var authFailed: Boolean = false,
        var error: String? = null,
    )

    private var lastDevice: BleDevice? = null
    private var wantConnected = false
    private var scanJob: Job? = null
    private var connectJob: Job? = null
    private var otaJob: Job? = null
    private var textJob: Job? = null

    private var uptimeStart = System.currentTimeMillis()
    private var uptimeBaseSec = 3725L
    private var deviceIp: String? = null
    private var otaVersion = "0.10.0"
    private var otaState = OtaPhase.Idle
    private var otaTarget: String? = null
    private var otaChannel: String? = null
    private var otaNotes: String? = null
    private var otaError: String? = null
    private var otaMessage: String? = null
    private var otaBytes = 0L
    private var otaTotal = 0L
    private var otaPercent = 0
    private var otaAttempt = 0
    private var otaAvailable = false
    private var otaRollback = false
    private var wifi = WifiInfo()
    private var keyboard = KeyboardInfo()
    private val mockHosts = mutableListOf<MockHost>()

    // ---------------------------------------------------------------- link/scan

    override fun startScan() {
        if (_linkState.value == BleLinkState.Connected || _linkState.value == BleLinkState.Connecting) return
        scanJob?.cancel()
        _scanResults.value = emptyList()
        _scanning.value = true
        _linkError.value = null
        scanJob = scope.launch {
            val deltas = listOf(0, -3, 2)
            for ((i, delta) in deltas.withIndex()) {
                delay(if (i == 0) 420 else 800)
                _scanResults.value = mockDevices
                    .map { it.copy(rssi = it.rssi + delta) }
                    .sortedByDescending { it.rssi }
            }
            delay(900)
            _scanning.value = false
        }
    }

    override fun stopScan() {
        scanJob?.cancel()
        scanJob = null
        _scanning.value = false
    }

    override fun connect(device: BleDevice) {
        stopScan()
        connectJob?.cancel()
        _linkError.value = null
        lastDevice = device
        wantConnected = true
        _connectedDevice.value = device
        _linkState.value = BleLinkState.Connecting
        connectJob = scope.launch {
            delay(650)
            if (!wantConnected) return@launch
            ensureDemoHosts()
            _linkState.value = BleLinkState.Connected
            emitEvent("state", snapshotJson())
        }
    }

    /**
     * Seed a three-machine table once, so the landscape quick-switch panel can be
     * demonstrated (and screenshotted) without a real ESP32-C3 on the bench.
     * Pairing flows keep using the next free slot.
     */
    private fun ensureDemoHosts() {
        if (mockHosts.isNotEmpty()) return
        mockHosts += MockHost(
            index = 0,
            name = "Studio-PC",
            host = "10.0.0.11",
            port = 37650,
            bus = "virtual",
            enc = true,
            connected = true,
            active = true,
            rttMs = 21,
        )
        mockHosts += MockHost(
            index = 1,
            name = "Office-PC",
            host = "10.0.0.12",
            port = 37650,
            bus = "virtual",
            enc = true,
            connected = true,
            rttMs = 13,
        )
        mockHosts += MockHost(
            index = 2,
            name = "Media-PC",
            host = "10.0.0.13",
            port = 37650,
            bus = "virtual",
            enc = false,
            connected = false,
        )
    }

    override fun reconnect() {
        val device = lastDevice
        if (device == null) {
            _linkError.value = "没有可重连的设备"
            _linkState.value = BleLinkState.Failed
            return
        }
        connect(device)
    }

    override fun disconnect() {
        wantConnected = false
        scanJob?.cancel()
        connectJob?.cancel()
        connectJob = null
        _scanning.value = false
        _linkState.value = BleLinkState.Disconnected
        _connectedDevice.value = null
        _linkError.value = null
    }

    /** Demo helper: drop the BLE link for [seconds], then auto reconnect. */
    fun simulateLinkDrop(seconds: Int = 4) {
        if (_linkState.value != BleLinkState.Connected) return
        connectJob?.cancel()
        connectJob = scope.launch {
            _linkState.value = BleLinkState.Reconnecting
            delay(seconds * 1000L)
            if (!wantConnected) return@launch
            _linkState.value = BleLinkState.Connected
            emitEvent("state", snapshotJson())
        }
    }

    override fun dispose() {
        disconnect()
        otaJob?.cancel()
        textJob?.cancel()
        scope.cancel()
    }

    // ---------------------------------------------------------------- TX path

    override fun send(frame: String): Boolean {
        if (_linkState.value != BleLinkState.Connected) return false
        val obj = try {
            JSONObject(frame.trim())
        } catch (_: Throwable) {
            return false
        }
        val id = obj.longOrNull("id") ?: return false
        val cmd = obj.stringOrNull("cmd") ?: return false
        val args = obj.optJSONObject("args")
        scope.launch {
            delay(45)
            handleCommand(id, cmd, args)
        }
        return true
    }

    private fun handleCommand(id: Long, cmd: String, args: JSONObject?) {
        when (cmd) {
            "get_state" -> {
                emitResult(id, data = snapshotJson())
            }

            "wifi_scan" -> {
                emitResult(id)
                emitEvent("wifi_scan_started", JSONObject())
                val nets = listOf(
                    WifiNetwork("LabNet-2.4", -52, true),
                    WifiNetwork("LabNet", -61, true),
                    WifiNetwork("CMCC-Free", -73, true),
                    WifiNetwork("CoffeeShop-Guest", -82, false),
                )
                scope.launch {
                    for (n in nets) {
                        delay(170)
                        emitEvent(
                            "wifi_scan_item",
                            JSONObject().put("ssid", n.ssid).put("rssi", n.rssi).put("secured", n.secured),
                        )
                    }
                    delay(160)
                    emitEvent("wifi_scan_done", JSONObject().put("count", nets.size))
                }
            }

            "wifi_connect" -> {
                val ssid = args?.stringOrNull("ssid")?.trim().orEmpty()
                if (ssid.isEmpty()) {
                    emitResult(id, ok = false, error = "bad_args", message = "缺少 SSID")
                    return
                }
                emitResult(id)
                val outcome = scenarios.value.wifiOutcome
                scope.launch {
                    emitEvent("wifi_status", JSONObject().put("phase", "connecting").put("ssid", ssid))
                    delay(900)
                    if (outcome == WifiOutcome.WrongPassword || outcome == WifiOutcome.ApNotFound) {
                        val reason = if (outcome == WifiOutcome.WrongPassword) "wrong_password" else "ap_not_found"
                        wifi = WifiInfo(
                            provisioned = wifi.provisioned,
                            connected = false,
                            ssid = ssid,
                            phase = WifiPhase.Failed,
                            errorCode = reason,
                            errorMessage = wifiErrorText(reason),
                        )
                        emitEvent(
                            "wifi_status",
                            JSONObject().put("phase", "failed").put("reason", reason).put("message", wifi.errorMessage),
                        )
                        emitState()
                    } else {
                        emitEvent("wifi_status", JSONObject().put("phase", "obtaining_ip").put("ssid", ssid))
                        delay(1100)
                        if (outcome == WifiOutcome.Timeout) {
                            wifi = WifiInfo(
                                provisioned = wifi.provisioned,
                                connected = false,
                                ssid = ssid,
                                phase = WifiPhase.Failed,
                                errorCode = "timeout",
                                errorMessage = wifiErrorText("timeout"),
                            )
                            emitEvent(
                                "wifi_status",
                                JSONObject().put("phase", "failed").put("reason", "timeout").put("message", wifi.errorMessage),
                            )
                            emitState()
                        } else {
                            val ip = "192.168.2.244"
                            deviceIp = ip
                            wifi = WifiInfo(
                                provisioned = true,
                                connected = true,
                                ssid = ssid,
                                ip = ip,
                                rssi = -55,
                                phase = WifiPhase.Connected,
                            )
                            emitEvent(
                                "wifi_status",
                                JSONObject().put("phase", "connected").put("ssid", ssid).put("ip", ip).put("rssi", -55),
                            )
                            emitState()
                        }
                    }
                }
            }

            "wifi_forget" -> {
                emitResult(id)
                wifi = WifiInfo()
                deviceIp = null
                for (h in mockHosts) {
                    h.connected = false
                    h.active = false
                    h.rttMs = null
                    h.op = null
                }
                emitState()
            }

            "kbd_scan" -> {
                emitResult(id)
                emitEvent("kbd_scan_started", JSONObject())
                val outcome = scenarios.value.kbdScanOutcome
                scope.launch {
                    if (outcome == KbdScanOutcome.Normal) {
                        delay(450)
                        emitEvent(
                            "kbd_scan_item",
                            JSONObject()
                                .put("name", "B.O.W")
                                .put("address", "C5:6C:8A:1F:20:9A")
                                .put("rssi", -45)
                                .put("is_hid", true),
                        )
                        delay(260)
                        emitEvent(
                            "kbd_scan_item",
                            JSONObject()
                                .put("name", "Bluetooth Keyboard")
                                .put("address", "A4:C1:38:7B:2E:01")
                                .put("rssi", -63)
                                .put("is_hid", true),
                        )
                        delay(220)
                        emitEvent(
                            "kbd_scan_item",
                            JSONObject()
                                .put("name", "Mi Band 8")
                                .put("address", "D3:9A:2F:44:10:77")
                                .put("rssi", -74)
                                .put("is_hid", false),
                        )
                        delay(240)
                    } else {
                        delay(1100)
                    }
                    emitEvent("kbd_scan_done", JSONObject())
                }
            }

            "kbd_connect" -> {
                val address = args?.stringOrNull("address")?.uppercase().orEmpty()
                val fallbackName = args?.stringOrNull("name")
                val candidates = listOf(
                    Triple("B.O.W", "C5:6C:8A:1F:20:9A", -45 to true),
                    Triple("Bluetooth Keyboard", "A4:C1:38:7B:2E:01", -63 to true),
                    Triple("Mi Band 8", "D3:9A:2F:44:10:77", -74 to false),
                )
                val match = candidates.firstOrNull { it.second == address }
                if (address.isEmpty()) {
                    emitResult(id, ok = false, error = "bad_args", message = "缺少设备地址")
                    return
                }
                val name = match?.first ?: fallbackName ?: "BLE Keyboard"
                val rssi = match?.third?.first ?: -50
                val isHid = match?.third?.second ?: true
                emitResult(id)
                keyboard = KeyboardInfo(
                    connected = false,
                    name = name,
                    address = address,
                    rssi = rssi,
                    phase = KeyboardPhase.Connecting,
                )
                emitEvent(
                    "kbd_status",
                    JSONObject().put("phase", "connecting").put("name", name).put("address", address),
                )
                scope.launch {
                    delay(1000)
                    val outcome = scenarios.value.kbdConnectOutcome
                    if (!isHid || outcome == KbdConnectOutcome.NotHid) {
                        val reason = "not_hid"
                        keyboard = KeyboardInfo(
                            connected = false,
                            name = name,
                            address = address,
                            rssi = rssi,
                            phase = KeyboardPhase.Failed,
                            errorCode = reason,
                            errorMessage = kbdErrorText(reason),
                        )
                        emitState()
                        emitEvent(
                            "kbd_status",
                            JSONObject().put("phase", "failed").put("reason", reason).put("message", keyboard.errorMessage),
                        )
                    } else if (outcome == KbdConnectOutcome.Timeout) {
                        val reason = "timeout"
                        keyboard = KeyboardInfo(
                            connected = false,
                            name = name,
                            address = address,
                            rssi = rssi,
                            phase = KeyboardPhase.Failed,
                            errorCode = reason,
                            errorMessage = kbdErrorText(reason),
                        )
                        emitState()
                        emitEvent(
                            "kbd_status",
                            JSONObject().put("phase", "failed").put("reason", reason).put("message", keyboard.errorMessage),
                        )
                    } else {
                        keyboard = KeyboardInfo(
                            connected = true,
                            name = name,
                            address = address,
                            rssi = rssi,
                            battery = 86,
                            phase = KeyboardPhase.Connected,
                        )
                        emitState()
                        emitEvent(
                            "kbd_status",
                            JSONObject()
                                .put("phase", "connected")
                                .put("name", name)
                                .put("address", address)
                                .put("rssi", rssi)
                                .put("battery", 86),
                        )
                    }
                }
            }

            "kbd_disconnect", "kbd_forget" -> {
                emitResult(id)
                keyboard = KeyboardInfo()
                emitState()
                emitEvent("kbd_status", JSONObject().put("phase", "disconnected"))
            }

            "host_scan" -> {
                emitResult(id)
                emitEvent("host_scan_started", JSONObject())
                val outcome = scenarios.value.hostScanOutcome
                val found = listOf(
                    Triple("BKL-AL20", "192.168.2.125", 37650),
                    Triple("PC-Target", "192.168.2.204", 37650),
                    Triple("Living-Room-TV", "192.168.2.88", 37650),
                )
                scope.launch {
                    if (outcome == HostScanOutcome.Normal) {
                        for (item in found) {
                            delay(230)
                            emitEvent(
                                "host_scan_item",
                                JSONObject()
                                    .put("name", item.first)
                                    .put("host", item.second)
                                    .put("port", item.third)
                                    .put("bus", "virtual")
                                    .put("enc", true),
                            )
                        }
                        delay(200)
                    } else {
                        delay(900)
                    }
                    emitEvent("host_scan_done", JSONObject())
                }
            }

            "host_pair" -> {
                val host = args?.stringOrNull("host")?.trim().orEmpty()
                val port = args?.intOrNull("port") ?: 37650
                val psk = args?.stringOrNull("psk")?.trim().orEmpty()
                val bus = args?.stringOrNull("bus") ?: "virtual"
                val enc = args?.optBoolean("enc", true) ?: true
                if (host.isEmpty()) {
                    emitResult(id, ok = false, error = "bad_args", message = "缺少主机地址")
                    return
                }
                if (!HostUri.isValidPsk(psk)) {
                    emitResult(id, ok = false, error = "bad_psk", message = "PSK 必须为 64 位十六进制")
                    return
                }
                val existing = mockHosts.firstOrNull { it.host == host && it.port == port }
                if (existing != null) {
                    existing.authFailed = false
                    existing.error = null
                    emitResult(
                        id,
                        data = JSONObject()
                            .put("index", existing.index)
                            .put("name", existing.name)
                            .put("host", existing.host)
                            .put("port", existing.port),
                    )
                    emitState()
                } else {
                    val free = (0 until 8).firstOrNull { slot -> mockHosts.none { it.index == slot } }
                    if (free == null) {
                        emitResult(id, ok = false, error = "table_full", message = "主机表已满（最多 8 台）")
                        return
                    }
                    val name = args?.stringOrNull("name")?.trim()?.takeIf { it.isNotEmpty() } ?: host
                    val created = MockHost(index = free, name = name, host = host, port = port, bus = bus, enc = enc)
                    mockHosts += created
                    emitResult(
                        id,
                        data = JSONObject()
                            .put("index", created.index)
                            .put("name", created.name)
                            .put("host", created.host)
                            .put("port", created.port),
                    )
                    emitState()
                }
            }

            "host_connect" -> {
                val index = args?.intOrNull("index") ?: -1
                val host = mockHosts.firstOrNull { it.index == index }
                if (host == null) {
                    emitResult(id, ok = false, error = "not_found", message = "主机不存在")
                    return
                }
                emitResult(id)
                host.op = HostOp.Connecting
                host.error = null
                host.authFailed = false
                emitEvent("host_status", JSONObject().put("index", index).put("phase", "connecting"))
                scope.launch {
                    delay(900)
                    if (scenarios.value.hostAuthOutcome == HostAuthOutcome.RotatedPsk) {
                        host.connected = false
                        host.active = false
                        host.op = null
                        host.rttMs = null
                        host.authFailed = true
                        host.error = "认证失败：PSK 已轮换，需重新配对"
                        emitState()
                        emitEvent(
                            "host_status",
                            JSONObject().put("index", index).put("phase", "auth_failed").put("message", host.error),
                        )
                    } else {
                        host.connected = true
                        host.authFailed = false
                        host.error = null
                        host.op = null
                        host.rttMs = baseRtt(host)
                        if (mockHosts.none { it.active && it.connected }) host.active = true
                        emitState()
                        emitEvent(
                            "host_status",
                            JSONObject()
                                .put("index", index)
                                .put("phase", "connected")
                                .put("rtt_ms", host.rttMs)
                                .put("name", host.name),
                        )
                    }
                }
            }

            "host_disconnect" -> {
                val index = args?.intOrNull("index") ?: -1
                val host = mockHosts.firstOrNull { it.index == index }
                if (host == null) {
                    emitResult(id, ok = false, error = "not_found", message = "主机不存在")
                    return
                }
                emitResult(id)
                host.connected = false
                host.active = false
                host.rttMs = null
                host.op = null
                host.error = null
                emitState()
                emitEvent("host_status", JSONObject().put("index", index).put("phase", "disconnected"))
            }

            "host_delete" -> {
                val index = args?.intOrNull("index") ?: -1
                val removed = mockHosts.removeAll { it.index == index }
                if (!removed) {
                    emitResult(id, ok = false, error = "not_found", message = "主机不存在")
                    return
                }
                mockHosts.forEach { it.op = null }
                emitResult(id)
                emitState()
            }

            "host_swap" -> {
                val from = args?.intOrNull("from") ?: -1
                val to = args?.intOrNull("to") ?: -1
                val a = mockHosts.firstOrNull { it.index == from }
                val b = mockHosts.firstOrNull { it.index == to }
                if (from == to || a == null || b == null) {
                    emitResult(id, ok = false, error = "bad_args", message = "只能调整两台已配对主机")
                    return
                }
                mockHosts[mockHosts.indexOf(a)] = b.copy(index = from)
                mockHosts[mockHosts.indexOf(b)] = a.copy(index = to)
                mockHosts.sortBy { it.index }
                emitResult(id, data = snapshotJson())
                emitState()
            }

            "use" -> {
                val index = args?.intOrNull("index") ?: -1
                val target = mockHosts.firstOrNull { it.index == index }
                when {
                    target == null -> emitResult(id, ok = false, error = "not_found", message = "主机不存在")
                    target.authFailed -> emitResult(
                        id,
                        ok = false,
                        error = "auth_failed",
                        message = "认证失败：PSK 已轮换，需重新配对",
                    )
                    !target.connected -> emitResult(id, ok = false, error = "offline", message = "目标离线，需先重连")
                    else -> {
                        emitResult(id)
                        target.op = HostOp.Switching
                        emitEvent(
                            "host_status",
                            JSONObject().put("index", index).put("phase", "switching").put("name", target.name),
                        )
                        scope.launch {
                            delay(320)
                            for (h in mockHosts) {
                                h.op = null
                                h.active = h === target
                            }
                            target.rttMs = baseRtt(target) + 3
                            emitEvent(
                                "host_status",
                                JSONObject()
                                    .put("index", index)
                                    .put("phase", "switched")
                                    .put("name", target.name)
                                    .put("rtt_ms", target.rttMs),
                            )
                            emitState()
                        }
                    }
                }
            }

            "ota_check" -> {
                emitResult(id, data = otaJson())
                otaJob?.cancel()
                otaState = OtaPhase.Checking
                otaAvailable = false
                otaError = null
                otaMessage = null
                emitEvent("ota_status", otaJson())
                otaJob = scope.launch {
                    delay(650)
                    when (scenarios.value.otaOutcome) {
                        OtaOutcome.NoUpdate -> {
                            otaTarget = null
                            otaChannel = null
                            otaNotes = null
                            otaAvailable = false
                            otaState = OtaPhase.Idle
                            otaError = null
                            otaMessage = null
                        }
                        else -> {
                            otaTarget = "0.11.0"
                            otaChannel = "beta"
                            otaNotes = "修复：OTA 自检、BLE 重连退避；新增固件版本页。"
                            otaAvailable = true
                            otaTotal = 1_540_096
                            otaState = OtaPhase.Idle
                            otaError = null
                            otaMessage = null
                        }
                    }
                    emitEvent("ota_status", otaJson())
                }
            }

            "ota_start" -> {
                if (otaState != OtaPhase.Idle && otaState != OtaPhase.Failed &&
                    otaState != OtaPhase.RolledBack && otaState != OtaPhase.Success
                ) {
                    emitResult(id, ok = false, error = "busy", message = "升级正在进行中")
                } else {
                    emitResult(id, data = otaJson())
                    startMockOta()
                }
            }

            "ota_cancel" -> {
                if (otaState == OtaPhase.Checking || otaState == OtaPhase.Downloading) {
                    otaJob?.cancel()
                    otaState = OtaPhase.Failed
                    otaError = "cancelled"
                    otaMessage = "升级已取消（旧固件仍在运行）"
                    emitResult(id, data = otaJson())
                    emitEvent("ota_status", otaJson())
                } else {
                    emitResult(id, ok = false, error = "not_cancellable", message = "当前阶段不允许取消")
                }
            }

            "ota_status" -> emitResult(id, data = otaJson())

            "text_input" -> {
                val text = args?.stringOrNull("text").orEmpty()
                if (text.isEmpty()) {
                    emitResult(id, ok = false, error = "text_empty", message = "请输入要发送的字符")
                    return
                }
                if (text.length > 128) {
                    emitResult(id, ok = false, error = "text_too_long", message = "单次最多 128 个字符")
                    return
                }
                val interval = args?.intOrNull("interval_ms") ?: 12
                val total = text.length
                emitResult(id, data = JSONObject().put("accepted", total).put("interval_ms", interval))
                textJob?.cancel()
                emitEvent(
                    "text_status",
                    JSONObject().put("phase", "typing").put("sent", 0)
                        .put("total", total).put("remaining", total),
                )
                textJob = scope.launch {
                    // Demo mode: keep the animation short even for long input.
                    delay((8 + interval).toLong() * total.coerceIn(1, 24))
                    emitEvent(
                        "text_status",
                        JSONObject().put("phase", "done").put("sent", total)
                            .put("total", total).put("remaining", 0),
                    )
                }
            }

            "text_stop" -> {
                textJob?.cancel()
                textJob = null
                emitResult(id)
                emitEvent(
                    "text_status",
                    JSONObject().put("phase", "aborted").put("sent", 0)
                        .put("total", 0).put("remaining", 0).put("reason", "user"),
                )
            }

            "device_reboot" -> {
                emitResult(id)
                scope.launch {
                    delay(250)
                    _linkState.value = BleLinkState.Reconnecting
                    delay(1500)
                    uptimeBaseSec = 0
                    uptimeStart = System.currentTimeMillis()
                    for (h in mockHosts) {
                        h.connected = false
                        h.active = false
                        h.rttMs = null
                        h.op = null
                    }
                    keyboard = KeyboardInfo()
                    _linkState.value = BleLinkState.Connected
                    emitState()
                }
            }

            "factory_reset" -> {
                emitResult(id)
                scope.launch {
                    delay(200)
                    _linkState.value = BleLinkState.Reconnecting
                    delay(1600)
                    wifi = WifiInfo()
                    keyboard = KeyboardInfo()
                    deviceIp = null
                    mockHosts.clear()
                    uptimeBaseSec = 0
                    uptimeStart = System.currentTimeMillis()
                    _linkState.value = BleLinkState.Connected
                    emitState()
                }
            }

            else -> emitResult(id, ok = false, error = "unknown_cmd", message = "未知命令：$cmd")
        }
    }

    // ---------------------------------------------------------------- JSON emit

    private fun emit(obj: JSONObject) {
        _incoming.tryEmit(obj.toString() + "\n")
    }

    private fun emitEvent(event: String, data: JSONObject) {
        emit(JSONObject().put("event", event).put("data", data))
    }

    private fun emitState() = emitEvent("state", snapshotJson())

    private fun emitResult(
        id: Long,
        ok: Boolean = true,
        data: JSONObject? = null,
        error: String? = null,
        message: String? = null,
    ) {
        val obj = JSONObject().put("id", id).put("event", "result").put("ok", ok)
        if (data != null) obj.put("data", data)
        if (!ok) {
            obj.put("error", error ?: "error")
            if (message != null) obj.put("message", message)
        }
        emit(obj)
    }

    private fun baseRtt(host: MockHost): Int {
        val lastOctet = host.host.substringAfterLast('.').toIntOrNull() ?: 0
        return 16 + (lastOctet % 19)
    }

    private fun otaJson(): JSONObject = JSONObject().apply {
        put("state", otaState.wire)
        put("current", otaVersion)
        put("version", otaTarget ?: JSONObject.NULL)
        put("previous", if (otaTarget != null) otaVersion else JSONObject.NULL)
        put("channel", otaChannel ?: JSONObject.NULL)
        put("notes", otaNotes ?: JSONObject.NULL)
        put("error", otaError ?: JSONObject.NULL)
        put("message", otaMessage ?: JSONObject.NULL)
        put("bytes", otaBytes)
        put("total", otaTotal)
        put("percent", otaPercent)
        put("attempt", otaAttempt)
        put("available", otaAvailable)
        put("rollback", otaRollback)
        put("pending_verify", otaState == OtaPhase.SelfTest)
        put("capable", true)
        put("busy", otaState == OtaPhase.Checking || otaState == OtaPhase.Downloading ||
            otaState == OtaPhase.Verifying || otaState == OtaPhase.Ready || otaState == OtaPhase.Rebooting)
        put("partition", "ota_0")
        put("slot_size", 1_835_008)
    }

    private fun startMockOta() {
        val outcome = scenarios.value.otaOutcome
        if (outcome == OtaOutcome.NoUpdate) {
            otaError = "no_update"
            otaMessage = "当前已是最新版本"
            otaState = OtaPhase.Failed
            emitEvent("ota_status", otaJson())
            return
        }
        otaTarget = "0.11.0"
        otaChannel = "beta"
        otaNotes = "修复：OTA 自检、BLE 重连退避；新增固件版本页。"
        otaAvailable = false
        otaError = null
        otaMessage = null
        otaRollback = false
        otaTotal = 1_540_096
        otaBytes = 0
        otaPercent = 0
        otaAttempt = 1
        otaState = OtaPhase.Downloading
        otaJob?.cancel()
        otaJob = scope.launch {
            emitEvent("ota_status", otaJson())
            val steps = 10
            for (i in 1..steps) {
                delay(260)
                otaBytes = otaTotal * i / steps
                otaPercent = i * 100 / steps
                emitEvent("ota_status", otaJson())
                if (outcome == OtaOutcome.DownloadFailure && i == 6) {
                    otaState = OtaPhase.Failed
                    otaError = "download_failed"
                    otaMessage = "下载中断（已保留旧固件，可重试）"
                    emitEvent("ota_status", otaJson())
                    return@launch
                }
            }
            otaState = OtaPhase.Verifying
            emitEvent("ota_status", otaJson())
            delay(700)
            otaState = OtaPhase.Ready
            emitEvent("ota_status", otaJson())
            delay(500)
            otaState = OtaPhase.Rebooting
            emitEvent("ota_status", otaJson())
            delay(900)
            otaState = OtaPhase.SelfTest
            emitEvent("ota_status", otaJson())
            delay(1200)
            if (outcome == OtaOutcome.Rollback) {
                otaState = OtaPhase.RolledBack
                otaRollback = true
                otaError = "self_test_failed"
                otaMessage = "新固件自检失败，已自动回滚到 $otaVersion"
                otaAvailable = false
                emitEvent("ota_status", otaJson())
            } else {
                otaVersion = "0.11.0"
                otaState = OtaPhase.Success
                otaRollback = false
                otaError = null
                otaMessage = null
                otaAvailable = false
                otaPercent = 100
                emitEvent("ota_status", otaJson())
                emitEvent("state", snapshotJson())
            }
        }
    }

    private fun snapshotJson(): JSONObject {
        val uptime = uptimeBaseSec + (System.currentTimeMillis() - uptimeStart) / 1000
        return JSONObject().apply {
            put(
                "device",
                JSONObject().apply {
                    put("name", "wifihid-ctrl")
                    put("fw", "$otaVersion-ctrl")
                    put("fw_build", otaVersion)
                    put("hw", "esp32-c3-devkitm-1")
                    put("chip", "esp32c3")
                    put("partition", "ota_0")
                    put("slot_size", 1_835_008)
                    put("mac", "02:00:00:00:00:00")
                    put("ip", deviceIp ?: JSONObject.NULL)
                    put("free_flash", 296_000)
                    put("free_heap", 148_512)
                    put("uptime", uptime)
                    put("ota", otaJson())
                },
            )
            put(
                "wifi",
                JSONObject().apply {
                    put("provisioned", wifi.provisioned)
                    put("connected", wifi.connected)
                    put("ssid", wifi.ssid ?: JSONObject.NULL)
                    put("ip", wifi.ip ?: JSONObject.NULL)
                    put("rssi", wifi.rssi ?: JSONObject.NULL)
                    put("phase", wifi.phase.wire)
                    put("reason", wifi.errorCode ?: JSONObject.NULL)
                    put("message", wifi.errorMessage ?: JSONObject.NULL)
                },
            )
            put(
                "keyboard",
                JSONObject().apply {
                    put("connected", keyboard.connected)
                    put("name", keyboard.name ?: JSONObject.NULL)
                    put("address", keyboard.address ?: JSONObject.NULL)
                    put("rssi", keyboard.rssi ?: JSONObject.NULL)
                    put("battery", keyboard.battery ?: JSONObject.NULL)
                    put("phase", keyboard.phase.wire)
                    put("reason", keyboard.errorCode ?: JSONObject.NULL)
                    put("message", keyboard.errorMessage ?: JSONObject.NULL)
                },
            )
            put("active_host", mockHosts.firstOrNull { it.active && it.connected }?.index ?: -1)
            put(
                "text_input",
                JSONObject().apply {
                    put("supported", true)
                    put("unicode", true)
                    put("max_chars", 128)
                    put("max_bytes", 384)
                    put("default_interval_ms", 30)
                    put("min_interval_ms", 4)
                    put("max_interval_ms", 100)
                    put("max_queue", 2)
                },
            )
            put(
                "hosts",
                JSONArray().apply {
                    mockHosts.sortedBy { it.index }.forEach { h ->
                        put(
                            JSONObject().apply {
                                put("index", h.index)
                                put("name", h.name)
                                put("host", h.host)
                                put("port", h.port)
                                put("bus", h.bus)
                                put("enc", h.enc)
                                put("paired", true)
                                put("connected", h.connected)
                                put("active", h.active)
                                put("rtt_ms", h.rttMs ?: JSONObject.NULL)
                                put("auth_failed", h.authFailed)
                                put("error", h.error ?: JSONObject.NULL)
                            },
                        )
                    }
                },
            )
        }
    }
}
