package com.codingme.wifihid.control.vm

import android.app.Application
import android.content.Context
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.codingme.wifihid.control.ble.BleDevice
import com.codingme.wifihid.control.ble.BleTransport
import com.codingme.wifihid.control.ble.CommandCodec
import com.codingme.wifihid.control.ble.Incoming
import com.codingme.wifihid.control.ble.IncomingParser
import com.codingme.wifihid.control.ble.MockEspTransport
import com.codingme.wifihid.control.ble.RealBleTransport
import com.codingme.wifihid.control.ble.StateCodec
import com.codingme.wifihid.control.ble.intOrNull
import com.codingme.wifihid.control.ble.stringOrNull
import com.codingme.wifihid.control.model.BleLinkState
import com.codingme.wifihid.control.model.DeviceState
import com.codingme.wifihid.control.model.GattLog
import com.codingme.wifihid.control.model.HostEntry
import com.codingme.wifihid.control.model.HostOp
import com.codingme.wifihid.control.model.HostUri
import com.codingme.wifihid.control.model.KbdCandidate
import com.codingme.wifihid.control.model.KeyboardInfo
import com.codingme.wifihid.control.model.KeyboardPhase
import com.codingme.wifihid.control.model.LogDir
import com.codingme.wifihid.control.model.MockScenarios
import com.codingme.wifihid.control.model.OfflinePrompt
import com.codingme.wifihid.control.model.OtaPhase
import com.codingme.wifihid.control.model.PairDone
import com.codingme.wifihid.control.model.PairUiState
import com.codingme.wifihid.control.model.TextPhase
import com.codingme.wifihid.control.model.TextSendState
import com.codingme.wifihid.control.model.ToastEvent
import com.codingme.wifihid.control.model.WifiInfo
import com.codingme.wifihid.control.model.WifiPhase
import com.codingme.wifihid.control.model.findUnsupportedTextIndex
import com.codingme.wifihid.control.model.hasNonAsciiText
import com.codingme.wifihid.control.model.kbdErrorText
import com.codingme.wifihid.control.model.normalizeTextForEsp
import com.codingme.wifihid.control.model.splitTextChunks
import com.codingme.wifihid.control.model.wifiErrorText
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asSharedFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import org.json.JSONObject
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Single source of truth for the control terminal.
 *
 * The ViewModel is transport-agnostic: it only exchanges newline-delimited JSON
 * frames with a [BleTransport] (real BLE GATT or the protocol-accurate mock).
 */
class ControlViewModel(app: Application) : AndroidViewModel(app) {

    private val prefs = app.getSharedPreferences("control_prefs", Context.MODE_PRIVATE)

    private val _state = MutableStateFlow(DeviceState(mockMode = prefs.getBoolean("mock_mode", false)))
    val state: StateFlow<DeviceState> = _state.asStateFlow()

    private val _logs = MutableStateFlow<List<GattLog>>(emptyList())
    val logs: StateFlow<List<GattLog>> = _logs.asStateFlow()

    private val _pairState = MutableStateFlow(PairUiState())
    val pairState: StateFlow<PairUiState> = _pairState.asStateFlow()

    private val _toasts = MutableSharedFlow<ToastEvent>(extraBufferCapacity = 16)
    val toasts: SharedFlow<ToastEvent> = _toasts.asSharedFlow()

    private val _factoryResetDone = MutableSharedFlow<Unit>(extraBufferCapacity = 2)
    val factoryResetDone: SharedFlow<Unit> = _factoryResetDone.asSharedFlow()

    private data class PendingCmd(val cmd: String, val args: Map<String, Any?>)

    private var transport: BleTransport? = null
    private val transportJobs = mutableListOf<Job>()
    private var nextCommandId = 1L
    private var nextLogSeq = 1L
    private var nextToastId = 1L
    private val pending = LinkedHashMap<Long, PendingCmd>()
    private var pendingUseIndex: Int? = null
    private var awaitingFactoryReset = false
    private val textQueue = ArrayDeque<String>()
    private var textIntervalMs = 30
    private var textTotalChars = 0
    private var textBaseSent = 0
    private var textCurrentChunkLen = 0
    private val timeFmt = SimpleDateFormat("HH:mm:ss.SSS", Locale.US)

    init {
        attachTransport(_state.value.mockMode)
    }

    // ---------------------------------------------------------------- transport binding

    private fun attachTransport(mock: Boolean) {
        transportJobs.forEach { it.cancel() }
        transportJobs.clear()
        transport?.dispose()
        pending.clear()
        pendingUseIndex = null
        awaitingFactoryReset = false
        textQueue.clear()
        textTotalChars = 0
        textBaseSent = 0
        textCurrentChunkLen = 0
        _pairState.value = PairUiState()
        _logs.value = emptyList()
        nextCommandId = 1L

        val t: BleTransport = if (mock) MockEspTransport() else RealBleTransport(getApplication())
        transport = t
        _state.value = DeviceState(mockMode = mock)

        transportJobs += viewModelScope.launch {
            t.incoming.collect { raw -> onFrame(raw) }
        }
        transportJobs += viewModelScope.launch {
            t.linkState.collect { link -> onLinkState(link) }
        }
        transportJobs += viewModelScope.launch {
            t.linkError.collect { err ->
                if (err != null && _state.value.bleError != err) {
                    _state.update { it.copy(bleError = err) }
                }
            }
        }
        transportJobs += viewModelScope.launch {
            t.scanResults.collect { list -> _state.update { it.copy(bleScanResults = list) } }
        }
        transportJobs += viewModelScope.launch {
            t.scanning.collect { scanning -> _state.update { it.copy(bleScanning = scanning) } }
        }
        transportJobs += viewModelScope.launch {
            t.connectedDevice.collect { dev ->
                _state.update {
                    it.copy(
                        bleDeviceName = dev?.name ?: it.bleDeviceName,
                        bleDeviceId = dev?.address ?: it.bleDeviceId,
                    )
                }
            }
        }
    }

    fun setMockMode(enabled: Boolean) {
        if (_state.value.mockMode == enabled) return
        prefs.edit().putBoolean("mock_mode", enabled).apply()
        attachTransport(enabled)
    }

