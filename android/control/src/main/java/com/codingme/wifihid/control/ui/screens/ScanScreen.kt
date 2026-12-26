package com.codingme.wifihid.control.ui.screens

import com.codingme.wifihid.control.ui.theme.BreezeTheme

import android.Manifest
import android.content.pm.PackageManager
import android.os.Build
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.ArrowForward
import androidx.compose.material.icons.rounded.Bluetooth
import androidx.compose.material.icons.rounded.BluetoothConnected
import androidx.compose.material.icons.rounded.BluetoothSearching
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.Error
import androidx.compose.material.icons.rounded.Info
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.Security
import androidx.compose.material.icons.rounded.Settings
import androidx.compose.material.icons.rounded.Warning
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.core.content.ContextCompat
import com.codingme.wifihid.control.ble.BleDevice
import com.codingme.wifihid.control.model.BleLinkState
import com.codingme.wifihid.control.model.DeviceState
import com.codingme.wifihid.control.ui.components.EmptyState
import com.codingme.wifihid.control.ui.components.HbCard
import com.codingme.wifihid.control.ui.components.HbLogo
import com.codingme.wifihid.control.ui.components.HbWordmark
import com.codingme.wifihid.control.ui.components.IconBadge
import com.codingme.wifihid.control.ui.components.MiniButton
import com.codingme.wifihid.control.ui.components.PillBadge
import com.codingme.wifihid.control.ui.components.PrimaryButton
import com.codingme.wifihid.control.ui.components.SecondaryButton
import com.codingme.wifihid.control.ui.components.SectionLabel
import com.codingme.wifihid.control.ui.components.SignalBars
import com.codingme.wifihid.control.ui.components.SkeletonList
import com.codingme.wifihid.control.ui.theme.FredokaFamily
import com.codingme.wifihid.control.ui.theme.HbColors
import com.codingme.wifihid.control.ui.theme.JakartaFamily
import com.codingme.wifihid.control.ui.theme.MonoSmallStyle
import com.codingme.wifihid.control.ui.theme.NotoScFamily

/**
 * Page 1 — BLE control device scan & connect.
 * Entry point of the app: scan ESP32-C3 nodes advertising `wifihid-ctrl`,
 * connect, then enter the dashboard. A clearly marked demo mode swaps in the
 * built-in protocol simulator so all flows can be exercised without hardware.
 */
