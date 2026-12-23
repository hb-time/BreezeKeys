package com.codingme.wifihid.control.model

/**
 * Quick-switch panel model.
 *
 * The panel is a landscape "control desk" for the paired host table:
 *
 *  - [QuickSwitchMode.Slide] shows one machine per page; swipe left/right and
 *    tap "switch here" to make it the active target.
 *  - [QuickSwitchMode.Row] lays every machine out left-to-right in table order,
 *    which is the spatial model the future "mouse at the screen edge -> switch
 *    to the neighbour" feature will use.
 *
 * Everything here is pure Kotlin so it can be unit-tested on the JVM (the UI
 * only supplies the list of hosts from [com.codingme.wifihid.control.model.DeviceState]).
 */
enum class QuickSwitchMode(val wire: String, val label: String, val hint: String) {
    Slide("slide", "单屏滑动", "左右滑动查看每一台机器"),
    Row("row", "左右布局", "全部机器按左右顺序并排"),
    ;

    companion object {
        fun fromWire(value: String?): QuickSwitchMode =
            entries.firstOrNull { it.wire == value } ?: Slide
    }
}

/** SharedPreferences location for the panel preferences (kept tiny and testable). */
object QuickSwitchStore {
    const val FILE = "quick_switch"
    const val KEY_MODE = "mode"
}

/** Paired hosts in table order: index ascending, no discovered-only entries. */
fun quickSwitchHosts(hosts: List<HostEntry>): List<HostEntry> =
    hosts.filter { it.paired }.sortedBy { it.index }

/** Page/position to open on: the active host, or the first slot. */
fun quickSwitchInitialPage(hosts: List<HostEntry>): Int {
    val i = hosts.indexOfFirst { it.active && it.connected }
    return if (i >= 0) i else 0
}

/**
 * Left/right neighbour of [currentIndex] in the visual layout.
 *
 * The current implementation is a straight table-order row. Edge snapping will
 * later ask for direction (left/right/up/down) and per-host positions; keeping
 * the neighbour calculation here means the panel and the future edge gesture
 * share one definition of "adjacent".
 */
fun quickSwitchNeighbor(
    hosts: List<HostEntry>,
    currentIndex: Int,
    step: Int,
): HostEntry? {
    if (hosts.isEmpty() || step == 0) return null
    val from = hosts.indexOfFirst { it.index == currentIndex }
    if (from < 0) return null
    val to = (from + step).coerceIn(0, hosts.lastIndex)
    return if (to == from) null else hosts[to]
}

/** Short "01"-style slot label for the landscape cards. */
fun quickSwitchSlotLabel(position: Int): String = (position + 1).toString().padStart(2, '0')