    private fun onLinkState(link: BleLinkState) {
        val prev = _state.value.ble
        _state.update { it.copy(ble = link) }
        when (link) {
            BleLinkState.Connected -> {
                _state.update { it.copy(bleError = null) }
                if (prev != BleLinkState.Connected) {
                    addLog(LogDir.Sys, "BLE 控制链路就绪 → get_state")
                    sendCommand("get_state", force = true)
                }
            }
            BleLinkState.Connecting -> {
                _state.update { it.copy(bleError = null) }
            }
            BleLinkState.Reconnecting, BleLinkState.Disconnected, BleLinkState.Failed -> {
                if (prev == BleLinkState.Connected) {
                    addLog(LogDir.Sys, "BLE 控制链路断开（${link.label}）")
                }
                clearTransientOnLinkDown()
            }
        }
    }

    private fun clearTransientOnLinkDown() {
        pending.clear()
        pendingUseIndex = null
        textQueue.clear()
        textIntervalMs = 30
        textTotalChars = 0
        textBaseSent = 0
        textCurrentChunkLen = 0
        _state.update { cur ->
            cur.copy(
                inFlight = 0,
                wifiScanning = false,
                kbdScanning = false,
                kbdScanDone = false,
                kbdCandidates = emptyList(),
                hostScanning = false,
                hosts = cur.hosts.map { it.copy(op = null) },
                keyboard = if (cur.keyboard.phase == KeyboardPhase.Connecting) {
                    cur.keyboard.copy(phase = KeyboardPhase.Disconnected)
                } else {
                    cur.keyboard
                },
                textSend = if (cur.textSend.active || cur.textSend.queuedChunks > 0) {
                    cur.textSend.copy(
                        phase = TextPhase.Aborted,
                        reason = "link",
                        queuedChunks = 0,
                        message = "BLE 控制连接中断，输入已停止",
                    )
                } else {
                    cur.textSend
                },
                wifi = if (cur.wifi.inProgress) {
                    cur.wifi.copy(
                        phase = if (cur.wifi.provisioned) WifiPhase.Failed else WifiPhase.Unprovisioned,
                        connected = false,
                        errorCode = "link",
                        errorMessage = "BLE 控制连接中断，请重试",
                    )
                } else {
                    cur.wifi
                },
            )
        }
        if (_pairState.value.busy) {
            _pairState.value = PairUiState(busy = false, error = "BLE 控制连接中断，配对未完成")
        }
        // Note: `awaitingFactoryReset` is intentionally kept here — the reset
        // command replies first and then drops/reconnects the BLE link before
        // pushing the wiped S1 snapshot; clearing it here would swallow the
        // "factory reset finished" navigation event.
    }

    // ---------------------------------------------------------------- BLE actions

    fun scanBle() {
        transport?.startScan()
    }

    fun stopBleScan() {
        transport?.stopScan()
    }

    fun connectBle(device: BleDevice) {
        _state.update { it.copy(bleError = null, bleScanning = false) }
        transport?.connect(device)
    }

    fun reconnectBle() {
        _state.update { it.copy(bleError = null) }
        transport?.reconnect()
    }

    fun disconnectBle() {
        transport?.disconnect()
    }

    /** Clears the stored error on the scan page (e.g. after changing mode). */
    fun clearBleError() {
        _state.update { it.copy(bleError = null) }
    }

    // ---------------------------------------------------------------- command layer

    fun sendCommand(
        cmd: String,
        args: Map<String, Any?> = emptyMap(),
        local: Map<String, Any?> = emptyMap(),
        force: Boolean = false,
    ): Long? {
        val t = transport ?: return null
        if (!force && _state.value.ble != BleLinkState.Connected) {
            toast("BLE 控制连接未就绪，请先连接设备")
            return null
        }
        val id = nextCommandId++
        val frame = CommandCodec.encode(id, cmd, args)
        pending[id] = PendingCmd(cmd, args + local)
        _state.update { it.copy(inFlight = pending.size) }
        addLog(LogDir.Tx, describeCommand(id, cmd, args))
        val sent = try {
            t.send(frame)
        } catch (_: Throwable) {
            false
        }
        if (!sent) {
            pending.remove(id)
            _state.update { it.copy(inFlight = pending.size) }
            addLog(LogDir.Sys, "#$id $cmd 发送失败：链路未就绪")
            toast("发送失败：BLE 链路未就绪")
            onSendFailed(cmd, args + local)
            return null
        }
        viewModelScope.launch {
            // OTA commands answer only after an HTTPS manifest fetch; the
            // download/verification progress arrives as async ota_status events.
            delay(if (cmd.startsWith("ota_")) 45_000 else 12_000)
            if (pending.remove(id) != null) {
                _state.update { it.copy(inFlight = pending.size) }
                addLog(LogDir.Sys, "#$id $cmd 响应超时")
                onCommandTimeout(cmd, args + local)
            }
        }
        return id
    }

    private fun describeCommand(id: Long, cmd: String, args: Map<String, Any?>): String {
        if (args.isEmpty()) return "#$id $cmd"
        val json = JSONObject()
        for ((k, v) in args) {
            if (v == null) continue
            json.put(
                k,
                when (k) {
                    "password", "psk" -> "••••••"
                    "text" -> "<${(v as? String)?.length ?: 0} chars>"
                    else -> v
                },
            )
        }
        return "#$id $cmd $json"
    }

    private fun summarizeRx(msg: Incoming): String = when (msg) {
        is Incoming.Response -> {
            val data = msg.data
            val extra = when {
                !msg.ok -> " error=${msg.error} message=${msg.message ?: ""}"
                data == null -> ""
                StateCodec.hasSnapshot(data) -> " data={state snapshot}"
                else -> " data=${data.toString().take(96)}"
            }
            "#${msg.id ?: "-"} result ok=${msg.ok}$extra"
        }
        is Incoming.Event -> {
            if (msg.event == "state") "state {snapshot}" else "${msg.event} ${msg.data.toString().take(120)}"
        }
        is Incoming.Unknown -> "非 JSON 帧：${msg.raw.take(80)}"
    }