@Composable
fun ScanScreen(
    state: DeviceState,
    onScan: () -> Unit,
    onStopScan: () -> Unit,
    onConnect: (BleDevice) -> Unit,
    onDisconnect: () -> Unit,
    onReconnect: () -> Unit,
    onSetMockMode: (Boolean) -> Unit,
    onEnterConsole: () -> Unit,
    onOpenSettings: () -> Unit,
    onClearError: () -> Unit,
) {
    val context = LocalContext.current
    val requiredPermissions = remember {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            arrayOf(Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT)
        } else {
            arrayOf(Manifest.permission.ACCESS_FINE_LOCATION)
        }
    }
    var permissionsGranted by remember { mutableStateOf(requiredPermissions.all { granted(context, it) }) }
    val launcher = rememberLauncherForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) {
        permissionsGranted = requiredPermissions.all { granted(context, it) }
        if (permissionsGranted) onScan()
    }

    fun requestScan() {
        if (state.mockMode) {
            onScan()
            return
        }
        permissionsGranted = requiredPermissions.all { granted(context, it) }
        if (permissionsGranted) {
            onScan()
        } else {
            launcher.launch(requiredPermissions)
        }
    }

    // In demo mode start scanning automatically so the simulator is discoverable.
    LaunchedEffect(state.mockMode) {
        if (state.mockMode && state.ble == BleLinkState.Disconnected && !state.bleScanning) {
            onScan()
        }
    }

    val scroll = rememberScrollState()
    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(scroll)
            .padding(horizontal = 20.dp),
    ) {
        Spacer(Modifier.height(18.dp))

        // Brand lockup
        Row(verticalAlignment = Alignment.CenterVertically) {
            HbLogo(size = 54.dp)
            Spacer(Modifier.width(12.dp))
            HbWordmark()
            Spacer(Modifier.weight(1f))
            Box(
                modifier = Modifier
                    .size(40.dp)
                    .clip(CircleShape)
                    .background(BreezeTheme.colors.surface)
                    .border(1.dp, BreezeTheme.colors.border, CircleShape)
                    .clickable(onClick = onOpenSettings),
                contentAlignment = Alignment.Center,
            ) {
                Icon(Icons.Rounded.Settings, contentDescription = "设置", tint = BreezeTheme.colors.onSurface, modifier = Modifier.size(20.dp))
            }
        }

        Spacer(Modifier.height(22.dp))
        Text("连接控制设备", fontFamily = FredokaFamily, fontWeight = FontWeight.Bold, fontSize = 28.sp, color = BreezeTheme.colors.onSurface, lineHeight = 34.sp)
        Spacer(Modifier.height(6.dp))
        Text(
            "扫描附近广播 wifihid-ctrl 的 ESP32-C3。控制链路走 BLE，不依赖 Wi-Fi，未配网也能使用。",
            style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant, lineHeight = 19.sp),
        )
        Spacer(Modifier.height(16.dp))

        // Transport mode switch
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(16.dp))
                .background(BreezeTheme.colors.mutedSurface)
                .padding(4.dp),
        ) {
            ModeTab(
                label = "真实 BLE",
                selected = !state.mockMode,
                modifier = Modifier.weight(1f),
                onClick = { if (state.mockMode) onSetMockMode(false) },
            )
            ModeTab(
                label = "演示设备",
                selected = state.mockMode,
                modifier = Modifier.weight(1f),
                onClick = { if (!state.mockMode) onSetMockMode(true) },
            )
        }
        Spacer(Modifier.height(8.dp))
        Text(
            text = if (state.mockMode) {
                "演示模式：使用内置 ESP32-C3 协议模拟器（GATT 帧与真机一致），不访问蓝牙。"
            } else {
                "真实 BLE 模式：需要蓝牙与附近设备权限，扫描广播 wifihid-ctrl 的设备。"
            },
            style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted, lineHeight = 15.sp),
        )

        Spacer(Modifier.height(18.dp))

        when (state.ble) {
            BleLinkState.Connected -> {
                ConnectedDeviceCard(
                    state = state,
                    onEnterConsole = onEnterConsole,
                    onDisconnect = onDisconnect,
                )
            }
            BleLinkState.Connecting, BleLinkState.Reconnecting -> {
                ConnectingCard(
                    state = state,
                    onReconnect = onReconnect,
                    onCancel = onDisconnect,
                )
            }
            else -> {
                // Error banner (permission denied, Bluetooth off, scan failed ...)
                val error = state.bleError
                if (!error.isNullOrBlank()) {
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(14.dp))
                            .background(BreezeTheme.colors.errorBg)
                            .border(1.dp, BreezeTheme.colors.errorText.copy(alpha = 0.25f), RoundedCornerShape(14.dp))
                            .padding(horizontal = 12.dp, vertical = 10.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Icon(Icons.Rounded.Error, contentDescription = null, tint = BreezeTheme.colors.errorText, modifier = Modifier.size(18.dp))
                        Spacer(Modifier.width(8.dp))
                        Text(
                            text = error,
                            modifier = Modifier.weight(1f),
                            style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.errorText, fontWeight = FontWeight.Medium),
                        )
                        Text(
                            text = "重试",
                            modifier = Modifier
                                .clip(RoundedCornerShape(8.dp))
                                .clickable {
                                    onClearError()
                                    requestScan()
                                }
                                .padding(horizontal = 8.dp, vertical = 4.dp),
                            style = MaterialTheme.typography.labelMedium.copy(color = BreezeTheme.colors.errorText, fontWeight = FontWeight.Bold),
                        )
                    }
                    Spacer(Modifier.height(12.dp))
                }

                SectionLabel(
                    text = "附近的控制设备",
                    trailing = {
                        MiniButton(
                            text = if (state.bleScanning) "扫描中…" else "扫描",
                            onClick = { requestScan() },
                            primary = false,
                            loading = state.bleScanning,
                            icon = Icons.Rounded.Refresh,
                            height = 34.dp,
                        )
                    },
                )
                Spacer(Modifier.height(10.dp))

                if (state.bleScanning) {
                    Row(
                        modifier = Modifier.fillMaxWidth().padding(bottom = 10.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        CircularProgressIndicator(modifier = Modifier.size(14.dp), color = BreezeTheme.colors.brand, strokeWidth = 2.dp)
                        Text(
                            "正在扫描 BLE 广播（低延迟模式）…",
                            style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant),
                        )
                    }
                }

                if (state.bleScanResults.isNotEmpty()) {
                    Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                        state.bleScanResults.forEach { device ->
                            ScanResultCard(device = device, onConnect = { onConnect(device) })
                        }
                    }
                } else if (state.bleScanning) {
                    SkeletonList(rows = 2)
                } else {
                    HbCard(modifier = Modifier.fillMaxWidth(), padding = androidx.compose.foundation.layout.PaddingValues(8.dp)) {
                        EmptyState(
                            icon = Icons.Rounded.BluetoothSearching,
                            title = "未发现控制设备",
                            body = "请确认 ESP32-C3 已上电并启用 wifihid-ctrl 控制服务；\n让手机靠近设备（1 米内），然后重新扫描。\n也可以切换到「演示设备」体验完整流程。",
                            actionText = "重新扫描",
                            onAction = { requestScan() },
                            hbLogo = true,
                        )
                    }
                }
            }
        }

        Spacer(Modifier.height(18.dp))

        // Permissions + security footer notes
        HbCard(modifier = Modifier.fillMaxWidth(), background = BreezeTheme.colors.surface, padding = androidx.compose.foundation.layout.PaddingValues(14.dp)) {
            Row(verticalAlignment = Alignment.Top) {
                Icon(Icons.Rounded.Info, contentDescription = null, tint = BreezeTheme.colors.onSurfaceVariant, modifier = Modifier.size(16.dp))
                Spacer(Modifier.width(8.dp))
                Column(Modifier.weight(1f)) {
                    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                        Text(
                            "权限说明",
                            style = MaterialTheme.typography.labelMedium.copy(color = BreezeTheme.colors.onSurface, fontWeight = FontWeight.Bold),
                        )
                        if (!state.mockMode) {
                            if (permissionsGranted) {
                                PillBadge("已授权", BreezeTheme.colors.successText, BreezeTheme.colors.successBg)
                            } else {
                                PillBadge("未授权", BreezeTheme.colors.warningText, BreezeTheme.colors.warningBg)
                            }
                        }
                    }
                    Spacer(Modifier.height(4.dp))
                    Text(
                        "Android 12+ 需 BLUETOOTH_SCAN / BLUETOOTH_CONNECT；Android 10 / 11 需定位权限用于 BLE 扫描。",
                        style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant, lineHeight = 17.sp),
                    )
                }
            }
            Spacer(Modifier.height(10.dp))
            Box(Modifier.fillMaxWidth().height(1.dp).background(BreezeTheme.colors.border))
            Spacer(Modifier.height(10.dp))
            Row(verticalAlignment = Alignment.Top) {
                Icon(Icons.Rounded.Security, contentDescription = null, tint = BreezeTheme.colors.warningText, modifier = Modifier.size(16.dp))
                Spacer(Modifier.width(8.dp))
                Column(Modifier.weight(1f)) {
                    Text(
                        "安全提示 · Just Works 配对",
                        style = MaterialTheme.typography.labelMedium.copy(color = BreezeTheme.colors.onSurface, fontWeight = FontWeight.Bold),
                    )
                    Spacer(Modifier.height(4.dp))
                    Text(
                        "第一版 BLE 控制服务使用 Just Works 配对，不防御近距离中间人攻击。请仅在可信环境使用；后续版本将升级为 LE Secure Connections 绑定。",
                        style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant, lineHeight = 17.sp),
                    )
                }
            }
        }

        Spacer(Modifier.height(28.dp))
    }
}

