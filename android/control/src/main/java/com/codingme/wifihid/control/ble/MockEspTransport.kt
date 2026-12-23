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

    private var uptimeStart = System.currentTimeMillis()
    private var uptimeBaseSec = 3725L
    private var deviceIp: String? = null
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

    private fun snapshotJson(): JSONObject {
        val uptime = uptimeBaseSec + (System.currentTimeMillis() - uptimeStart) / 1000
        return JSONObject().apply {
            put(
                "device",
                JSONObject().apply {
                    put("name", "wifihid-ctrl")
                    put("fw", "0.8.0-ctrl")
                    put("mac", "02:00:00:00:00:00")
                    put("ip", deviceIp ?: JSONObject.NULL)
                    put("free_flash", 785_680)
                    put("free_heap", 148_512)
                    put("uptime", uptime)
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