    private fun addLog(dir: LogDir, text: String) {
        val entry = GattLog(nextLogSeq++, timeFmt.format(Date()), dir, text)
        _logs.update { (it + entry).takeLast(80) }
    }

    fun clearLogs() {
        _logs.value = emptyList()
    }

    private fun toast(text: String) {
        _toasts.tryEmit(ToastEvent(nextToastId++, text))
    }

    // ---------------------------------------------------------------- RX dispatch

    private fun onFrame(raw: String) {
        val msg = IncomingParser.parse(raw)
        addLog(LogDir.Rx, summarizeRx(msg))
        when (msg) {
            is Incoming.Response -> onResponse(msg)
            is Incoming.Event -> onEvent(msg.event, msg.data)
            is Incoming.Unknown -> Unit
        }
    }

    private fun onResponse(resp: Incoming.Response) {
        val id = resp.id
        val pendingCmd = if (id != null) pending.remove(id) else null
        _state.update { it.copy(inFlight = pending.size) }
        if (resp.ok) {
            val data = resp.data
            if (data != null && StateCodec.hasSnapshot(data)) applySnapshot(data)
            if (pendingCmd != null) onCommandOk(pendingCmd.cmd, pendingCmd.args, data)
        } else {
            val text = resp.message ?: resp.error ?: "未知错误"
            if (pendingCmd != null) {
                onCommandError(pendingCmd.cmd, pendingCmd.args, resp.error, text)
            } else {
                toast("操作失败：$text")
            }
        }
    }

    private fun onCommandOk(cmd: String, args: Map<String, Any?>, data: JSONObject?) {
        when (cmd) {
            "ota_check", "ota_start", "ota_cancel", "ota_status" -> {
                val ota = StateCodec.parseOta(data)
                _state.update { it.copy(device = it.device.copy(ota = ota)) }
                if (cmd == "ota_cancel") toast("已取消升级")
            }
            "host_pair" -> {
                val index = data?.intOrNull("index") ?: return
                val name = data.stringOrNull("name")
                    ?: (args["name"] as? String)
                    ?: (args["host"] as? String)
                    ?: "主机"
                val autoConnect = (args["autoConnect"] as? Boolean) ?: false
                _pairState.value = PairUiState(done = PairDone(index, name, autoConnect))
                toast("已配对：$name")
            }
            "wifi_forget" -> {
                _state.update { it.copy(wifi = WifiInfo(), device = it.device.copy(ip = null)) }
            }
            "kbd_forget" -> {
                _state.update { it.copy(keyboard = KeyboardInfo()) }
            }
            "host_delete" -> {
                val index = args["index"] as? Int
                if (index != null) {
                    _state.update { cur -> cur.copy(hosts = cur.hosts.filterNot { it.index == index }) }
                }
            }
            else -> Unit
        }
    }

    private fun onCommandError(cmd: String, args: Map<String, Any?>, error: String?, message: String) {
        when (cmd) {
            "ota_check", "ota_start" -> toast("升级请求失败：$message")
            "ota_cancel" -> toast(message)
            "wifi_scan" -> {
                _state.update { it.copy(wifiScanning = false, wifiScanDone = true) }
                toast(message)
            }
            "wifi_connect" -> {
                val code = error ?: "error"
                _state.update {
                    it.copy(
                        wifi = it.wifi.copy(
                            connected = false,
                            phase = WifiPhase.Failed,
                            errorCode = code,
                            errorMessage = wifiErrorText(code, message),
                        ),
                    )
                }
            }
            "wifi_forget" -> toast(message)
            "kbd_scan" -> {
                _state.update { it.copy(kbdScanning = false, kbdScanDone = true) }
                toast(message)
            }
            "kbd_connect" -> {
                val code = error ?: "error"
                _state.update {
                    it.copy(
                        keyboard = it.keyboard.copy(
                            connected = false,
                            phase = KeyboardPhase.Failed,
                            errorCode = code,
                            errorMessage = kbdErrorText(code, message),
                        ),
                    )
                }
                toast(message)
            }
            "kbd_disconnect", "kbd_forget" -> toast(message)
            "text_input", "text_stop" -> {
                textQueue.clear()
                textCurrentChunkLen = 0
                _state.update {
                    it.copy(
                        textSend = it.textSend.copy(
                            phase = TextPhase.Error,
                            queuedChunks = 0,
                            message = message,
                        ),
                    )
                }
                toast(message)
            }
            "host_scan" -> {
                _state.update { it.copy(hostScanning = false, hostScanDone = true) }
                toast(message)
            }
            "host_pair" -> _pairState.value = PairUiState(busy = false, error = message)
            "host_connect", "host_disconnect" -> {
                val idx = args["index"] as? Int
                if (idx != null) {
                    updateHost(idx) {
                        it.copy(
                            op = null,
                            error = message,
                            authFailed = it.authFailed || error == "auth_failed",
                            connected = if (error == "auth_failed") false else it.connected,
                        )
                    }
                }
                if (pendingUseIndex == idx) pendingUseIndex = null
                toast(message)
            }
            "host_delete" -> {
                val idx = args["index"] as? Int
                if (idx != null) updateHost(idx) { it.copy(op = null) }
                toast(message)
            }
            "host_swap" -> toast(message)
            "use" -> {
                val idx = args["index"] as? Int
                if (idx != null) {
                    updateHost(idx) { it.copy(op = null) }
                    val name = _state.value.hosts.firstOrNull { it.index == idx }?.name ?: "主机"
                    when (error) {
                        "offline" -> _state.update { it.copy(offlinePrompt = OfflinePrompt(idx, name, false)) }
                        "auth_failed" -> {
                            updateHost(idx) { it.copy(authFailed = true, error = message) }
                            _state.update { it.copy(offlinePrompt = OfflinePrompt(idx, name, true)) }
                        }
                        else -> toast(message)
                    }
                } else {
                    toast(message)
                }
            }
            "factory_reset" -> {
                awaitingFactoryReset = false
                toast(message)
            }
            else -> toast(message)
        }
    }