private fun granted(context: android.content.Context, permission: String): Boolean =
    ContextCompat.checkSelfPermission(context, permission) == PackageManager.PERMISSION_GRANTED

@Composable
private fun ModeTab(
    label: String,
    selected: Boolean,
    modifier: Modifier = Modifier,
    onClick: () -> Unit,
) {
    Row(
        modifier = modifier
            .clip(RoundedCornerShape(12.dp))
            .background(if (selected) BreezeTheme.colors.surface else Color.Transparent)
            .clickable(onClick = onClick)
            .padding(vertical = 10.dp),
        horizontalArrangement = Arrangement.Center,
        verticalAlignment = Alignment.CenterVertically,
    ) {
        if (selected) {
            Box(Modifier.size(6.dp).clip(CircleShape).background(BreezeTheme.colors.brand))
            Spacer(Modifier.width(6.dp))
        }
        Text(
            text = label,
            fontFamily = NotoScFamily,
            fontWeight = if (selected) FontWeight.Bold else FontWeight.Medium,
            fontSize = 13.sp,
            color = if (selected) BreezeTheme.colors.onSurface else BreezeTheme.colors.onSurfaceVariant,
        )
    }
}

@Composable
private fun ScanResultCard(device: BleDevice, onConnect: () -> Unit) {
    HbCard(modifier = Modifier.fillMaxWidth(), padding = androidx.compose.foundation.layout.PaddingValues(14.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            IconBadge(
                icon = Icons.Rounded.Bluetooth,
                tint = BreezeTheme.colors.brand,
                background = BreezeTheme.colors.activeSurface,
                size = 46.dp,
                iconSize = 22.dp,
            )
            Spacer(Modifier.width(12.dp))
            Column(Modifier.weight(1f)) {
                Text(
                    device.name,
                    style = MaterialTheme.typography.titleMedium.copy(fontSize = 14.sp),
                    color = BreezeTheme.colors.onSurface,
                    maxLines = 2,
                    overflow = TextOverflow.Ellipsis,
                )
                Spacer(Modifier.height(3.dp))
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    PillBadge("ESP32-C3", BreezeTheme.colors.onSurfaceVariant, BreezeTheme.colors.background, fontSize = 10)
                    Text(
                        "ID ${device.shortId}",
                        style = MonoSmallStyle.copy(color = BreezeTheme.colors.muted, fontSize = 10.sp),
                        maxLines = 1,
                    )
                }
                Spacer(Modifier.height(3.dp))
                Text(
                    device.address,
                    style = MonoSmallStyle.copy(color = BreezeTheme.colors.muted, fontSize = 10.sp),
                    maxLines = 2,
                    overflow = TextOverflow.Ellipsis,
                )
                Spacer(Modifier.height(5.dp))
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    SignalBars(rssi = device.rssi, height = 13.dp)
                    Text(
                        "${device.rssi} dBm · ${signalWord(device.rssi)}",
                        style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.onSurfaceVariant, fontSize = 11.sp),
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                        modifier = Modifier.weight(1f),
                    )
                }
            }
            Spacer(Modifier.width(8.dp))
            MiniButton(
                text = "连接",
                onClick = onConnect,
                icon = Icons.Rounded.BluetoothConnected,
                height = 38.dp,
            )
        }
    }
}

