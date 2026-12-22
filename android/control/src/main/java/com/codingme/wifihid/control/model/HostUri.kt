package com.codingme.wifihid.control.model

import java.net.URLDecoder

/**
 * A parsed wifi-hid host pairing URI (the same format the Android bridge app
 * shows as a QR code and the PC target prints):
 *
 *   wifihid://<host>:<port>/?psk=<64 hex>&bus=<virtual|usb>[&enc=1][&name=<name>]
 */
data class ParsedHostUri(
    val host: String,
    val port: Int,
    val psk: String,
    val bus: String,
    val enc: Boolean,
    val name: String?,
)

object HostUri {
    const val SCHEME = "wifihid"
    const val DEFAULT_PORT = 37650
    private val pskRegex = Regex("^[0-9a-fA-F]{64}$")

    fun isValidPsk(value: String): Boolean = pskRegex.matches(value.trim())

    fun normalizePsk(value: String): String = value.trim().lowercase()

    fun isValidPort(value: String): Boolean = value.trim().toIntOrNull()?.let { it in 1..65535 } == true

    /** Builds the canonical pairing URI (used for share/paste and tests). */
    fun build(host: String, port: Int, psk: String, bus: String, enc: Boolean, name: String? = null): String {
        val encPart = if (enc) "&enc=1" else ""
        val namePart = if (!name.isNullOrBlank()) "&name=${java.net.URLEncoder.encode(name, "UTF-8")}" else ""
        return "$SCHEME://$host:$port/?psk=$psk&bus=$bus$encPart$namePart"
    }

    fun parse(raw: String): Result<ParsedHostUri> {
        val text = raw.trim()
        if (text.isEmpty()) return Result.failure(IllegalArgumentException("请粘贴或扫描 wifihid:// 配对 URI"))
        val prefix = "$SCHEME://"
        if (!text.startsWith(prefix, ignoreCase = true)) {
            return Result.failure(IllegalArgumentException("不是 wifihid:// 连接 URI"))
        }
        val body = text.substring(prefix.length)
        val hashless = body.substringBefore('#')
        val queryIndex = hashless.indexOf('?')
        var authority = if (queryIndex >= 0) hashless.substring(0, queryIndex) else hashless
        val query = if (queryIndex >= 0) hashless.substring(queryIndex + 1) else ""
        authority = authority.substringBefore('/')
        if (authority.contains('@')) authority = authority.substringAfterLast('@')
        if (authority.isBlank()) return Result.failure(IllegalArgumentException("URI 缺少主机地址"))

        val host: String
        val portText: String?
        if (authority.startsWith("[")) {
            val end = authority.indexOf(']')
            if (end < 0) return Result.failure(IllegalArgumentException("IPv6 地址格式无效"))
            host = authority.substring(1, end)
            portText = authority.substring(end + 1).removePrefix(":").takeIf { it.isNotEmpty() }
        } else {
            val colon = authority.lastIndexOf(':')
            if (colon >= 0 && authority.indexOf(':') == colon) {
                host = authority.substring(0, colon)
                portText = authority.substring(colon + 1).ifEmpty { null }
            } else {
                host = authority
                portText = null
            }
        }
        if (host.isBlank()) return Result.failure(IllegalArgumentException("URI 缺少主机地址"))
        val port: Int = if (portText == null) {
            DEFAULT_PORT
        } else {
            val parsed = portText.toIntOrNull()
            if (parsed == null || parsed !in 1..65535) {
                return Result.failure(IllegalArgumentException("端口必须是 1–65535"))
            }
            parsed
        }

        val params = HashMap<String, String>()
        query.split('&').forEach { part ->
            if (part.isNotBlank()) {
                val k = part.substringBefore('=')
                val v = part.substringAfter('=', "")
                params[k.lowercase()] = try {
                    URLDecoder.decode(v, "UTF-8")
                } catch (_: Throwable) {
                    v
                }
            }
        }
        val psk = params["psk"]?.trim()?.lowercase().orEmpty()
        if (!isValidPsk(psk)) {
            return Result.failure(IllegalArgumentException("URI 中缺少合法的 64 位十六进制 PSK"))
        }
        val bus = params["bus"]?.lowercase()?.takeIf { it == "virtual" || it == "usb" } ?: "virtual"
        val enc = params["enc"] == "1"
        val name = params["name"]?.takeIf { it.isNotBlank() }
        return Result.success(ParsedHostUri(host, port, psk, bus, enc, name))
    }
}