    private fun onSendFailed(cmd: String, args: Map<String, Any?>) {
        when (cmd) {
            "wifi_scan" -> _state.update { it.copy(wifiScanning = false) }
            "wifi_connect" -> _state.update {
                it.copy(
                    wifi = it.wifi.copy(
                        connected = false,
                        phase = if (it.wifi.provisioned) WifiPhase.Failed else WifiPhase.Unprovisioned,
                        errorCode = "link",
                        errorMessage = "BLE 链路未就绪",
                    ),
                )
            }
            "kbd_scan" -> _state.update { it.copy(kbdScanning = false) }
            "kbd_connect" -> _state.update {
                it.copy(keyboard = it.keyboard.copy(phase = KeyboardPhase.Disconnected, connected = false))
            }
            "host_scan" -> _state.update { it.copy(hostScanning = false) }
            "text_input", "text_stop" -> {
                textQueue.clear()
                textCurrentChunkLen = 0
                _state.update {
                    it.copy(
                        textSend = it.textSend.copy(
                            phase = TextPhase.Error,
                            queuedChunks = 0,
                            reason = "link",
                            message = "BLE 链路未就绪",
                        ),
                    )
                }
            }
            "host_pair" -> _pairState.value = PairUiState(busy = false, error = "BLE 链路未就绪")
            "host_connect", "host_disconnect", "use" -> {
                val idx = args["index"] as? Int
                if (idx != null) updateHost(idx) { it.copy(op = null) }
                if (pendingUseIndex == idx) pendingUseIndex = null
            }
            "factory_reset" -> awaitingFactoryReset = false
            else -> Unit
        }
    }

    private fun onCommandTimeout(cmd: String, args: Map<String, Any?>) {
        when (cmd) {
            "wifi_scan" -> _state.update { it.copy(wifiScanning = false, wifiScanDone = true) }
            "wifi_connect" -> _state.update {
                it.copy(
                    wifi = it.wifi.copy(
                        connected = false,
                        phase = WifiPhase.Failed,
                        errorCode = "timeout",
                        errorMessage = wifiErrorText("timeout"),
                    ),
                )
            }
            "kbd_scan" -> _state.update { it.copy(kbdScanning = false, kbdScanDone = true) }
            "kbd_connect" -> _state.update {
                it.copy(
                    keyboard = it.keyboard.copy(
                        connected = false,
                        phase = KeyboardPhase.Failed,
                        errorCode = "timeout",
                        errorMessage = kbdErrorText("timeout"),
                    ),
                )
            }
            "host_scan" -> _state.update { it.copy(hostScanning = false, hostScanDone = true) }
            "text_input", "text_stop" -> {
                textQueue.clear()
                textCurrentChunkLen = 0
                _state.update {
                    it.copy(
                        textSend = it.textSend.copy(
                            phase = TextPhase.Error,
                            queuedChunks = 0,
                            reason = "timeout",
                            message = "输入命令超时",
                        ),
                    )
                }
            }
            "host_pair" -> _pairState.value = PairUiState(busy = false, error = "配对命令超时，请重试")
            "host_connect", "host_disconnect", "use" -> {
                val idx = args["index"] as? Int
                if (idx != null) updateHost(idx) { it.copy(op = null) }
                if (pendingUseIndex == idx) pendingUseIndex = null
            }
            else -> Unit
        }
        toast("命令超时：$cmd")
    }

    // ---------------------------------------------------------------- events

    private fun onEvent(event: String, data: JSONObject) {
        when (event) {
            "state" -> applySnapshot(data)

            "ota_status" -> handleOtaStatus(data)

            "wifi_scan_started" -> _state.update {
                it.copy(wifiScanning = true, wifiScanDone = false, wifiNetworks = emptyList())
            }
            "wifi_scan_item" -> {
                val net = StateCodec.parseWifiNetwork(data) ?: return
                _state.update { cur ->
                    val merged = cur.wifiNetworks.filterNot { it.ssid == net.ssid } + net
                    cur.copy(wifiNetworks = merged.sortedByDescending { it.rssi })
                }
            }
            "wifi_scan_done" -> _state.update { it.copy(wifiScanning = false, wifiScanDone = true) }
            "wifi_status" -> handleWifiStatus(data)

            "kbd_scan_started" -> _state.update {
                it.copy(kbdScanning = true, kbdScanDone = false, kbdCandidates = emptyList())
            }
            "kbd_scan_item" -> {
                val c = StateCodec.parseKbdCandidate(data) ?: return
                _state.update { cur ->
                    val merged = cur.kbdCandidates.filterNot { it.address == c.address } + c
                    cur.copy(kbdCandidates = merged.sortedByDescending { it.rssi })
                }
            }
            "kbd_scan_done" -> _state.update { it.copy(kbdScanning = false, kbdScanDone = true) }
            "kbd_status" -> handleKbdStatus(data)
            "text_status" -> handleTextStatus(data)

            "host_scan_started" -> _state.update {
                it.copy(hostScanning = true, hostScanDone = false, discoveredHosts = emptyList())
            }
            "host_scan_item" -> {
                val d = StateCodec.parseDiscoveredHost(data) ?: return
                _state.update { cur ->
                    val merged = cur.discoveredHosts.filterNot { it.host == d.host && it.port == d.port } + d
                    cur.copy(discoveredHosts = merged)
                }
            }
            "host_scan_done" -> _state.update { it.copy(hostScanning = false, hostScanDone = true) }
            "host_status" -> handleHostStatus(data)

            else -> addLog(LogDir.Sys, "未处理事件：$event")
        }
    }