private fun signalWord(rssi: Int): String = when {
    rssi >= -55 -> "很强"
    rssi >= -67 -> "良好"
    rssi >= -78 -> "一般"
    else -> "较弱"
}

@Composable
private fun ConnectingCard(
    state: DeviceState,
    onReconnect: () -> Unit,
    onCancel: () -> Unit,
) {
    val reconnecting = state.ble == BleLinkState.Reconnecting
    HbCard(modifier = Modifier.fillMaxWidth(), padding = androidx.compose.foundation.layout.PaddingValues(18.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Box(
                modifier = Modifier.size(48.dp).clip(RoundedCornerShape(16.dp)).background(BreezeTheme.colors.activeSurface),
                contentAlignment = Alignment.Center,
            ) {
                CircularProgressIndicator(modifier = Modifier.size(22.dp), color = BreezeTheme.colors.brand, strokeWidth = 2.4.dp)
            }
            Spacer(Modifier.width(12.dp))
            Column(Modifier.weight(1f)) {
                Text(
                    text = if (reconnecting) "连接中断，正在自动重连…" else "正在连接控制设备…",
                    style = MaterialTheme.typography.titleMedium.copy(fontSize = 15.sp),
                    color = BreezeTheme.colors.onSurface,
                )
                Spacer(Modifier.height(3.dp))
                Text(
                    text = state.bleDeviceName ?: "wifihid-ctrl",
                    style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant),
                )
            }
        }
        Spacer(Modifier.height(12.dp))
        LinearProgressIndicator(
            modifier = Modifier.fillMaxWidth().height(4.dp).clip(RoundedCornerShape(2.dp)),
            color = BreezeTheme.colors.brand,
            trackColor = BreezeTheme.colors.activeSurface,
        )
        Spacer(Modifier.height(10.dp))
        Text(
            "建立 BLE 连接 → 发现 wifihid-ctrl 服务 → 订阅 Notify → 协商 MTU（目标 247）",
            style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted, lineHeight = 15.sp),
        )
        Spacer(Modifier.height(14.dp))
        Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            if (reconnecting) {
                PrimaryButton(text = "立即重连", onClick = onReconnect, modifier = Modifier.weight(1f), height = 44.dp)
                SecondaryButton(text = "取消", onClick = onCancel, modifier = Modifier.weight(1f), height = 44.dp)
            } else {
                SecondaryButton(text = "取消连接", onClick = onCancel, modifier = Modifier.fillMaxWidth(), height = 44.dp)
            }
        }
    }
}

