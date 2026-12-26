package com.codingme.wifihid.control.model

/**
 * BreezeKeys v2 derived UI state (Phase B2).
 *
 * This is a read-only projection over [DeviceState]; it never changes the
 * GATT/UDP/Wire Protocol and does not replace the existing fields. New UI
 * (home/banner) consumes [BreezeUiState]; older screens can keep using
 * [DeviceState] until Phase C migrates them.
 */

enum class DataSourceMode { REAL_DEVICE, SIMULATOR }

sealed interface DataFreshness {
    data object Live : DataFreshness
    data class Stale(val lastConfirmedEpochMs: Long?, val reason: String) : DataFreshness
}

enum class VerificationState { VERIFIED_SUPPORTED, VERIFIED_UNSUPPORTED, UNVERIFIED }

sealed interface ControlLinkState {
    data class PermissionRequired(val missing: List<String> = emptyList(), val permanentlyDenied: Boolean = false) :
        ControlLinkState

    data object BluetoothOff : ControlLinkState
    data class Disconnected(val reason: String? = null) : ControlLinkState
    data object Scanning : ControlLinkState
    data class Connecting(val deviceId: String, val deviceName: String) : ControlLinkState
    data class Connected(
        val deviceId: String,
        val deviceName: String,
        val firmware: String,
        val rssi: Int,
    ) : ControlLinkState

    data class Reconnecting(val deviceId: String, val attempt: Int = 0) : ControlLinkState
}

enum class WifiStage { CONNECTING, AUTH, DHCP }
enum class WifiFailureReason { WRONG_PASSWORD, AP_NOT_FOUND, DHCP_FAILED, TIMEOUT, CANCELLED, INVALID_INPUT, UNKNOWN }

sealed interface NetworkState {
    data object Unconfigured : NetworkState
    data object Scanning : NetworkState
    data class Connecting(val ssid: String, val stage: WifiStage) : NetworkState
    data class Connected(val ssid: String, val ipAddress: String?, val rssi: Int, val usable: Boolean) : NetworkState
    data class Failed(
        val ssid: String,
        val stage: WifiStage,
        val reason: WifiFailureReason,
        val message: String,
        val preservedPasswordDraft: String = "",
    ) : NetworkState
}

sealed interface PhysicalHidState {
    data object Disconnected : PhysicalHidState
    data object Scanning : PhysicalHidState
    data class Connecting(val deviceName: String) : PhysicalHidState
    data class Connected(val deviceName: String, val address: String, val batteryPercent: Int?) : PhysicalHidState
    data class Failed(val reason: String) : PhysicalHidState
}

data class RemoteTextInfo(
    val supported: Boolean,
    val unicode: Boolean,
    val maxChars: Int,
    val maxBytes: Int,
)

sealed interface RemoteTextSessionState {
    data object Idle : RemoteTextSessionState
    data class Sending(
        val lockedTargetId: String,
        val lockedTargetName: String,
        val sentChars: Int,
        val totalChars: Int,
    ) : RemoteTextSessionState

    data class Completed(val targetName: String, val totalChars: Int) : RemoteTextSessionState
    data object Cancelled : RemoteTextSessionState
    data class Aborted(val reason: String) : RemoteTextSessionState
}

data class InputState(
    val physicalHid: PhysicalHidState = PhysicalHidState.Disconnected,
    val remoteText: RemoteTextInfo = RemoteTextInfo(false, false, 0, 0),
    val remoteTextSession: RemoteTextSessionState = RemoteTextSessionState.Idle,
)

enum class DeviceType { WINDOWS, LINUX, ANDROID, MACOS, UNKNOWN }
enum class PairingState { DISCOVERED_UNPAIRED, PAIRING, PAIRED, AUTH_FAILED }
enum class TargetConnectionState { DISCONNECTED, CONNECTING, ONLINE, OFFLINE }

data class HostDiagnostics(
    val ip: String,
    val port: Int,
    val cipher: String?,
    val rttMs: Int?,
    val protocolVersion: String = "v1",
    val unicodeSupport: VerificationState = VerificationState.UNVERIFIED,
)