    private fun handleWifiStatus(data: JSONObject) {
        val phase = data.stringOrNull("phase")
        when (phase) {
            "connecting" -> _state.update { cur ->
                cur.copy(
                    wifi = cur.wifi.copy(
                        phase = WifiPhase.Connecting,
                        ssid = data.stringOrNull("ssid") ?: cur.wifi.ssid,
                        errorCode = null,
                        errorMessage = null,
                    ),
                )
            }
            "obtaining_ip" -> _state.update { cur ->
                cur.copy(
                    wifi = cur.wifi.copy(
                        phase = WifiPhase.ObtainingIp,
                        ssid = data.stringOrNull("ssid") ?: cur.wifi.ssid,
                    ),
                )
            }
            "connected" -> {
                var ip: String? = null
                _state.update { cur ->
                    ip = data.stringOrNull("ip") ?: cur.wifi.ip
                    cur.copy(
                        wifi = cur.wifi.copy(
                            provisioned = true,
                            connected = true,
                            ssid = data.stringOrNull("ssid") ?: cur.wifi.ssid,
                            ip = ip,
                            rssi = data.intOrNull("rssi") ?: cur.wifi.rssi,
                            phase = WifiPhase.Connected,
                            errorCode = null,
                            errorMessage = null,
                        ),
                        device = cur.device.copy(ip = ip ?: cur.device.ip),
                    )
                }
                toast("配网成功，设备 IP：${ip ?: "已获取"}")
            }
            "failed" -> {
                val code = data.stringOrNull("reason") ?: data.stringOrNull("error")
                val msg = data.stringOrNull("message") ?: wifiErrorText(code)
                _state.update { cur ->
                    cur.copy(
                        wifi = cur.wifi.copy(
                            connected = false,
                            phase = WifiPhase.Failed,
                            errorCode = code,
                            errorMessage = msg,
                        ),
                    )
                }
            }
            "unprovisioned" -> _state.update { it.copy(wifi = WifiInfo(), device = it.device.copy(ip = null)) }
        }
    }

    private fun handleKbdStatus(data: JSONObject) {
        when (data.stringOrNull("phase")) {
            "connecting" -> _state.update { cur ->
                cur.copy(
                    keyboard = cur.keyboard.copy(
                        connected = false,
                        phase = KeyboardPhase.Connecting,
                        name = data.stringOrNull("name") ?: cur.keyboard.name,
                        address = data.stringOrNull("address") ?: cur.keyboard.address,
                        errorCode = null,
                        errorMessage = null,
                    ),
                )
            }
            "connected" -> {
                var name = "BLE 键盘"
                _state.update { cur ->
                    name = data.stringOrNull("name") ?: cur.keyboard.name ?: "BLE 键盘"
                    cur.copy(
                        keyboard = KeyboardInfo(
                            connected = true,
                            name = name,
                            address = data.stringOrNull("address") ?: cur.keyboard.address,
                            rssi = data.intOrNull("rssi") ?: cur.keyboard.rssi,
                            battery = data.intOrNull("battery") ?: cur.keyboard.battery,
                            phase = KeyboardPhase.Connected,
                        ),
                    )
                }
                toast("键盘已连接：$name")
            }
            "failed" -> {
                val code = data.stringOrNull("reason") ?: data.stringOrNull("error")
                val msg = data.stringOrNull("message") ?: kbdErrorText(code)
                _state.update { cur ->
                    cur.copy(
                        keyboard = cur.keyboard.copy(
                            connected = false,
                            phase = KeyboardPhase.Failed,
                            errorCode = code,
                            errorMessage = msg,
                        ),
                    )
                }
            }
            "disconnected" -> _state.update { it.copy(keyboard = KeyboardInfo()) }
        }
    }

    private fun handleTextStatus(data: JSONObject) {
        val phase = TextPhase.fromWire(data.stringOrNull("phase"))
        val chunkSent = data.intOrNull("sent") ?: 0
        val chunkTotal = data.intOrNull("total") ?: 0
        val reason = data.stringOrNull("reason")
        val total = textTotalChars.coerceAtLeast(textBaseSent + chunkTotal)
        val sent = (textBaseSent + chunkSent).coerceAtMost(total)
        when (phase) {
            TextPhase.Typing -> _state.update {
                it.copy(
                    textSend = TextSendState(
                        phase = TextPhase.Typing,
                        sent = sent,
                        total = total,
                        remaining = (total - sent).coerceAtLeast(0),
                        queuedChunks = textQueue.size,
                    ),
                )
            }
            TextPhase.Done -> {
                textBaseSent = (textBaseSent + if (textCurrentChunkLen > 0) textCurrentChunkLen else chunkTotal)
                    .coerceAtMost(total)
                textCurrentChunkLen = 0
                if (textQueue.isNotEmpty()) {
                    _state.update {
                        it.copy(
                            textSend = TextSendState(
                                phase = TextPhase.Typing,
                                sent = textBaseSent,
                                total = total,
                                remaining = (total - textBaseSent).coerceAtLeast(0),
                                queuedChunks = textQueue.size,
                            ),
                        )
                    }
                    sendNextTextChunk()
                } else {
                    _state.update {
                        it.copy(
                            textSend = TextSendState(
                                phase = TextPhase.Done,
                                sent = total,
                                total = total,
                                remaining = 0,
                            ),
                        )
                    }
                    addLog(LogDir.Sys, "text_input 完成（$total 字符）")
                }
            }
            TextPhase.Aborted, TextPhase.Error -> {
                textQueue.clear()
                textCurrentChunkLen = 0
                val msg = when (reason) {
                    "no_host" -> "没有活动在线主机"
                    "send_failed" -> "报告发送失败，已释放按键"
                    "host" -> "主机已切换，输入已停止"
                    "link" -> "控制连接中断，输入已停止"
                    "user" -> "已停止输入"
                    else -> data.stringOrNull("message") ?: "输入已中止"
                }
                _state.update {
                    it.copy(
                        textSend = it.textSend.copy(
                            phase = phase,
                            sent = sent,
                            total = total,
                            remaining = (total - sent).coerceAtLeast(0),
                            queuedChunks = 0,
                            reason = reason,
                            message = msg,
                        ),
                    )
                }
                toast(msg)
            }
            TextPhase.Idle -> Unit
        }
    }

