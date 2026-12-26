package com.codingme.wifihid.control

import com.codingme.wifihid.control.model.OtaInfo
import com.codingme.wifihid.control.model.OtaPhase
import com.codingme.wifihid.control.model.offlineInProgress
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * The offline-OTA rule is the guardrail against fake progress: once BLE is
 * gone mid-upgrade the cached percent is stale and the UI must say so.
 */
class OfflineOtaTest {
    @Test
    fun connectedUpgradeIsNotOffline() {
        val ota = OtaInfo(state = OtaPhase.Downloading, percent = 42)
        assertFalse(ota.offlineInProgress(connected = true))
    }

    @Test
    fun droppedLinkDuringUpgradeIsOffline() {
        OtaPhase.entries
            .filter { it == OtaPhase.Downloading || it == OtaPhase.Verifying || it == OtaPhase.Ready || it == OtaPhase.Rebooting || it == OtaPhase.SelfTest }
            .forEach { phase ->
                val ota = OtaInfo(state = phase, percent = 42)
                assertTrue("$phase must be offline", ota.offlineInProgress(connected = false))
            }
    }

    @Test
    fun droppedLinkBeforeUpgradeIsNotOffline() {
        listOf(OtaPhase.Idle, OtaPhase.Checking, OtaPhase.Success, OtaPhase.Failed, OtaPhase.RolledBack)
            .forEach { phase ->
                val ota = OtaInfo(state = phase, percent = 42)
                assertFalse("$phase must not be offline OTA", ota.offlineInProgress(connected = false))
            }
    }
}