data class TargetHost(
    val id: String,
    val displayName: String,
    val deviceType: DeviceType = DeviceType.UNKNOWN,
    val pairingState: PairingState,
    val connectionState: TargetConnectionState,
    val orderIndex: Int,
    val authFailureReason: String? = null,
    val diagnostics: HostDiagnostics,
)

sealed interface TargetSwitchState {
    data object Idle : TargetSwitchState
    data class Switching(val fromHostId: String?, val toHostId: String, val toHostName: String) : TargetSwitchState
    data class Failed(val restoredHostId: String?, val attemptedHostName: String, val reason: String) : TargetSwitchState
}

enum class HomeDisplayMode { FIRST_TIME_SETUP, DAILY_CONTROL }
enum class AvailabilitySeverity { READY, DEGRADED_WARNING, STALE, BLOCKED_ERROR }

data class SetupChecklist(
    val controlDeviceReady: Boolean,
    val networkReady: Boolean,
    val inputSourceReady: Boolean,
    val hasPairedHost: Boolean,
) {
    val coreReady: Boolean get() = controlDeviceReady && networkReady && hasPairedHost
}

data class DerivedAvailability(
    val homeMode: HomeDisplayMode,
    val severity: AvailabilitySeverity,
    val headline: String,
    val subline: String,
    val canUsePhysicalInputNow: Boolean,
    val canSwitchTargetNow: Boolean,
    val canSendRemoteTextNow: Boolean,
    val isStaleReadOnly: Boolean,
    val setupChecklist: SetupChecklist,
)

data class BreezeUiState(
    val sourceMode: DataSourceMode = DataSourceMode.REAL_DEVICE,
    val freshness: DataFreshness = DataFreshness.Live,
    val controlLink: ControlLinkState = ControlLinkState.Disconnected(),
    val network: NetworkState = NetworkState.Unconfigured,
    val input: InputState = InputState(),
    val hosts: List<TargetHost> = emptyList(),
    val activeHostId: String? = null,
    val switchState: TargetSwitchState = TargetSwitchState.Idle,
) {
    val pairedHosts: List<TargetHost>
        get() = hosts
            .filter { it.pairingState == PairingState.PAIRED || it.pairingState == PairingState.AUTH_FAILED }
            .sortedBy { it.orderIndex }

    val onlinePairedHosts: List<TargetHost>
        get() = pairedHosts.filter {
            it.pairingState == PairingState.PAIRED && it.connectionState == TargetConnectionState.ONLINE
        }

    val activeHost: TargetHost? get() = pairedHosts.firstOrNull { it.id == activeHostId }

    fun nextOnlineHostId(): String? {
        val online = onlinePairedHosts
        if (online.size <= 1) return null
        val idx = online.indexOfFirst { it.id == activeHostId }
        return if (idx < 0) online.first().id else online[(idx + 1) % online.size].id
    }

    fun prevOnlineHostId(): String? {
        val online = onlinePairedHosts
        if (online.size <= 1) return null
        val idx = online.indexOfFirst { it.id == activeHostId }
        return if (idx < 0) online.last().id else online[(idx - 1 + online.size) % online.size].id
    }

    fun deriveAvailability(): DerivedAvailability {
        val bleConnected = controlLink is ControlLinkState.Connected
        val stale = freshness is DataFreshness.Stale
        val net = network as? NetworkState.Connected
        val netUsable = net?.usable == true
        val kbdConnected = input.physicalHid is PhysicalHidState.Connected
        val activeOnline = activeHost?.let {
            it.pairingState == PairingState.PAIRED && it.connectionState == TargetConnectionState.ONLINE
        } == true

        val checklist = SetupChecklist(
            controlDeviceReady = bleConnected || stale,
            networkReady = netUsable,
            inputSourceReady = kbdConnected,
            hasPairedHost = pairedHosts.isNotEmpty(),
        )
        val homeMode = if (!checklist.coreReady) HomeDisplayMode.FIRST_TIME_SETUP else HomeDisplayMode.DAILY_CONTROL

        val canSwitch = bleConnected && !stale && netUsable && onlinePairedHosts.isNotEmpty()
        val canPhysical = bleConnected && !stale && netUsable && kbdConnected && activeOnline
        val canText = bleConnected && !stale && netUsable && activeOnline &&
            input.remoteText.supported

        val (severity, headline, subline) = when {
            stale -> Triple(
                AvailabilitySeverity.STALE,
                "控制连接断开 · 最近状态",
                "管理链路中断不代表键鼠转发已停止；重连后同步实时状态",
            )
            controlLink is ControlLinkState.PermissionRequired -> Triple(
                AvailabilitySeverity.BLOCKED_ERROR,
                "需要蓝牙权限以控制设备",
                "请重新授权蓝牙扫描与连接权限，或在系统设置中开启",
            )
            !bleConnected -> Triple(
                AvailabilitySeverity.BLOCKED_ERROR,
                "未连接控制设备",
                "连接 ESP32 控制端后即可管理网络与切换目标",
            )
            !netUsable -> Triple(
                AvailabilitySeverity.DEGRADED_WARNING,
                "ESP 网络不可用",
                "请配置 2.4G Wi-Fi 以连接局域网目标主机",
            )
            activeHost == null -> Triple(
                AvailabilitySeverity.DEGRADED_WARNING,
                "尚未选择活动目标",
                if (onlinePairedHosts.isNotEmpty()) "点击下方在线主机即可切换输入目标"
                else "暂无在线主机，请检查目标端或点击重连",
            )
            !activeOnline -> Triple(
                AvailabilitySeverity.DEGRADED_WARNING,
                "当前目标 ${activeHost!!.displayName} 离线",
                "请重连该设备，或一键切换至其他在线主机",
            )
            !kbdConnected -> Triple(
                AvailabilitySeverity.DEGRADED_WARNING,
                "已连接目标 · 未连接物理键盘",
                "可前往「输入」连接键盘，或直接使用远程文字输入",
            )
            else -> Triple(
                AvailabilitySeverity.READY,
                "键鼠输入已就绪",
                "当前输入正实时发送至 ${activeHost!!.displayName}",
            )
        }

        return DerivedAvailability(
            homeMode = homeMode,
            severity = severity,
            headline = headline,
            subline = subline,
            canUsePhysicalInputNow = canPhysical,
            canSwitchTargetNow = canSwitch,
            canSendRemoteTextNow = canText,
            isStaleReadOnly = stale,
            setupChecklist = checklist,
        )
    }
}

