package com.codingme.wifihid

import android.Manifest
import android.content.Context
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.core.content.ContextCompat
import com.codingme.wifihid.net.LocalAddress
import com.codingme.wifihid.service.KeepAliveService
import com.codingme.wifihid.shizuku.ShizukuController
import com.codingme.wifihid.ui.ControlScreen
import com.codingme.wifihid.ui.WifiHidTheme

class MainActivity : ComponentActivity() {

    private val controller: ShizukuController
        get() = (application as WifiHidApp).controller

    private val notificationPermissionLauncher =
        registerForActivityResult(ActivityResultContracts.RequestPermission()) { /* informational only */ }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val prefs = getSharedPreferences("settings", Context.MODE_PRIVATE)

        setContent {
            WifiHidTheme {
                val state by controller.state.collectAsState()
                var portInput by rememberSaveable { mutableStateOf(prefs.getInt("port", 37650).toString()) }
                var useUsbBus by rememberSaveable { mutableStateOf(prefs.getBoolean("usb_bus", false)) }
                var encrypt by rememberSaveable { mutableStateOf(prefs.getBoolean("encrypt", false)) }
                var wifiIp by remember { mutableStateOf(LocalAddress.lanIpv4()) }

                // Re-read the Wi-Fi address whenever the running state changes
                // (DHCP lease may change between sessions).
                LaunchedEffect(state.status.isRunning) {
                    wifiIp = LocalAddress.lanIpv4()
                }

                // Keep this app process alive exactly while the bridge runs.
                LaunchedEffect(state.status.isRunning) {
                    if (state.status.isRunning) {
                        KeepAliveService.start(applicationContext)
                    } else {
                        KeepAliveService.stop(applicationContext)
                    }
                }

                ControlScreen(
                    state = state,
                    wifiIp = wifiIp,
                    portInput = portInput,
                    useUsbBus = useUsbBus,
                    encrypt = encrypt,
                    onPortChange = { value -> portInput = value.filter { it.isDigit() }.take(5) },
                    onUsbBusChange = { checked ->
                        useUsbBus = checked
                        prefs.edit().putBoolean("usb_bus", checked).apply()
                    },
                    onEncryptChange = { checked ->
                        encrypt = checked
                        prefs.edit().putBoolean("encrypt", checked).apply()
                    },
                    onRequestPermission = { controller.requestShizukuPermission() },
                    onRefreshIp = { wifiIp = LocalAddress.lanIpv4() },
                    onSelfCheck = { controller.runSelfCheck() },
                    onOpenShizuku = {
                        val launch = packageManager.getLaunchIntentForPackage(SHIZUKU_PACKAGE)
                        if (launch != null) {
                            startActivity(launch)
                        } else {
                            Toast.makeText(
                                this@MainActivity,
                                "未安装 Shizuku，请先从 GitHub 安装 moe.shizuku.privileged.api",
                                Toast.LENGTH_LONG,
                            ).show()
                        }
                    },
                    onStart = {
                        val port = portInput.toIntOrNull()
                        if (port == null || port !in 1024..65535) {
                            Toast.makeText(this@MainActivity, "端口必须在 1024..65535 之间", Toast.LENGTH_SHORT).show()
                        } else {
                            prefs.edit().putInt("port", port).apply()
                            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
                                ContextCompat.checkSelfPermission(
                                    this@MainActivity,
                                    Manifest.permission.POST_NOTIFICATIONS,
                                ) != PackageManager.PERMISSION_GRANTED
                            ) {
                                // The service still runs without it; the notification is just hidden.
                                notificationPermissionLauncher.launch(Manifest.permission.POST_NOTIFICATIONS)
                            }
                            controller.startBridge(port, useUsbBus)
                        }
                    },
                    onStop = { controller.stopBridge() },
                )
            }
        }
    }

    override fun onStart() {
        super.onStart()
        controller.setForeground(true)
    }

    override fun onStop() {
        super.onStop()
        controller.setForeground(false)
    }
}

private const val SHIZUKU_PACKAGE = "moe.shizuku.privileged.api"
