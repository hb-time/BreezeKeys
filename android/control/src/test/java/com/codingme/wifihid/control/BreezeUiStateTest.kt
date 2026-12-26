package com.codingme.wifihid.control

import com.codingme.wifihid.control.model.AvailabilitySeverity
import com.codingme.wifihid.control.model.BleLinkState
import com.codingme.wifihid.control.model.BreezeUiState
import com.codingme.wifihid.control.model.DataFreshness
import com.codingme.wifihid.control.model.DataSourceMode
import com.codingme.wifihid.control.model.DeviceInfo
import com.codingme.wifihid.control.model.DeviceState
import com.codingme.wifihid.control.model.HostEntry
import com.codingme.wifihid.control.model.HomeDisplayMode
import com.codingme.wifihid.control.model.KeyboardInfo
import com.codingme.wifihid.control.model.NetworkState
import com.codingme.wifihid.control.model.RemoteTextSessionState
import com.codingme.wifihid.control.model.TargetConnectionState
import com.codingme.wifihid.control.model.TextInputInfo
import com.codingme.wifihid.control.model.TextPhase
import com.codingme.wifihid.control.model.TextSendState
import com.codingme.wifihid.control.model.WifiInfo
import com.codingme.wifihid.control.model.WifiPhase
import com.codingme.wifihid.control.model.toBreezeUiState
import com.codingme.wifihid.control.model.validateSimulatorState
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class BreezeUiStateTest {
    private fun readyState() = DeviceState(
        ble = BleLinkState.Connected,
        bleDeviceId = "ctrl-A722",
        bleDeviceName = "wifihid-ctrl",
        device = DeviceInfo(firmware = "0.10.0"),
        wifi = WifiInfo(
            provisioned = true,
            connected = true,
            ssid = "Lipoop-2.4",
            ip = "192.168.2.244",
            rssi = -48,
            phase = WifiPhase.Connected,
        ),
        keyboard = KeyboardInfo(
            connected = true,
            name = "B.O.W",
            address = "AA:BB",
        ),
        textInput = TextInputInfo(supported = true, unicode = true),
        hosts = listOf(
            HostEntry(index = 1, name = "MacBook", host = "192.168.2.204", connected = true, active = true, rttMs = 12),
            HostEntry(index = 2, name = "PC", host = "192.168.2.205", connected = false),
            HostEntry(index = 3, name = "Office", host = "192.168.2.206", connected = true),
        ),
        lastStateAt = 1_700_000_000_000,
    )

    @Test
    fun readyStateEnablesPhysicalSwitchAndText() {
        val ui = readyState().toBreezeUiState()
        val av = ui.deriveAvailability()
        assertEquals(HomeDisplayMode.DAILY_CONTROL, av.homeMode)
        assertEquals(AvailabilitySeverity.READY, av.severity)
        assertTrue(av.canUsePhysicalInputNow)
        assertTrue(av.canSwitchTargetNow)
        assertTrue(av.canSendRemoteTextNow)
        assertFalse(av.isStaleReadOnly)
        assertEquals("1", ui.activeHostId)
        assertEquals("3", ui.nextOnlineHostId())
        assertEquals("3", ui.prevOnlineHostId())
    }

    @Test
    fun missingKeyboardKeepsTextButBlocksPhysicalInput() {
        val ui = readyState().copy(keyboard = KeyboardInfo()).toBreezeUiState()
        val av = ui.deriveAvailability()
        assertEquals(AvailabilitySeverity.DEGRADED_WARNING, av.severity)
        assertEquals("已连接目标 · 未连接物理键盘", av.headline)
        assertFalse(av.canUsePhysicalInputNow)
        assertTrue(av.canSwitchTargetNow)
        assertTrue(av.canSendRemoteTextNow)
    }

    @Test
    fun bleDisconnectKeepsLastSnapshotOnlyAsStale() {
        val base = readyState()
        val ui = base.copy(ble = BleLinkState.Disconnected, bleError = "peer closed").toBreezeUiState()
        val av = ui.deriveAvailability()
        assertTrue(ui.freshness is DataFreshness.Stale)
        assertEquals(AvailabilitySeverity.STALE, av.severity)
        assertEquals("控制连接断开 · 最近状态", av.headline)
        assertFalse(av.canSwitchTargetNow)
        assertFalse(av.canUsePhysicalInputNow)
        assertFalse(av.canSendRemoteTextNow)
        assertTrue(av.isStaleReadOnly)
        // The last snapshot is preserved for read-only rendering.
        assertTrue(ui.hosts.any { it.connectionState == TargetConnectionState.ONLINE })
    }

    @Test
    fun wifiFailureStopsSwitchAndText() {
        val base = readyState()
        val ui = base.copy(
            wifi = base.wifi.copy(
                connected = false,
                phase = WifiPhase.Failed,
                errorCode = "auth_failed",
                errorMessage = "密码错误",
            ),
        ).toBreezeUiState()
        val av = ui.deriveAvailability()
        assertTrue(ui.network is NetworkState.Failed)
        assertFalse(av.canSwitchTargetNow)
        assertFalse(av.canUsePhysicalInputNow)
        assertFalse(av.canSendRemoteTextNow)
        assertFalse((ui.network as NetworkState).isProgress())
    }

    @Test
    fun textSessionCarriesTheLockedTarget() {
        val base = readyState()
        val ui = base.copy(
            textSend = TextSendState(
                phase = TextPhase.Typing,
                sent = 2,
                total = 16,
                targetIndex = 1,
                targetName = "MacBook",
            ),
        ).toBreezeUiState()
        val session = ui.input.remoteTextSession as RemoteTextSessionState.Sending
        assertEquals("1", session.lockedTargetId)
        assertEquals("MacBook", session.lockedTargetName)
        assertEquals(2, session.sentChars)
    }

    @Test
    fun simulatorCannotInventOnlineHostsWithoutNetwork() {
        val base = readyState()
        val ui = base.copy(
            wifi = base.wifi.copy(provisioned = false, connected = false, phase = WifiPhase.Unprovisioned),
        ).toBreezeUiState(sourceMode = DataSourceMode.SIMULATOR)
        val result = validateSimulatorState(ui)
        assertTrue(result.isFailure)
    }

    private fun NetworkState.isProgress(): Boolean =
        this is NetworkState.Connecting
}