@Composable
private fun ConnectedDeviceCard(
    state: DeviceState,
    onEnterConsole: () -> Unit,
    onDisconnect: () -> Unit,
) {
    HbCard(
        modifier = Modifier.fillMaxWidth(),
        borderColor = BreezeTheme.colors.successText.copy(alpha = 0.35f),
        padding = androidx.compose.foundation.layout.PaddingValues(18.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            IconBadge(
                icon = Icons.Rounded.CheckCircle,
                tint = BreezeTheme.colors.successText,
                background = BreezeTheme.colors.successBg,
                size = 48.dp,
                iconSize = 26.dp,
                corner = 16.dp,
            )
            Spacer(Modifier.width(12.dp))
            Column(Modifier.weight(1f)) {
                Text("已连接 ESP", style = MaterialTheme.typography.labelMedium.copy(color = BreezeTheme.colors.successText, fontWeight = FontWeight.Bold))
                Spacer(Modifier.height(2.dp))
                Text(
                    state.bleDeviceName ?: "wifihid-ctrl",
                    style = MaterialTheme.typography.titleLarge.copy(fontSize = 19.sp),
                    color = BreezeTheme.colors.onSurface,
                    maxLines = 1,
                )
                Text(
                    "ID ${state.bleDeviceId?.let { id -> id.filter { it.isLetterOrDigit() }.takeLast(4).uppercase() }.orEmpty()} · fw ${state.device.firmware}",
                    style = MonoSmallStyle.copy(color = BreezeTheme.colors.onSurfaceVariant, fontSize = 11.sp),
                )
            }
        }
        Spacer(Modifier.height(14.dp))
        Row(
            modifier = Modifier.fillMaxWidth().clip(RoundedCornerShape(12.dp)).background(BreezeTheme.colors.background).padding(10.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            PillBadge("GATT", BreezeTheme.colors.brand, BreezeTheme.colors.activeSurface)
            PillBadge("Notify", BreezeTheme.colors.onSurface, BreezeTheme.colors.border.copy(alpha = 0.6f))
            PillBadge("MTU 247 · 244B 分片", BreezeTheme.colors.onSurfaceVariant, BreezeTheme.colors.surface)
        }
        Spacer(Modifier.height(14.dp))
        PrimaryButton(
            text = "进入控制台",
            onClick = onEnterConsole,
            modifier = Modifier.fillMaxWidth(),
            icon = Icons.AutoMirrored.Rounded.ArrowForward,
        )
        Spacer(Modifier.height(8.dp))
        SecondaryButton(
            text = "断开连接",
            onClick = onDisconnect,
            modifier = Modifier.fillMaxWidth(),
            contentColor = BreezeTheme.colors.errorText,
            borderColor = BreezeTheme.colors.errorText.copy(alpha = 0.3f),
        )
    }
}