/** Maps the existing protocol-derived state into the v2 model (read-only). */
fun DeviceState.toBreezeUiState(
    sourceMode: DataSourceMode = if (mockMode) DataSourceMode.SIMULATOR else DataSourceMode.REAL_DEVICE,
): BreezeUiState {
    val link = when {
        bleScanning -> ControlLinkState.Scanning
        ble == BleLinkState.Connected -> ControlLinkState.Connected(
            deviceId = bleDeviceId ?: "",
            deviceName = bleDeviceName ?: "wifihid-ctrl",
            firmware = device.firmware,
            rssi = 0,
        )
        ble == BleLinkState.Connecting -> ControlLinkState.Connecting(bleDeviceId ?: "", bleDeviceName ?: "")
        ble == BleLinkState.Reconnecting -> ControlLinkState.Reconnecting(bleDeviceId ?: "")
        ble == BleLinkState.Failed -> ControlLinkState.Disconnected(bleError)
        else -> ControlLinkState.Disconnected(bleError)
    }
    val freshness = if (link is ControlLinkState.Connected) {
        DataFreshness.Live
    } else if (lastStateAt != null) {
        DataFreshness.Stale(lastStateAt, "BLE 管理链路断开")
    } else {
        DataFreshness.Live
    }

    val net = when {
        wifiScanning -> NetworkState.Scanning
        !wifi.provisioned -> NetworkState.Unconfigured
        wifi.phase == WifiPhase.Connecting -> NetworkState.Connecting(
            wifi.ssid ?: "",
            WifiStage.CONNECTING,
        )
        wifi.phase == WifiPhase.ObtainingIp -> NetworkState.Connecting(
            wifi.ssid ?: "",
            WifiStage.DHCP,
        )
        wifi.phase == WifiPhase.Failed -> NetworkState.Failed(
            wifi.ssid ?: "",
            WifiStage.AUTH,
            WifiFailureReason.UNKNOWN,
            wifi.errorMessage ?: "网络连接失败",
        )
        wifi.connected -> NetworkState.Connected(wifi.ssid ?: "", wifi.ip, wifi.rssi ?: 0, true)
        else -> NetworkState.Unconfigured
    }

    val hid = when {
        kbdScanning -> PhysicalHidState.Scanning
        keyboard.connected -> PhysicalHidState.Connected(
            keyboard.name ?: "BLE 键盘",
            keyboard.address ?: "",
            keyboard.battery,
        )
        keyboard.phase == KeyboardPhase.Connecting -> PhysicalHidState.Connecting(keyboard.name ?: "")
        keyboard.phase == KeyboardPhase.Failed -> PhysicalHidState.Failed(
            keyboard.errorMessage ?: "键盘连接失败",
        )
        else -> PhysicalHidState.Disconnected
    }

    val textSession = when (textSend.phase) {
        TextPhase.Typing -> RemoteTextSessionState.Sending(
            lockedTargetId = textSend.targetIndex?.toString() ?: "",
            lockedTargetName = textSend.targetName ?: "",
            sentChars = textSend.sent,
            totalChars = textSend.total,
        )
        TextPhase.Done -> RemoteTextSessionState.Completed(textSend.targetName ?: "", textSend.total)
        TextPhase.Aborted -> RemoteTextSessionState.Aborted(textSend.message ?: "已停止")
        TextPhase.Error -> RemoteTextSessionState.Aborted(textSend.message ?: "发送失败")
        TextPhase.Idle -> RemoteTextSessionState.Idle
    }

    val targets = hosts.map { h ->
        TargetHost(
            id = h.index.toString(),
            displayName = h.name.ifBlank { h.host },
            deviceType = DeviceType.UNKNOWN,
            pairingState = when {
                h.authFailed -> PairingState.AUTH_FAILED
                h.paired -> PairingState.PAIRED
                else -> PairingState.DISCOVERED_UNPAIRED
            },
            connectionState = when {
                h.connected -> TargetConnectionState.ONLINE
                h.op == HostOp.Connecting -> TargetConnectionState.CONNECTING
                else -> TargetConnectionState.OFFLINE
            },
            orderIndex = h.index,
            authFailureReason = if (h.authFailed) h.error else null,
            diagnostics = HostDiagnostics(
                ip = h.host,
                port = h.port,
                cipher = if (h.enc) "ChaCha20-Poly1305" else "plaintext v1",
                rttMs = h.rttMs,
            ),
        )
    }

    val active = activeHost?.index?.toString()
    val switching = hosts.firstOrNull { it.op == HostOp.Switching }
    val switch = if (switching != null) {
        TargetSwitchState.Switching(
            fromHostId = active,
            toHostId = switching.index.toString(),
            toHostName = switching.name,
        )
    } else {
        TargetSwitchState.Idle
    }

    return BreezeUiState(
        sourceMode = sourceMode,
        freshness = freshness,
        controlLink = link,
        network = net,
        input = InputState(
            physicalHid = hid,
            remoteText = RemoteTextInfo(
                supported = textInput.supported,
                unicode = textInput.unicode,
                maxChars = textInput.maxChars,
                maxBytes = textInput.maxBytes,
            ),
            remoteTextSession = textSession,
        ),
        hosts = targets,
        activeHostId = active,
        switchState = switch,
    )
}

/** Simulator must not invent live online hosts without a usable network. */
fun validateSimulatorState(state: BreezeUiState): Result<Unit> {
    if (state.sourceMode != DataSourceMode.SIMULATOR) return Result.success(Unit)
    val usable = (state.network as? NetworkState.Connected)?.usable == true
    val liveOnline = state.freshness is DataFreshness.Live &&
        state.hosts.any { it.connectionState == TargetConnectionState.ONLINE }
    if (!usable && liveOnline) {
        return Result.failure(
            IllegalArgumentException("非法模拟器状态：ESP 未联网时不允许存在实时在线主机"),
        )
    }
    return Result.success(Unit)
}
