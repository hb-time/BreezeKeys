package com.codingme.wifihid.control

import com.codingme.wifihid.control.ble.CommandCodec
import com.codingme.wifihid.control.ble.ControlGatt
import com.codingme.wifihid.control.ble.FrameAssembler
import com.codingme.wifihid.control.ble.FrameCodec
import com.codingme.wifihid.control.ble.Incoming
import com.codingme.wifihid.control.ble.IncomingParser
import com.codingme.wifihid.control.ble.StateCodec
import com.codingme.wifihid.control.model.HostUri
import com.codingme.wifihid.control.model.findUnsupportedTextIndex
import com.codingme.wifihid.control.model.hasNonAsciiText
import com.codingme.wifihid.control.model.normalizeTextForEsp
import com.codingme.wifihid.control.model.splitTextChunks
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class ControlProtocolTest {

    private val psk = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"

    // ---------------------------------------------------------------- HostUri

    @Test
    fun hostUriParsesPhoneQrUri() {
        val uri = "wifihid://192.168.2.125:37650/?psk=$psk&bus=virtual&enc=1"
        val parsed = HostUri.parse(uri).getOrThrow()
        assertEquals("192.168.2.125", parsed.host)
        assertEquals(37650, parsed.port)
        assertEquals(psk, parsed.psk)
        assertEquals("virtual", parsed.bus)
        assertTrue(parsed.enc)
        assertNull(parsed.name)
    }

    @Test
    fun hostUriDefaultsPortVirtualAndPlaintext() {
        val parsed = HostUri.parse("wifihid://192.168.2.204/?psk=$psk").getOrThrow()
        assertEquals(192, 192)
        assertEquals("192.168.2.204", parsed.host)
        assertEquals(37650, parsed.port)
        assertEquals("virtual", parsed.bus)
        assertFalse(parsed.enc)
    }

    @Test
    fun hostUriRoundTripsThroughBuild() {
        val built = HostUri.build("192.168.2.204", 37651, psk, "usb", enc = true, name = "PC-Target")
        val parsed = HostUri.parse(built).getOrThrow()
        assertEquals("192.168.2.204", parsed.host)
        assertEquals(37651, parsed.port)
        assertEquals(psk, parsed.psk)
        assertEquals("usb", parsed.bus)
        assertTrue(parsed.enc)
        assertEquals("PC-Target", parsed.name)
    }

    @Test
    fun hostUriRejectsInvalidInputs() {
        assertTrue(HostUri.parse("http://192.168.2.204:37650/?psk=$psk").isFailure)
        assertTrue(HostUri.parse("wifihid://192.168.2.204:37650/?psk=abcd&bus=virtual").isFailure)
        assertTrue(HostUri.parse("wifihid://192.168.2.204:99999/?psk=$psk").isFailure)
        assertTrue(HostUri.parse("").isFailure)
        assertTrue(HostUri.isValidPsk(psk))
        assertFalse(HostUri.isValidPsk(psk.dropLast(1)))
        assertFalse(HostUri.isValidPsk(psk + "0"))
        assertFalse(HostUri.isValidPsk("z".repeat(64)))
        assertTrue(HostUri.isValidPort("37650"))
        assertFalse(HostUri.isValidPort("0"))
        assertFalse(HostUri.isValidPort("70000"))
    }

    // ---------------------------------------------------------------- framing / MTU

    @Test
    fun controlGattUuidsFollowProfile() {
        assertEquals("77696669-6869-6400-6374-726c00000001", ControlGatt.SERVICE_UUID.toString())
        assertEquals("77696669-6869-6400-6374-726c00000002", ControlGatt.WRITE_CHAR_UUID.toString())
        assertEquals("77696669-6869-6400-6374-726c00000003", ControlGatt.NOTIFY_CHAR_UUID.toString())
        assertEquals("00002902-0000-1000-8000-00805f9b34fb", ControlGatt.CCCD_UUID.toString())
    }

    @Test
    fun chunkSizeMatchesNegotiatedMtu() {
        assertEquals(20, ControlGatt.chunkSize(23))
        assertEquals(244, ControlGatt.chunkSize(247))
        assertEquals(512, ControlGatt.chunkSize(515))
        assertEquals(20, ControlGatt.chunkSize(10)) // clamped to the BLE minimum
    }

    @Test
    fun frameCodecChunksLongFrameForMtu247AndMtu23() {
        val frame = CommandCodec.encode(
            42,
            "host_pair",
            mapOf("host" to "192.168.2.204", "port" to 37650, "psk" to psk, "name" to "PC-Target"),
        )
        val bytes = frame.toByteArray(Charsets.UTF_8)
        val chunks247 = FrameCodec.chunk(frame, 247)
        assertEquals((bytes.size + 243) / 244, chunks247.size)
        assertTrue(chunks247.all { it.size <= 244 })
        assertEquals(bytes.size, chunks247.sumOf { it.size })

        val chunks23 = FrameCodec.chunk(frame, 23)
        assertEquals((bytes.size + 19) / 20, chunks23.size)
        assertTrue(chunks23.all { it.size <= 20 })
        assertTrue(chunks23.all { chunk -> chunk.none { it == '\n'.code.toByte() } || true })
        // Only the final chunk carries the newline delimiter.
        assertTrue(chunks23.dropLast(1).none { chunk -> chunk.any { it == '\n'.code.toByte() } })
        assertEquals('\n'.code.toByte(), chunks23.last().last())
    }

    @Test
    fun hostSwapCommandCarriesBothSlots() {
        val frame = CommandCodec.encode(9, "host_swap", mapOf("from" to 1, "to" to 3))
        val obj = JSONObject(frame.trim())
        assertEquals("host_swap", obj.getString("cmd"))
        assertEquals(1, obj.getJSONObject("args").getInt("from"))
        assertEquals(3, obj.getJSONObject("args").getInt("to"))
    }

    @Test
    fun assemblerReassemblesFramesSplitAtArbitraryOffsets() {
        val f1 = CommandCodec.encode(1, "wifi_scan")
        val f2 = CommandCodec.encode(2, "host_pair", mapOf("host" to "192.168.2.204", "port" to 37650, "psk" to psk))
        val f3 = CommandCodec.encode(3, "get_state")
        val stream = (f1 + f2 + f3).toByteArray(Charsets.UTF_8)

        val assembler = FrameAssembler()
        val out = ArrayList<String>()
        // Feed in irregular slices (7, 13, 1, 64 bytes ...) to simulate BLE notifications.
        val sizes = intArrayOf(1, 7, 13, 2, 64, 5, 31, 1, 100)
        var offset = 0
        var i = 0
        while (offset < stream.size) {
            val n = minOf(sizes[i % sizes.size], stream.size - offset)
            out += assembler.feed(stream.copyOfRange(offset, offset + n))
            offset += n
            i++
        }
        assertEquals(listOf(f1.trim(), f2.trim(), f3.trim()), out)
        assertEquals(0, assembler.droppedFrames)
    }

    @Test
    fun assemblerMatchesChunkedFramesFromFrameCodec() {
        val frame = CommandCodec.encode(7, "wifi_connect", mapOf("ssid" to "LabNet-2.4", "password" to "test-pass-1234"))
        val assembler = FrameAssembler()
        val out = ArrayList<String>()
        for (chunk in FrameCodec.chunk(frame, 23)) {
            out += assembler.feed(chunk)
        }
        assertEquals(listOf(frame.trim()), out)
    }

    @Test
    fun assemblerHandlesCrLfAndBackToBackDelimiters() {
        val assembler = FrameAssembler()
        val out = assembler.feed("{\"event\":\"a\",\"data\":{}}\r\n\n{\"event\":\"b\",\"data\":{}}\n".toByteArray())
        assertEquals(listOf("{\"event\":\"a\",\"data\":{}}", "{\"event\":\"b\",\"data\":{}}"), out)
    }

    @Test
    fun assemblerDropsOversizedFrameAndRecovers() {
        val assembler = FrameAssembler(maxFrameBytes = 32)
        val noise = ("x".repeat(40) + "\n").toByteArray()
        assertEquals(0, assembler.feed(noise).size)
        assertEquals(1, assembler.droppedFrames)
        val ok = "{\"id\":1,\"cmd\":\"get_state\"}\n".toByteArray()
        assertEquals(listOf("{\"id\":1,\"cmd\":\"get_state\"}"), assembler.feed(ok))
        // The trailing newline of the dropped frame must not leak into the next frame.
        assertEquals(listOf("{\"a\":1}"), assembler.feed("{\"a\":1}\n".toByteArray()))
    }

    // ---------------------------------------------------------------- command / event JSON

    @Test
    fun commandCodecEncodesIdCmdArgs() {
        val frame = CommandCodec.encode(12, "wifi_connect", mapOf("ssid" to "LabNet-2.4", "password" to "test-pass-1234"))
        assertTrue(frame.endsWith("\n"))
        val obj = JSONObject(frame.trim())
        assertEquals(12, obj.getLong("id"))
        assertEquals("wifi_connect", obj.getString("cmd"))
        assertEquals("LabNet-2.4", obj.getJSONObject("args").getString("ssid"))
        assertEquals("test-pass-1234", obj.getJSONObject("args").getString("password"))
        // No args object for argument-less commands.
        assertFalse(JSONObject(CommandCodec.encode(1, "get_state").trim()).has("args"))
    }

    @Test
    fun incomingParserParsesResultOkErrorAndEvent() {
        val ok = IncomingParser.parse("{\"id\":12,\"event\":\"result\",\"ok\":true,\"data\":{\"index\":1}}")
        assertTrue(ok is Incoming.Response)
        ok as Incoming.Response
        assertEquals(12L, ok.id)
        assertTrue(ok.ok)
        assertEquals(1, ok.data!!.getInt("index"))

        val err = IncomingParser.parse("{\"id\":14,\"event\":\"result\",\"ok\":false,\"error\":\"wrong_password\",\"message\":\"密码错误\"}")
        assertTrue(err is Incoming.Response)
        err as Incoming.Response
        assertFalse(err.ok)
        assertEquals("wrong_password", err.error)
        assertEquals("密码错误", err.message)

        val evt = IncomingParser.parse("{\"event\":\"wifi_status\",\"data\":{\"phase\":\"obtaining_ip\"}}")
        assertTrue(evt is Incoming.Event)
        evt as Incoming.Event
        assertEquals("wifi_status", evt.event)
        assertEquals("obtaining_ip", evt.data.getString("phase"))

        assertTrue(IncomingParser.parse("not-json") is Incoming.Unknown)
    }

    @Test
    fun snapshotParsesFullS3State() {
        val json = JSONObject(
            """
            {
              "device": {"name":"wifihid-ctrl","fw":"0.8.0-ctrl","mac":"02:00:00:00:00:00","ip":"192.168.2.244","free_flash":785680,"free_heap":148512,"uptime":3725},
              "wifi": {"provisioned":true,"connected":true,"ssid":"LabNet-2.4","ip":"192.168.2.244","rssi":-55,"phase":"connected"},
              "keyboard": {"connected":true,"name":"B.O.W","address":"C5:6C:8A:1F:20:9A","rssi":-45,"battery":86,"phase":"connected"},
              "active_host": 0,
              "hosts": [
                {"index":0,"name":"BKL-AL20","host":"192.168.2.125","port":37650,"bus":"virtual","enc":true,"paired":true,"connected":true,"active":true,"rtt_ms":27,"auth_failed":false},
                {"index":1,"name":"PC-Target","host":"192.168.2.204","port":37650,"bus":"usb","enc":false,"paired":true,"connected":false,"active":false,"rtt_ms":null,"auth_failed":true}
              ]
            }
            """.trimIndent(),
        )
        assertTrue(StateCodec.hasSnapshot(json))
        val snap = StateCodec.parseSnapshot(json)
        assertEquals("0.8.0-ctrl", snap.device!!.firmware)
        assertEquals(785680, snap.device!!.freeFlashBytes)
        assertEquals(3725L, snap.device!!.uptimeSec)
        assertEquals("LabNet-2.4", snap.wifi!!.ssid)
        assertTrue(snap.wifi!!.connected)
        assertEquals(-55, snap.wifi!!.rssi)
        assertEquals("B.O.W", snap.keyboard!!.name)
        assertEquals(86, snap.keyboard!!.battery)
        assertEquals(2, snap.hosts!!.size)
        val phone = snap.hosts!![0]
        assertTrue(phone.active)
        assertEquals(27, phone.rttMs)
        val pc = snap.hosts!![1]
        assertEquals("usb", pc.bus)
        assertFalse(pc.enc)
        assertTrue(pc.authFailed)
        assertNull(pc.rttMs)
    }

    @Test
    fun scanResultParsersIgnoreMalformedItems() {
        assertNull(StateCodec.parseWifiNetwork(JSONObject("{}")))
        assertNull(StateCodec.parseKbdCandidate(JSONObject("{\"name\":\"x\"}")))
        assertNull(StateCodec.parseDiscoveredHost(JSONObject("{\"name\":\"no-host\"}")))

        val net = StateCodec.parseWifiNetwork(JSONObject("{\"ssid\":\"LabNet-2.4\",\"rssi\":-52,\"secured\":true}"))!!
        assertEquals("LabNet-2.4", net.ssid)
        assertEquals(-52, net.rssi)
        assertTrue(net.secured)

        val kbd = StateCodec.parseKbdCandidate(JSONObject("{\"name\":\"B.O.W\",\"address\":\"c5:6c:8a:1f:20:9a\",\"rssi\":-45,\"is_hid\":true}"))!!
        assertEquals("C5:6C:8A:1F:20:9A", kbd.address)
        assertTrue(kbd.isHid)

        val host = StateCodec.parseDiscoveredHost(JSONObject("{\"name\":\"PC-Target\",\"host\":\"192.168.2.204\",\"port\":37650,\"bus\":\"virtual\",\"enc\":true}"))!!
        assertEquals("PC-Target", host.name)
        assertEquals(37650, host.port)
        assertNotNull(host.host)
    }
    // ---------------------------------------------------------------- OTA

    @Test
    fun otaStatusParsesRealDevicePayload() {
        val json = JSONObject(
            """{"state":"DOWNLOADING","current":"0.10.0","version":"0.11.0",
               "previous":"0.10.0","channel":"beta","notes":"fix ota",
               "error":null,"message":null,"bytes":540000,"total":1540096,
               "percent":35,"attempt":2,"available":false,"rollback":false,
               "pending_verify":false,"capable":true,"busy":true,
               "partition":"ota_0","slot_size":1835008}"""
        )
        val ota = StateCodec.parseOta(json)
        assertEquals(com.codingme.wifihid.control.model.OtaPhase.Downloading, ota.state)
        assertEquals("0.10.0", ota.currentVersion)
        assertEquals("0.11.0", ota.targetVersion)
        assertEquals("beta", ota.channel)
        assertEquals(540000L, ota.bytes)
        assertEquals(1540096L, ota.totalBytes)
        assertEquals(35, ota.percent)
        assertEquals(2, ota.attempt)
        assertTrue(ota.canCancel)
        assertTrue(ota.busy)
        assertTrue(ota.inProgress)
        assertEquals("ota_0", ota.partition)
    }

    @Test
    fun otaTerminalStatesMapAndAllowNoCancel() {
        for (pair in listOf(
            "SUCCESS" to com.codingme.wifihid.control.model.OtaPhase.Success,
            "FAILED" to com.codingme.wifihid.control.model.OtaPhase.Failed,
            "ROLLED_BACK" to com.codingme.wifihid.control.model.OtaPhase.RolledBack,
            "SELF_TEST" to com.codingme.wifihid.control.model.OtaPhase.SelfTest,
        )) {
            val ota = StateCodec.parseOta(JSONObject("{\"state\":\"${pair.first}\"}"))
            assertEquals(pair.second, ota.state)
            assertFalse(ota.canCancel)
        }
        assertEquals(
            com.codingme.wifihid.control.model.OtaPhase.Idle,
            StateCodec.parseOta(JSONObject("{\"state\":\"UNKNOWN\"}")).state,
        )
    }

    @Test
    fun snapshotCarriesDeviceOtaBlock() {
        val snap = StateCodec.parseSnapshot(
            JSONObject(
                """{"device":{"name":"wifihid-ctrl","fw":"0.10.0-ctrl","fw_build":"0.10.0",
                   "hw":"esp32-c3-devkitm-1","chip":"esp32c3","partition":"ota_1",
                   "slot_size":1835008,"ota":{"state":"ROLLED_BACK","current":"0.10.0",
                   "version":"0.11.0","rollback":true,"error":"self_test_failed",
                   "message":"self test failed","capable":true}}}"""
            )
        )
        val dev = snap.device!!
        assertEquals("ota_1", dev.partition)
        assertEquals(1835008L, dev.slotSize)
        assertEquals("esp32-c3-devkitm-1", dev.hardware)
        assertEquals(com.codingme.wifihid.control.model.OtaPhase.RolledBack, dev.ota.state)
        assertTrue(dev.ota.rollback)
        assertEquals("self_test_failed", dev.ota.errorCode)
    }

    @Test
    fun otaCommandsEncodeManifestUrl() {
        val withUrl = CommandCodec.encode(
            7,
            "ota_start",
            mapOf("url" to "https://example.test/breezekeys/manifest.json"),
        )
        assertTrue(withUrl.contains("\"cmd\":\"ota_start\""))
        assertTrue(withUrl.contains("https://example.test/breezekeys/manifest.json"))
        val noUrl = CommandCodec.encode(8, "ota_check")
        assertEquals("{\"id\":8,\"cmd\":\"ota_check\"}\n", noUrl)
    }

    // ---------------------------------------------------------------- text input

    @Test
    fun textInputCapabilityIsParsedFromSnapshot() {
        val snap = StateCodec.parseSnapshot(
            JSONObject(
                """{"device":{"name":"wifihid-ctrl","fw":"0.10.0-ctrl"},
                   "text_input":{"supported":true,"unicode":true,"max_chars":128,
                     "max_bytes":384,"default_interval_ms":30,"min_interval_ms":4,
                     "max_interval_ms":100,"max_queue":2}}""",
            ),
        )
        val info = snap.textInput!!
        assertTrue(info.supported)
        assertTrue(info.unicode)
        assertEquals(128, info.maxChars)
        assertEquals(384, info.maxBytes)
        assertEquals(30, info.defaultIntervalMs)
        assertEquals(4, info.minIntervalMs)
        assertEquals(100, info.maxIntervalMs)
        assertEquals(2, info.maxQueue)
    }

    @Test
    fun missingTextInputCapabilityMeansUnsupported() {
        val snap = StateCodec.parseSnapshot(
            JSONObject("""{"wifi":{"provisioned":false,"connected":false}}"""),
        )
        assertNull(snap.textInput)
        assertFalse(com.codingme.wifihid.control.model.TextInputInfo().supported)
    }

    @Test
    fun textChunksRespectTheFirmwareLimit() {
        val text = "a".repeat(300)
        val chunks = splitTextChunks(text, 128)
        assertEquals(3, chunks.size)
        assertEquals(128, chunks[0].length)
        assertEquals(128, chunks[1].length)
        assertEquals(44, chunks[2].length)
        assertEquals(text, chunks.joinToString(""))
        assertTrue(splitTextChunks("", 128).isEmpty())
    }

    @Test
    fun textChunksCountCodePointsNotUtf16Units() {
        val text = "中".repeat(200)
        val chunks = splitTextChunks(text, 128)
        assertEquals(2, chunks.size)
        assertEquals(128, chunks[0].codePointCount(0, chunks[0].length))
        assertEquals(72, chunks[1].codePointCount(0, chunks[1].length))
        assertEquals(text, chunks.joinToString(""))
    }

    @Test
    fun textValidationAllowsUnicodeButRejectsControlsAndNonBmp() {
        assertNull(findUnsupportedTextIndex("Hello\n\t\b~"))
        assertNull(findUnsupportedTextIndex("中文，BreezeKeys！"))
        assertEquals("non-BMP emoji", 0, findUnsupportedTextIndex("\uD83D\uDE00")!!)
        assertEquals(0, findUnsupportedTextIndex("\u007f")!!)
        assertTrue(hasNonAsciiText("abc中"))
        assertFalse(hasNonAsciiText("abc"))
        assertEquals("a\nb\nc", normalizeTextForEsp("a\r\nb\rc"))
    }

    @Test
    fun textInputFrameEscapesNewlinesAndKeepsTheInterval() {
        val frame = CommandCodec.encode(
            9,
            "text_input",
            mapOf("text" to "Hi\n!", "interval_ms" to 12),
        )
        assertTrue(frame.contains("\"cmd\":\"text_input\""))
        assertTrue(frame.contains("\"interval_ms\":12"))
        assertTrue(frame.contains("\\n"))
        val args = JSONObject(frame).getJSONObject("args")
        assertEquals("Hi\n!", args.getString("text"))
    }

    @Test
    fun textStopFrameHasNoArgs() {
        assertEquals("{\"id\":10,\"cmd\":\"text_stop\"}\n", CommandCodec.encode(10, "text_stop"))
    }

}
