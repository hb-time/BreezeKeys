package com.codingme.wifihid.control

import com.codingme.wifihid.control.model.HostEntry
import com.codingme.wifihid.control.model.QuickSwitchMode
import com.codingme.wifihid.control.model.QuickSwitchStore
import com.codingme.wifihid.control.model.quickSwitchHosts
import com.codingme.wifihid.control.model.quickSwitchInitialPage
import com.codingme.wifihid.control.model.quickSwitchNeighbor
import com.codingme.wifihid.control.model.quickSwitchSlotLabel
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class QuickSwitchLayoutTest {
    private fun host(
        index: Int,
        name: String = "host-$index",
        connected: Boolean = true,
        active: Boolean = false,
        paired: Boolean = true,
    ) = HostEntry(
        index = index,
        name = name,
        host = "192.168.2.${200 + index}",
        connected = connected,
        active = active,
        paired = paired,
    )

    @Test
    fun modeParsesWireValueAndFallsBackToSlide() {
        assertEquals(QuickSwitchMode.Slide, QuickSwitchMode.fromWire("slide"))
        assertEquals(QuickSwitchMode.Row, QuickSwitchMode.fromWire("row"))
        assertEquals(QuickSwitchMode.Slide, QuickSwitchMode.fromWire("unknown"))
        assertEquals(QuickSwitchMode.Slide, QuickSwitchMode.fromWire(null))
        assertEquals("quick_switch", QuickSwitchStore.FILE)
        assertEquals("mode", QuickSwitchStore.KEY_MODE)
    }

    @Test
    fun hostsAreFilteredToPairedAndSortedBySlot() {
        val hosts = listOf(
            host(3, paired = false),
            host(1),
            host(0),
            host(2),
        )
        val ordered = quickSwitchHosts(hosts)
        assertEquals(listOf(0, 1, 2), ordered.map { it.index })
        assertEquals(listOf("host-0", "host-1", "host-2"), ordered.map { it.name })
    }

    @Test
    fun initialPagePrefersTheActiveOnlineHost() {
        val hosts = listOf(host(0), host(1, active = true), host(2))
        assertEquals(1, quickSwitchInitialPage(hosts))
        assertEquals(0, quickSwitchInitialPage(listOf(host(0), host(1)))) // no active
        assertEquals(0, quickSwitchInitialPage(emptyList()))
        // An offline host flagged active must not win.
        val offlineActive = listOf(host(0), host(1, active = true, connected = false))
        assertEquals(0, quickSwitchInitialPage(offlineActive))
    }

    @Test
    fun neighboursFollowTheLeftRightLayoutAndClampAtTheEnds() {
        val hosts = listOf(host(0), host(1, active = true), host(2))
        assertEquals(host(2), quickSwitchNeighbor(hosts, 1, 1))
        assertEquals(host(0), quickSwitchNeighbor(hosts, 1, -1))
        assertNull(quickSwitchNeighbor(hosts, 0, -1))       // left edge
        assertNull(quickSwitchNeighbor(hosts, 2, 1))        // right edge
        assertNull(quickSwitchNeighbor(hosts, 1, 0))        // no movement
        assertNull(quickSwitchNeighbor(hosts, 9, 1))        // unknown slot
        assertNull(quickSwitchNeighbor(emptyList(), 0, 1))
    }

    @Test
    fun neighbourIsNullWhenOnlyOneHostIsPresent() {
        val hosts = listOf(host(0, active = true))
        assertNull(quickSwitchNeighbor(hosts, 0, 1))
        assertNull(quickSwitchNeighbor(hosts, 0, -1))
    }

    @Test
    fun neighboursSkipOfflineHosts() {
        val hosts = listOf(
            host(0, active = true),
            host(1, connected = false),
            host(2),
        )
        assertEquals(host(2), quickSwitchNeighbor(hosts, 0, 1))
        assertEquals(host(0, active = true), quickSwitchNeighbor(hosts, 2, -1))
        // No online host further in that direction: stop instead of jumping offline.
        assertNull(quickSwitchNeighbor(listOf(host(0, active = true), host(1, connected = false)), 0, 1))
        assertNull(quickSwitchNeighbor(listOf(host(1, connected = false), host(2, active = true)), 2, -1))
    }

    @Test
    fun slotLabelsAreOneBasedTwoDigits() {
        assertEquals("01", quickSwitchSlotLabel(0))
        assertEquals("02", quickSwitchSlotLabel(1))
        assertEquals("09", quickSwitchSlotLabel(8))
        assertEquals("10", quickSwitchSlotLabel(9))
    }
}