    private fun handleHostStatus(data: JSONObject) {
        val idx = data.intOrNull("index") ?: return
        when (data.stringOrNull("phase")) {
            "connecting" -> updateHost(idx) {
                it.copy(op = HostOp.Connecting, authFailed = false, error = null)
            }
            "connected" -> {
                val rtt = data.intOrNull("rtt_ms")
                updateHost(idx) {
                    it.copy(
                        connected = true,
                        op = null,
                        authFailed = false,
                        error = null,
                        rttMs = rtt ?: it.rttMs,
                    )
                }
                if (pendingUseIndex == idx) {
                    pendingUseIndex = null
                    useHost(idx)
                }
            }
            "auth_failed" -> {
                val msg = data.stringOrNull("message") ?: "认证失败：PSK 已轮换，需重新配对"
                updateHost(idx) {
                    it.copy(
                        connected = false,
                        active = false,
                        op = null,
                        rttMs = null,
                        authFailed = true,
                        error = msg,
                    )
                }
                if (pendingUseIndex == idx) pendingUseIndex = null
                toast(msg)
            }
            "offline" -> updateHost(idx) { it.copy(connected = false, active = false, op = null, rttMs = null) }
            "disconnected" -> updateHost(idx) { it.copy(connected = false, active = false, op = null, rttMs = null) }
            "switching" -> updateHost(idx) { it.copy(op = HostOp.Switching) }
            "switched" -> {
                val rtt = data.intOrNull("rtt_ms")
                var name = data.stringOrNull("name") ?: "主机"
                _state.update { cur ->
                    name = data.stringOrNull("name")
                        ?: cur.hosts.firstOrNull { it.index == idx }?.name
                        ?: "主机"
                    cur.copy(
                        hosts = cur.hosts.map { h ->
                            val target = h.index == idx
                            h.copy(
                                active = target && h.connected,
                                op = null,
                                rttMs = if (target) (rtt ?: h.rttMs) else h.rttMs,
                            )
                        },
                    )
                }
                toast("已切换到 $name")
            }
            "error" -> {
                val msg = data.stringOrNull("message") ?: "主机操作失败"
                updateHost(idx) { it.copy(op = null, error = msg) }
                toast(msg)
            }
        }
    }

    private fun handleOtaStatus(data: JSONObject) {
        val ota = StateCodec.parseOta(data)
        val prev = _state.value.device.ota
        _state.update { it.copy(device = it.device.copy(ota = ota)) }
        if (ota.available && !prev.available) {
            toast("发现新版本 ${ota.targetVersion ?: ""}（${ota.channel ?: "-"}）")
        }
        if (prev.state == OtaPhase.Checking && ota.state == OtaPhase.Idle && !ota.available &&
            ota.errorCode == null
        ) {
            toast("当前已是最新版本")
        }
        if (ota.state != prev.state) {
            when (ota.state) {
                OtaPhase.Success -> toast("升级成功：${ota.currentVersion.ifBlank { "新固件" }} 已通过自检")
                OtaPhase.RolledBack -> toast("升级失败，已自动回滚到 ${ota.currentVersion.ifBlank { "旧固件" }}")
                OtaPhase.Failed -> toast("升级失败：${ota.errorMessage ?: ota.errorCode ?: "未知原因"}")
                OtaPhase.Ready -> toast("镜像校验通过，设备即将重启")
                OtaPhase.SelfTest -> toast("新固件首次启动，正在自检…")
                else -> Unit
            }
        }
    }

    // ---------------------------------------------------------------- OTA actions

    fun otaManifestUrl(): String = prefs.getString("ota_manifest_url", "").orEmpty()

    fun setOtaManifestUrl(url: String) {
        prefs.edit().putString("ota_manifest_url", url.trim()).apply()
    }

    /** Empty URL -> the device uses its own configured manifest (`ota url`). */
    fun checkFirmware(url: String = otaManifestUrl()) {
        setOtaManifestUrl(url)
        val args = if (url.isBlank()) emptyMap() else mapOf("url" to url.trim())
        sendCommand("ota_check", args)
    }

    fun startFirmware(url: String = otaManifestUrl()) {
        setOtaManifestUrl(url)
        val args = if (url.isBlank()) emptyMap() else mapOf("url" to url.trim())
        sendCommand("ota_start", args)
    }

    fun cancelFirmware() {
        sendCommand("ota_cancel")
    }

    private fun applySnapshot(data: JSONObject) {
        val snap = StateCodec.parseSnapshot(data)
        val busyIndices = pending.values.mapNotNull { p ->
            when (p.cmd) {
                "host_connect", "host_disconnect", "host_delete", "use" -> p.args["index"] as? Int
                else -> null
            }
        }.toSet()
        _state.update { cur ->
            val mergedHosts = snap.hosts?.map { h ->
                if (h.index in busyIndices) {
                    h.copy(op = cur.hosts.firstOrNull { it.index == h.index }?.op)
                } else {
                    h
                }
            }
            cur.copy(
                device = snap.device ?: cur.device,
                wifi = snap.wifi ?: cur.wifi,
                keyboard = snap.keyboard ?: cur.keyboard,
                hosts = mergedHosts ?: cur.hosts,
                textInput = snap.textInput ?: cur.textInput,
                lastStateAt = System.currentTimeMillis(),
            )
        }
        if (awaitingFactoryReset) {
            val s = _state.value
            if (snap.wifi != null && !s.wifi.provisioned && s.hosts.isEmpty()) {
                awaitingFactoryReset = false
                _factoryResetDone.tryEmit(Unit)
            }
        }
    }

    private fun updateHost(index: Int, transform: (HostEntry) -> HostEntry) {
        _state.update { cur ->
            cur.copy(hosts = cur.hosts.map { if (it.index == index) transform(it) else it })
        }
    }

    // ---------------------------------------------------------------- Wi-Fi actions

    fun wifiScan() {
        if (_state.value.ble != BleLinkState.Connected) {
            toast("请先连接控制设备")
            return
        }
        _state.update { it.copy(wifiScanning = true, wifiScanDone = false, wifiNetworks = emptyList()) }
        if (sendCommand("wifi_scan") == null) {
            _state.update { it.copy(wifiScanning = false) }
        }
    }

    fun wifiConnect(ssid: String, password: String) {
        if (ssid.isBlank()) {
            toast("请选择 Wi-Fi")
            return
        }
        _state.update {
            it.copy(
                wifi = it.wifi.copy(
                    phase = WifiPhase.Connecting,
                    connected = false,
                    ssid = ssid,
                    errorCode = null,
                    errorMessage = null,
                ),
            )
        }
        if (sendCommand("wifi_connect", mapOf("ssid" to ssid, "password" to password)) == null) {
            _state.update {
                it.copy(
                    wifi = it.wifi.copy(
                        phase = if (it.wifi.provisioned) WifiPhase.Failed else WifiPhase.Unprovisioned,
                        errorCode = "link",
                        errorMessage = "BLE 链路未就绪",
                    ),
                )
            }
        }
    }

