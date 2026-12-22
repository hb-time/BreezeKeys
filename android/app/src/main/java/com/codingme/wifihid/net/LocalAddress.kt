package com.codingme.wifihid.net

import java.net.Inet4Address
import java.net.NetworkInterface

/** Finds the IPv4 address the phone uses on the local network (Wi-Fi preferred). */
object LocalAddress {

    fun lanIpv4(): String? {
        return try {
            val candidates = NetworkInterface.getNetworkInterfaces()
                ?.toList()
                .orEmpty()
                .filter { it.isUp && !it.isLoopback }
                .flatMap { iface ->
                    iface.inetAddresses.toList()
                        .filterIsInstance<Inet4Address>()
                        .filter { !it.isLoopbackAddress && it.isSiteLocalAddress }
                        .map { iface.name to it.hostAddress }
                }
            val wifi = candidates.firstOrNull {
                it.first.startsWith("wlan") || it.first.startsWith("wifi") || it.first.startsWith("swlan")
            }
            (wifi ?: candidates.firstOrNull())?.second
        } catch (_: Exception) {
            null
        }
    }
}
