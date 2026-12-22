package com.codingme.wifihid.model

/**
 * Immutable snapshot of the native uhid_server_status (see native/include/uhidbridge/status.h).
 * Produced by the UserService process and transported as a LongArray over AIDL getStatus().
 */
data class BridgeStatus(
    val state: Int = STATE_STOPPED,
    val port: Int = 0,
    val bus: Int = BUS_VIRTUAL,
    val clientConnected: Boolean = false,
    val keyboardEnabled: Boolean = false,
    val mouseEnabled: Boolean = false,
    val activeConfig: Int = 0,
    val keyboardLed: Int = 0,
    val lastErrorCode: Int = 0,
    val totalConnections: Long = 0,
    val authOk: Long = 0,
    val authFail: Long = 0,
    val authTimeouts: Long = 0,
    val protocolErrors: Long = 0,
    val heartbeatTimeouts: Long = 0,
    val takeovers: Long = 0,
    val disconnects: Long = 0,
    val deviceErrors: Long = 0,
    val keyboardReports: Long = 0,
    val mouseReports: Long = 0,
    val droppedReports: Long = 0,
    val keyboardLedEvents: Long = 0,
) {
    val isRunning: Boolean get() = state == STATE_RUNNING

    val ledText: String
        get() {
            if (keyboardLed == 0) return "无"
            val names = mutableListOf<String>()
            if (keyboardLed and 0x01 != 0) names += "Num"
            if (keyboardLed and 0x02 != 0) names += "Caps"
            if (keyboardLed and 0x04 != 0) names += "Scroll"
            if (keyboardLed and 0x08 != 0) names += "Compose"
            if (keyboardLed and 0x10 != 0) names += "Kana"
            return names.joinToString(" ")
        }

    companion object {
        const val STATE_STOPPED = 0
        const val STATE_RUNNING = 1
        const val STATE_STOPPING = 2

        const val BUS_USB = 0x03
        const val BUS_VIRTUAL = 0x06

        const val CONFIG_KEYBOARD = 0x01
        const val CONFIG_MOUSE = 0x02

        /** Must match STATUS_FIELD_COUNT in native/jni/uhid_service_jni.c. */
        const val FIELD_COUNT = 22

        fun fromNative(values: LongArray?): BridgeStatus {
            if (values == null || values.size < FIELD_COUNT) return BridgeStatus()
            return BridgeStatus(
                state = values[0].toInt(),
                port = values[1].toInt() and 0xFFFF,
                bus = values[2].toInt(),
                clientConnected = values[3] != 0L,
                keyboardEnabled = values[4] != 0L,
                mouseEnabled = values[5] != 0L,
                activeConfig = values[6].toInt(),
                keyboardLed = values[7].toInt() and 0x1F,
                lastErrorCode = values[8].toInt(),
                totalConnections = values[9],
                authOk = values[10],
                authFail = values[11],
                authTimeouts = values[12],
                protocolErrors = values[13],
                heartbeatTimeouts = values[14],
                takeovers = values[15],
                disconnects = values[16],
                deviceErrors = values[17],
                keyboardReports = values[18],
                mouseReports = values[19],
                droppedReports = values[20],
                keyboardLedEvents = values[21],
            )
        }

        fun errorName(code: Int): String = when (code) {
            0 -> "无错误"
            1 -> "参数无效"
            2 -> "端口绑定失败"
            3 -> "虚拟 HID 设备创建失败"
            4 -> "随机数生成失败"
            5 -> "内部错误"
            else -> "未知错误 ($code)"
        }

        fun busName(bus: Int): String = when (bus) {
            BUS_USB -> "BUS_USB (0x03)"
            BUS_VIRTUAL -> "BUS_VIRTUAL (0x06)"
            else -> "0x%02X".format(bus)
        }
    }
}