    fun wifiForget() {
        if (sendCommand("wifi_forget") != null) toast("已忘记 Wi-Fi 网络")
    }

    // ---------------------------------------------------------------- keyboard actions

    fun kbdScan() {
        if (_state.value.ble != BleLinkState.Connected) {
            toast("请先连接控制设备")
            return
        }
        _state.update {
            it.copy(
                kbdScanning = true,
                kbdScanDone = false,
                kbdCandidates = emptyList(),
                keyboard = if (it.keyboard.phase == KeyboardPhase.Failed) {
                    it.keyboard.copy(phase = KeyboardPhase.Disconnected, errorCode = null, errorMessage = null)
                } else {
                    it.keyboard
                },
            )
        }
        if (sendCommand("kbd_scan") == null) {
            _state.update { it.copy(kbdScanning = false) }
        }
    }

    fun kbdConnect(candidate: KbdCandidate) {
        if (!candidate.isHid) {
            toast("该设备不是 HID 输入设备")
            return
        }
        _state.update {
            it.copy(
                keyboard = it.keyboard.copy(
                    connected = false,
                    phase = KeyboardPhase.Connecting,
                    name = candidate.name,
                    address = candidate.address,
                    rssi = candidate.rssi,
                    errorCode = null,
                    errorMessage = null,
                ),
            )
        }
        val id = sendCommand("kbd_connect", mapOf("address" to candidate.address, "name" to candidate.name))
        if (id == null) {
            _state.update {
                it.copy(keyboard = it.keyboard.copy(phase = KeyboardPhase.Disconnected, connected = false))
            }
        }
    }

    fun kbdDisconnect() {
        sendCommand("kbd_disconnect")?.let { toast("正在断开键盘…") }
    }

    /** Forget the stored keyboard record without starting a new scan. */
    fun kbdForget() {
        _state.update {
            it.copy(
                keyboard = KeyboardInfo(),
                kbdCandidates = emptyList(),
                kbdScanDone = false,
            )
        }
        sendCommand("kbd_forget")?.let { toast("已忘记键盘记录") }
    }

    /** Forget the stored keyboard and immediately scan for a new pairing (BOW rotates its address). */
    fun kbdRepair() {
        if (_state.value.ble != BleLinkState.Connected) {
            toast("请先连接控制设备")
            return
        }
        _state.update {
            it.copy(
                keyboard = KeyboardInfo(),
                kbdScanning = true,
                kbdScanDone = false,
                kbdCandidates = emptyList(),
            )
        }
        sendCommand("kbd_forget")
        sendCommand("kbd_scan")
    }

    // ---------------------------------------------------------------- remote text input

    fun sendText(raw: String, intervalMs: Int = -1) {
        val cur = _state.value
        if (cur.ble != BleLinkState.Connected) {
            toast("请先连接控制设备")
            return
        }
        if (!cur.textInput.supported) {
            toast("当前固件不支持远程文字输入")
            return
        }
        if (cur.activeHost == null) {
            toast("没有活动在线主机，请先连接并切换主机")
            return
        }
        val activeTarget = cur.activeHost ?: return
        if (cur.textSend.active || textQueue.isNotEmpty()) {
            toast("上一段文字仍在输入，请稍候或先停止")
            return
        }
        val normalized = normalizeTextForEsp(raw)
        if (normalized.isEmpty()) {
            toast("请输入要发送的字符")
            return
        }
        val bad = findUnsupportedTextIndex(normalized)
        if (bad != null) {
            toast("第 ${bad + 1} 个字符不支持（仅 BMP 可打印字符、换行/制表/退格）")
            return
        }
        if (!cur.textInput.unicode && hasNonAsciiText(normalized)) {
            toast("当前固件不支持中文/Unicode（需要新版 ESP 固件和 Windows 目标端）")
            return
        }
        val min = cur.textInput.minIntervalMs.coerceIn(1, 100)
        val max = cur.textInput.maxIntervalMs.coerceIn(min, 1000)
        textIntervalMs = (if (intervalMs > 0) intervalMs else cur.textInput.defaultIntervalMs)
            .coerceIn(min, max)
        val chunks = splitTextChunks(normalized, cur.textInput.maxChars)
        if (chunks.isEmpty()) return
        textQueue.clear()
        textQueue.addAll(chunks)
        textTotalChars = normalized.codePointCount(0, normalized.length)
        textBaseSent = 0
        textCurrentChunkLen = 0
        _state.update {
            it.copy(
                textSend = TextSendState(
                    phase = TextPhase.Typing,
                    total = textTotalChars,
                    queuedChunks = textQueue.size,
                    targetIndex = activeTarget.index,
                    targetName = activeTarget.name,
                ),
            )
        }
        addLog(LogDir.Sys, "text_input 排队 ${textTotalChars} 字符 / ${chunks.size} 块")
        sendNextTextChunk()
    }

    private fun sendNextTextChunk() {
        if (textQueue.isEmpty()) {
            _state.update {
                it.copy(
                    textSend = it.textSend.copy(
                        phase = TextPhase.Done,
                        sent = textTotalChars,
                        remaining = 0,
                        queuedChunks = 0,
                    ),
                )
            }
            return
        }
        val chunk = textQueue.removeFirst()
        textCurrentChunkLen = chunk.codePointCount(0, chunk.length)
        val id = sendCommand(
            "text_input",
            mapOf("text" to chunk, "interval_ms" to textIntervalMs),
        )
        if (id == null) {
            textQueue.clear()
            textCurrentChunkLen = 0
            _state.update {
                it.copy(
                    textSend = it.textSend.copy(
                        phase = TextPhase.Error,
                        reason = "link",
                        queuedChunks = 0,
                        message = "发送失败：BLE 链路未就绪",
                    ),
                )
            }
            return
        }
        _state.update { it.copy(textSend = it.textSend.copy(queuedChunks = textQueue.size)) }
    }

    fun stopText() {
        textQueue.clear()
        textCurrentChunkLen = 0
        val sent = _state.value.textSend.sent
        val total = _state.value.textSend.total
        sendCommand("text_stop")
        _state.update {
            it.copy(
                textSend = it.textSend.copy(
                    phase = TextPhase.Aborted,
                    reason = "user",
                    sent = sent,
                    total = total,
                    remaining = (total - sent).coerceAtLeast(0),
                    queuedChunks = 0,
                    message = "已停止输入",
                ),
            )
        }
        addLog(LogDir.Sys, "text_stop")
    }

    // ---------------------------------------------------------------- host actions

    fun hostScan() {
        if (_state.value.ble != BleLinkState.Connected) {
            toast("请先连接控制设备")
            return
        }
        if (!_state.value.wifi.connected) {
            toast("请先完成 Wi-Fi 配网")
            return
        }
        _state.update { it.copy(hostScanning = true, hostScanDone = false, discoveredHosts = emptyList()) }
        if (sendCommand("host_scan") == null) {
            _state.update { it.copy(hostScanning = false) }
        }
    }

    fun hostPair(
        host: String,
        port: Int,
        psk: String,
        name: String?,
        bus: String,
        enc: Boolean,
        autoConnect: Boolean,
    ) {
        if (_state.value.ble != BleLinkState.Connected) {
            toast("请先连接控制设备")
            return
        }
        val cleanHost = host.trim()
        val cleanPsk = HostUri.normalizePsk(psk)
        if (cleanHost.isEmpty()) {
            _pairState.value = PairUiState(busy = false, error = "主机地址不能为空")
            return
        }
        if (port !in 1..65535) {
            _pairState.value = PairUiState(busy = false, error = "端口必须是 1–65535")
            return
        }
        if (!HostUri.isValidPsk(cleanPsk)) {
            _pairState.value = PairUiState(busy = false, error = "PSK 必须为 64 位十六进制")
            return
        }
        _pairState.value = PairUiState(busy = true)
        val wireArgs = mapOf(
            "host" to cleanHost,
            "port" to port,
            "psk" to cleanPsk,
            "name" to (name?.trim()?.takeIf { it.isNotEmpty() } ?: cleanHost),
            "bus" to bus,
            "enc" to enc,
        )
        val id = sendCommand("host_pair", wireArgs, local = mapOf("autoConnect" to autoConnect))
        if (id == null) _pairState.value = PairUiState(busy = false, error = "BLE 链路未就绪")
    }

    /** Called by the pairing sheet after PairDone has been handled. */
    fun consumePairDone() {
        _pairState.value = PairUiState()
    }

    fun resetPairState() {
        _pairState.value = PairUiState()
    }

    fun hostConnect(index: Int) {
        updateHost(index) { it.copy(op = HostOp.Connecting, authFailed = false, error = null) }
        if (sendCommand("host_connect", mapOf("index" to index)) == null) {
            updateHost(index) { it.copy(op = null) }
            if (pendingUseIndex == index) pendingUseIndex = null
        }
    }

    fun hostDisconnect(index: Int) {
        updateHost(index) { it.copy(op = HostOp.Disconnecting) }
        if (sendCommand("host_disconnect", mapOf("index" to index)) == null) {
            updateHost(index) { it.copy(op = null) }
        }
    }

    fun hostDelete(index: Int) {
        sendCommand("host_delete", mapOf("index" to index))
    }

    fun useHost(index: Int) {
        val host = _state.value.hosts.firstOrNull { it.index == index } ?: return
        if (!host.paired) return
        if (host.authFailed) {
            _state.update { it.copy(offlinePrompt = OfflinePrompt(index, host.name, true)) }
            return
        }
        if (!host.connected) {
            _state.update { it.copy(offlinePrompt = OfflinePrompt(index, host.name, false)) }
            return
        }
        if (host.active) {
            toast("${host.name} 已经是当前活动主机")
            return
        }
        if (_state.value.textSend.active || textQueue.isNotEmpty()) {
            textQueue.clear()
            textCurrentChunkLen = 0
            _state.update {
                it.copy(
                    textSend = it.textSend.copy(
                        phase = TextPhase.Aborted,
                        reason = "host",
                        queuedChunks = 0,
                        message = "主机切换，输入已停止",
                    ),
                )
            }
        }
        updateHost(index) { it.copy(op = HostOp.Switching) }
        if (sendCommand("use", mapOf("index" to index)) == null) {
            updateHost(index) { it.copy(op = null) }
        }
    }

    /** Swaps two host slots (index order drives the panel, edge and zone switching). */
    fun swapHosts(from: Int, to: Int) {
        if (from == to) return
        if (sendCommand("host_swap", mapOf("from" to from, "to" to to)) == null) return
    }

    fun dismissOfflinePrompt() {
        _state.update { it.copy(offlinePrompt = null) }
    }

    fun connectAndUse(index: Int) {
        _state.update { it.copy(offlinePrompt = null) }
        pendingUseIndex = index
        hostConnect(index)
    }

    // ---------------------------------------------------------------- maintenance

    fun rebootDevice() {
        if (sendCommand("device_reboot") != null) toast("ESP 正在重启…")
    }

    fun factoryReset() {
        awaitingFactoryReset = true
        if (sendCommand("factory_reset") == null) awaitingFactoryReset = false
    }

    fun setMockScenarios(scenarios: MockScenarios) {
        _state.update { it.copy(mockScenarios = scenarios) }
        (transport as? MockEspTransport)?.scenarios?.value = scenarios
    }

    fun simulateBleDrop() {
        val mock = transport as? MockEspTransport
        if (mock == null || _state.value.ble != BleLinkState.Connected) {
            toast("仅演示模式且已连接时可用")
            return
        }
        mock.simulateLinkDrop(4)
        toast("已模拟 BLE 断线，4 秒后自动重连")
    }

    override fun onCleared() {
        transportJobs.forEach { it.cancel() }
        transportJobs.clear()
        transport?.dispose()
        transport = null
        super.onCleared()
    }
}
