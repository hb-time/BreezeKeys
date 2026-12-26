package com.codingme.wifihid.control.ui.screens

import com.codingme.wifihid.control.ui.theme.BreezeTheme

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Check
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.ChevronRight
import androidx.compose.material.icons.rounded.Close
import androidx.compose.material.icons.rounded.Error
import androidx.compose.material.icons.rounded.Lock
import androidx.compose.material.icons.rounded.LockOpen
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.Visibility
import androidx.compose.material.icons.rounded.VisibilityOff
import androidx.compose.material.icons.rounded.Wifi
import androidx.compose.material.icons.rounded.WifiFind
import androidx.compose.material.icons.rounded.WifiOff
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.rememberModalBottomSheetState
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
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.codingme.wifihid.control.model.BleLinkState
import com.codingme.wifihid.control.model.DeviceState
import com.codingme.wifihid.control.model.WifiInfo
import com.codingme.wifihid.control.model.WifiNetwork
import com.codingme.wifihid.control.model.WifiPhase
import com.codingme.wifihid.control.ui.components.ConfirmDialog
import com.codingme.wifihid.control.ui.components.EmptyState
import com.codingme.wifihid.control.ui.components.HbCard
import com.codingme.wifihid.control.ui.components.IconBadge
import com.codingme.wifihid.control.ui.components.MiniButton
import com.codingme.wifihid.control.ui.components.PillBadge
import com.codingme.wifihid.control.ui.components.PrimaryButton
import com.codingme.wifihid.control.ui.components.ScreenHeader
import com.codingme.wifihid.control.ui.components.SecondaryButton
import com.codingme.wifihid.control.ui.components.SectionLabel
import com.codingme.wifihid.control.ui.components.SignalBars
import com.codingme.wifihid.control.ui.components.SkeletonList
import com.codingme.wifihid.control.ui.theme.HbColors
import com.codingme.wifihid.control.ui.theme.JakartaFamily
import com.codingme.wifihid.control.ui.theme.MonoSmallStyle
import com.codingme.wifihid.control.ui.theme.MonoValueStyle
import com.codingme.wifihid.control.ui.theme.NotoScFamily

/**
 * Page 3 — Wi-Fi provisioning (2.4 GHz only).
 * Scan → pick SSID → bottom sheet password → stepped progress (connecting →
 * obtaining IP) → success/failure. Provisioned state offers re-provision/forget.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun WifiScreen(
    state: DeviceState,
    onScan: () -> Unit,
    onConnect: (String, String) -> Unit,
    onForget: () -> Unit,
    onSettings: () -> Unit,
) {
    var selected by remember { mutableStateOf<WifiNetwork?>(null) }
    var showForgetConfirm by remember { mutableStateOf(false) }

    // Kick off a scan when the page is opened while the control link is up.
    LaunchedEffect(Unit) {
        if (state.ble == BleLinkState.Connected && !state.wifiScanning) onScan()
    }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 20.dp),
    ) {
        ScreenHeader(
            title = "Wi-Fi 配网",
            subtitle = "ESP32-C3 仅支持 2.4 GHz · 凭据保存在 NVS",
            onSettings = onSettings,
        )
        Spacer(Modifier.height(12.dp))

        CurrentWifiCard(
            wifi = state.wifi,
            onRescan = onScan,
            onForget = { showForgetConfirm = true },
        )

        Spacer(Modifier.height(18.dp))
        SectionLabel(
            text = "可用 2.4G 网络",
            trailing = {
                MiniButton(
                    text = if (state.wifiScanning) "扫描中…" else "重新扫描",
                    onClick = onScan,
                    primary = false,
                    loading = state.wifiScanning,
                    icon = Icons.Rounded.Refresh,
                    height = 34.dp,
                )
            },
        )
        Spacer(Modifier.height(10.dp))

        if (state.wifiScanning && state.wifiNetworks.isNotEmpty()) {
            Row(
                modifier = Modifier.fillMaxWidth().padding(bottom = 8.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                CircularProgressIndicator(modifier = Modifier.size(13.dp), color = BreezeTheme.colors.brand, strokeWidth = 2.dp)
                Text("正在扫描 2.4G 热点…", style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant))
            }
        }

        when {
            state.wifiNetworks.isNotEmpty() -> {
                Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                    state.wifiNetworks.forEach { network ->
                        NetworkRow(network = network, onClick = { selected = network })
                    }
                }
            }
            state.wifiScanning -> SkeletonList(rows = 4)
            state.wifiScanDone -> {
                HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(8.dp)) {
                    EmptyState(
                        icon = Icons.Rounded.WifiFind,
                        title = "未发现 2.4G 网络",
                        body = "请确认路由器已开启 2.4 GHz 频段（ESP32-C3 不支持 5 GHz），\n并让设备靠近路由器后重新扫描。",
                        actionText = "重新扫描",
                        onAction = onScan,
                    )
                }
            }
            else -> {
                HbCard(modifier = Modifier.fillMaxWidth()) {
                    Text(
                        "点击右上角「重新扫描」搜索附近 2.4G 热点。",
                        style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant),
                    )
                }
            }
        }

        Spacer(Modifier.height(110.dp))
    }

    if (showForgetConfirm) {
        ConfirmDialog(
            title = "忘记当前网络？",
            body = "将清除 ESP32-C3 NVS 中的 Wi-Fi 凭据，并断开当前网络上的主机会话（主机配对记录保留）。设备会回到未配网状态，需重新配网。",
            confirmText = "忘记网络",
            danger = true,
            onConfirm = {
                showForgetConfirm = false
                onForget()
                onScan()
            },
            onDismiss = { showForgetConfirm = false },
        )
    }

    val network = selected
    if (network != null) {
        WifiConnectSheet(
            network = network,
            wifi = state.wifi,
            onConnect = { password -> onConnect(network.ssid, password) },
            onDismiss = { selected = null },
        )
    }
}

@Composable
private fun CurrentWifiCard(wifi: WifiInfo, onRescan: () -> Unit, onForget: () -> Unit) {
    when {
        wifi.connected -> {
            HbCard(
                modifier = Modifier.fillMaxWidth(),
                borderColor = BreezeTheme.colors.successText.copy(alpha = 0.35f),
                padding = PaddingValues(16.dp),
            ) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    IconBadge(icon = Icons.Rounded.Wifi, tint = BreezeTheme.colors.successText, background = BreezeTheme.colors.successBg, size = 46.dp, iconSize = 23.dp)
                    Spacer(Modifier.width(12.dp))
                    Column(Modifier.weight(1f)) {
                        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                            PillBadge("已连接", BreezeTheme.colors.successText, BreezeTheme.colors.successBg, dot = true, fontSize = 10)
                            if (wifi.ssid?.contains("5G", ignoreCase = true) == true) {
                                PillBadge("2.4G 已启用", BreezeTheme.colors.onSurfaceVariant, BreezeTheme.colors.background, fontSize = 10)
                            }
                        }
                        Spacer(Modifier.height(4.dp))
                        Text(
                            wifi.ssid ?: "—",
                            style = MaterialTheme.typography.titleLarge.copy(fontSize = 19.sp),
                            color = BreezeTheme.colors.onSurface,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                    SignalBars(rssi = wifi.rssi, height = 18.dp)
                }
                Spacer(Modifier.height(12.dp))
                Row(
                    modifier = Modifier.fillMaxWidth().clip(RoundedCornerShape(14.dp)).background(BreezeTheme.colors.background).padding(horizontal = 12.dp, vertical = 10.dp),
                ) {
                    Column(Modifier.weight(1f)) {
                        Text("IP 地址", style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted))
                        Spacer(Modifier.height(2.dp))
                        Text(wifi.ip ?: "—", style = MonoValueStyle.copy(fontSize = 13.sp))
                    }
                    Column(Modifier.weight(1f)) {
                        Text("信号强度", style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted))
                        Spacer(Modifier.height(2.dp))
                        Text("${wifi.rssi ?: "—"} dBm", style = MonoValueStyle.copy(fontSize = 13.sp))
                    }
                }
                Spacer(Modifier.height(12.dp))
                Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    SecondaryButton(
                        text = "重新配网",
                        onClick = onRescan,
                        modifier = Modifier.weight(1f),
                        icon = Icons.Rounded.Refresh,
                        height = 44.dp,
                    )
                    SecondaryButton(
                        text = "忘记网络",
                        onClick = onForget,
                        modifier = Modifier.weight(1f),
                        height = 44.dp,
                        contentColor = BreezeTheme.colors.errorText,
                        borderColor = BreezeTheme.colors.errorText.copy(alpha = 0.3f),
                    )
                }
            }
        }
        wifi.provisioned && wifi.phase == WifiPhase.Failed -> {
            HbCard(
                modifier = Modifier.fillMaxWidth(),
                borderColor = BreezeTheme.colors.errorText.copy(alpha = 0.3f),
                padding = PaddingValues(16.dp),
            ) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    IconBadge(icon = Icons.Rounded.WifiOff, tint = BreezeTheme.colors.errorText, background = BreezeTheme.colors.errorBg, size = 46.dp, iconSize = 23.dp)
                    Spacer(Modifier.width(12.dp))
                    Column(Modifier.weight(1f)) {
                        PillBadge("配网失败", BreezeTheme.colors.errorText, BreezeTheme.colors.errorBg, dot = true, fontSize = 10)
                        Spacer(Modifier.height(4.dp))
                        Text(
                            wifi.ssid ?: "上次网络",
                            style = MaterialTheme.typography.titleMedium.copy(fontSize = 16.sp),
                            color = BreezeTheme.colors.onSurface,
                            maxLines = 1,
                        )
                        Text(
                            wifi.errorMessage ?: "请重试",
                            style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.errorText),
                        )
                    }
                }
                Spacer(Modifier.height(12.dp))
                Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    SecondaryButton(text = "重新扫描", onClick = onRescan, modifier = Modifier.weight(1f), icon = Icons.Rounded.Refresh, height = 44.dp)
                    SecondaryButton(
                        text = "忘记网络",
                        onClick = onForget,
                        modifier = Modifier.weight(1f),
                        height = 44.dp,
                        contentColor = BreezeTheme.colors.errorText,
                        borderColor = BreezeTheme.colors.errorText.copy(alpha = 0.3f),
                    )
                }
            }
        }
        else -> {
            HbCard(
                modifier = Modifier.fillMaxWidth(),
                background = BreezeTheme.colors.surface,
                padding = PaddingValues(16.dp),
            ) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    IconBadge(icon = Icons.Rounded.WifiOff, tint = BreezeTheme.colors.brand, background = BreezeTheme.colors.activeSurface, size = 46.dp, iconSize = 23.dp)
                    Spacer(Modifier.width(12.dp))
                    Column(Modifier.weight(1f)) {
                        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                            Text("尚未配网", style = MaterialTheme.typography.titleMedium.copy(fontSize = 16.sp), color = BreezeTheme.colors.onSurface)
                            PillBadge("未配网", BreezeTheme.colors.warningText, BreezeTheme.colors.warningBg, fontSize = 10)
                        }
                        Spacer(Modifier.height(2.dp))
                        Text(
                            "从下方列表选择 2.4G 热点，输入密码后由 ESP32-C3 直接连接并保存。",
                            style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant, lineHeight = 18.sp),
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun NetworkRow(network: WifiNetwork, onClick: () -> Unit) {
    HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(horizontal = 14.dp, vertical = 12.dp), onClick = onClick) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            IconBadge(
                icon = if (network.secured) Icons.Rounded.Wifi else Icons.Rounded.Wifi,
                tint = if (network.secured) BreezeTheme.colors.onSurface else BreezeTheme.colors.brand,
                background = if (network.secured) BreezeTheme.colors.background else BreezeTheme.colors.activeSurface,
                size = 42.dp,
                iconSize = 20.dp,
                corner = 13.dp,
            )
            Spacer(Modifier.width(12.dp))
            Column(Modifier.weight(1f)) {
                Text(
                    network.ssid,
                    style = MaterialTheme.typography.titleMedium.copy(fontSize = 15.sp),
                    color = BreezeTheme.colors.onSurface,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
                Spacer(Modifier.height(3.dp))
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    SignalBars(rssi = network.rssi, height = 13.dp)
                    Text(
                        "${network.rssi} dBm · ${signalLabel(network.rssi)}",
                        style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.onSurfaceVariant, fontSize = 11.sp),
                    )
                }
            }
            if (!network.secured) {
                PillBadge("开放", BreezeTheme.colors.warningText, BreezeTheme.colors.warningBg, fontSize = 10)
                Spacer(Modifier.width(6.dp))
            }
            Icon(
                imageVector = if (network.secured) Icons.Rounded.Lock else Icons.Rounded.LockOpen,
                contentDescription = if (network.secured) "加密网络" else "开放网络",
                tint = BreezeTheme.colors.muted,
                modifier = Modifier.size(15.dp),
            )
            Icon(Icons.Rounded.ChevronRight, contentDescription = null, tint = BreezeTheme.colors.muted, modifier = Modifier.size(20.dp))
        }
    }
}

private fun signalLabel(rssi: Int): String = when {
    rssi >= -55 -> "很强"
    rssi >= -67 -> "良好"
    rssi >= -78 -> "一般"
    else -> "较弱"
}

private enum class StepState { Pending, Active, Done, Error }

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun WifiConnectSheet(
    network: WifiNetwork,
    wifi: WifiInfo,
    onConnect: (String) -> Unit,
    onDismiss: () -> Unit,
) {
    val sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)
    var password by remember(network.ssid) { mutableStateOf("") }
    var visible by remember(network.ssid) { mutableStateOf(false) }
    var started by remember(network.ssid) { mutableStateOf(false) }

    val relevant = wifi.ssid == network.ssid
    val phase = if (relevant) wifi.phase else WifiPhase.Unprovisioned
    val inProgress = started && (phase == WifiPhase.Connecting || phase == WifiPhase.ObtainingIp)
    val succeeded = started && relevant && phase == WifiPhase.Connected && wifi.connected
    val failed = started && relevant && phase == WifiPhase.Failed
    val previousError = !started && relevant && phase == WifiPhase.Failed

    ModalBottomSheet(
        onDismissRequest = { if (!inProgress) onDismiss() },
        sheetState = sheetState,
        containerColor = BreezeTheme.colors.surface,
        shape = RoundedCornerShape(topStart = 28.dp, topEnd = 28.dp),
        dragHandle = { androidx.compose.material3.BottomSheetDefaults.DragHandle(color = BreezeTheme.colors.border) },
    ) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 20.dp)
                .padding(bottom = 26.dp)
                .imePadding(),
        ) {
            when {
                succeeded -> {
                    Spacer(Modifier.height(6.dp))
                    Box(Modifier.size(60.dp).clip(CircleShape).background(BreezeTheme.colors.successBg), contentAlignment = Alignment.Center) {
                        Icon(Icons.Rounded.CheckCircle, contentDescription = null, tint = BreezeTheme.colors.successText, modifier = Modifier.size(34.dp))
                    }
                    Spacer(Modifier.height(14.dp))
                    Text("配网成功", style = MaterialTheme.typography.headlineMedium, color = BreezeTheme.colors.onSurface)
                    Spacer(Modifier.height(4.dp))
                    Text(
                        "ESP32-C3 已连接 ${network.ssid} 并获取到 IP 地址",
                        style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant),
                    )
                    Spacer(Modifier.height(16.dp))
                    Column(
                        modifier = Modifier.fillMaxWidth().clip(RoundedCornerShape(16.dp)).background(BreezeTheme.colors.background).padding(14.dp),
                        verticalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        Row {
                            Text("SSID", style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant), modifier = Modifier.weight(1f))
                            Text(network.ssid, style = MonoValueStyle.copy(fontSize = 13.sp))
                        }
                        Row {
                            Text("IP 地址", style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant), modifier = Modifier.weight(1f))
                            Text(wifi.ip ?: "—", style = MonoValueStyle.copy(fontSize = 13.sp))
                        }
                        Row {
                            Text("信号强度", style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant), modifier = Modifier.weight(1f))
                            Text("${wifi.rssi ?: "—"} dBm", style = MonoValueStyle.copy(fontSize = 13.sp))
                        }
                    }
                    Spacer(Modifier.height(18.dp))
                    PrimaryButton(text = "完成", onClick = onDismiss, modifier = Modifier.fillMaxWidth())
                }

                failed -> {
                    Spacer(Modifier.height(6.dp))
                    Box(Modifier.size(60.dp).clip(CircleShape).background(BreezeTheme.colors.errorBg), contentAlignment = Alignment.Center) {
                        Icon(Icons.Rounded.Error, contentDescription = null, tint = BreezeTheme.colors.errorText, modifier = Modifier.size(32.dp))
                    }
                    Spacer(Modifier.height(14.dp))
                    Text("配网失败", style = MaterialTheme.typography.headlineMedium, color = BreezeTheme.colors.onSurface)
                    Spacer(Modifier.height(8.dp))
                    Text(
                        wifi.errorMessage ?: "连接失败，请重试",
                        modifier = Modifier.fillMaxWidth().clip(RoundedCornerShape(14.dp)).background(BreezeTheme.colors.errorBg).padding(12.dp),
                        style = MaterialTheme.typography.bodyMedium.copy(color = BreezeTheme.colors.errorText, fontWeight = FontWeight.Medium),
                    )
                    Spacer(Modifier.height(16.dp))
                    StepsRow(failedAtConnecting = wifi.errorCode != "timeout")
                    Spacer(Modifier.height(18.dp))
                    Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                        PrimaryButton(
                            text = "重试",
                            onClick = { started = false },
                            modifier = Modifier.weight(1f),
                            icon = Icons.Rounded.Refresh,
                        )
                        SecondaryButton(
                            text = "取消",
                            onClick = onDismiss,
                            modifier = Modifier.weight(1f),
                            height = 50.dp,
                        )
                    }
                }

                inProgress -> {
                    Spacer(Modifier.height(6.dp))
                    Text("正在连接 ${network.ssid}", style = MaterialTheme.typography.headlineMedium.copy(fontSize = 22.sp), color = BreezeTheme.colors.onSurface, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    Spacer(Modifier.height(4.dp))
                    Text(
                        "请保持手机靠近设备，配网期间不要关闭 App。",
                        style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant),
                    )
                    Spacer(Modifier.height(22.dp))
                    StepsRow(
                        failedAtConnecting = false,
                        phase = phase,
                    )
                    Spacer(Modifier.height(20.dp))
                    Row(
                        modifier = Modifier.fillMaxWidth().clip(RoundedCornerShape(14.dp)).background(BreezeTheme.colors.activeSurface).padding(12.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(10.dp),
                    ) {
                        CircularProgressIndicator(modifier = Modifier.size(16.dp), color = BreezeTheme.colors.brand, strokeWidth = 2.dp)
                        Text(
                            if (phase == WifiPhase.ObtainingIp) "已关联热点，正在通过 DHCP 获取 IP…" else "正在关联 2.4G 热点并校验密码…",
                            style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurface, fontWeight = FontWeight.Medium),
                        )
                    }
                }

                else -> {
                    // ---- Password form ----
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        IconBadge(
                            icon = if (network.secured) Icons.Rounded.Wifi else Icons.Rounded.WifiFind,
                            tint = BreezeTheme.colors.brand,
                            background = BreezeTheme.colors.activeSurface,
                            size = 44.dp,
                            iconSize = 21.dp,
                        )
                        Spacer(Modifier.width(12.dp))
                        Column(Modifier.weight(1f)) {
                            Text(
                                network.ssid,
                                style = MaterialTheme.typography.titleLarge.copy(fontSize = 19.sp),
                                color = BreezeTheme.colors.onSurface,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                                SignalBars(rssi = network.rssi, height = 12.dp)
                                Text(
                                    "${network.rssi} dBm · ${if (network.secured) "加密网络（WPA2）" else "开放网络"}",
                                    style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.onSurfaceVariant, fontSize = 11.sp),
                                )
                            }
                        }
                    }

                    if (previousError) {
                        Spacer(Modifier.height(12.dp))
                        Row(
                            modifier = Modifier.fillMaxWidth().clip(RoundedCornerShape(12.dp)).background(BreezeTheme.colors.errorBg).padding(10.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(8.dp),
                        ) {
                            Icon(Icons.Rounded.Error, contentDescription = null, tint = BreezeTheme.colors.errorText, modifier = Modifier.size(16.dp))
                            Text(
                                wifi.errorMessage ?: "上次连接失败，请检查密码后重试",
                                style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.errorText, fontWeight = FontWeight.Medium),
                            )
                        }
                    }

                    Spacer(Modifier.height(16.dp))
                    Text("Wi-Fi 密码", style = MaterialTheme.typography.labelMedium.copy(color = BreezeTheme.colors.onSurfaceVariant, fontWeight = FontWeight.Bold))
                    Spacer(Modifier.height(6.dp))
                    OutlinedTextField(
                        value = password,
                        onValueChange = { password = it },
                        modifier = Modifier.fillMaxWidth(),
                        enabled = network.secured,
                        singleLine = true,
                        shape = RoundedCornerShape(14.dp),
                        placeholder = {
                            Text(
                                if (network.secured) "输入 2.4G Wi-Fi 密码" else "开放网络无需密码",
                                style = MaterialTheme.typography.bodyMedium.copy(color = BreezeTheme.colors.muted),
                            )
                        },
                        visualTransformation = if (visible) VisualTransformation.None else PasswordVisualTransformation(),
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Password, imeAction = ImeAction.Done),
                        keyboardActions = KeyboardActions(onDone = {
                            if (!network.secured || password.isNotEmpty()) {
                                started = true
                                onConnect(password)
                            }
                        }),
                        trailingIcon = {
                            if (network.secured) {
                                IconButton(onClick = { visible = !visible }) {
                                    Icon(
                                        imageVector = if (visible) Icons.Rounded.VisibilityOff else Icons.Rounded.Visibility,
                                        contentDescription = if (visible) "隐藏密码" else "显示密码",
                                        tint = BreezeTheme.colors.onSurfaceVariant,
                                    )
                                }
                            }
                        },
                        colors = OutlinedTextFieldDefaults.colors(
                            focusedBorderColor = BreezeTheme.colors.brand,
                            unfocusedBorderColor = BreezeTheme.colors.border,
                            focusedContainerColor = BreezeTheme.colors.surface,
                            unfocusedContainerColor = BreezeTheme.colors.surface,
                            cursorColor = BreezeTheme.colors.brand,
                            focusedTextColor = BreezeTheme.colors.onSurface,
                            unfocusedTextColor = BreezeTheme.colors.onSurface,
                            disabledBorderColor = BreezeTheme.colors.border,
                            disabledContainerColor = BreezeTheme.colors.background,
                        ),
                    )
                    Spacer(Modifier.height(6.dp))
                    Text(
                        if (network.secured) {
                            if (password.isNotEmpty() && password.length < 8) "WPA2 密码通常为 8–63 位，请确认输入完整" else "密码仅通过 BLE 下发给 ESP32-C3，并保存到设备 NVS。"
                        } else {
                            "该热点为开放网络，无需密码即可连接。"
                        },
                        style = MaterialTheme.typography.labelSmall.copy(
                            color = if (network.secured && password.isNotEmpty() && password.length < 8) BreezeTheme.colors.warningText else BreezeTheme.colors.muted,
                            lineHeight = 15.sp,
                        ),
                    )

                    if (relevant && wifi.inProgress) {
                        Spacer(Modifier.height(10.dp))
                        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            CircularProgressIndicator(modifier = Modifier.size(13.dp), color = BreezeTheme.colors.brand, strokeWidth = 2.dp)
                            Text("正在连接…", style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.brand))
                        }
                    }

                    Spacer(Modifier.height(18.dp))
                    PrimaryButton(
                        text = if (network.secured) "连接" else "连接开放网络",
                        onClick = {
                            started = true
                            onConnect(password)
                        },
                        modifier = Modifier.fillMaxWidth(),
                        enabled = !network.secured || password.isNotEmpty(),
                    )
                    Spacer(Modifier.height(4.dp))
                    Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.Center) {
                        SecondaryButton(
                            text = "取消",
                            onClick = onDismiss,
                            contentColor = BreezeTheme.colors.onSurfaceVariant,
                            borderColor = Color.Transparent,
                            background = Color.Transparent,
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun StepsRow(
    failedAtConnecting: Boolean,
    phase: WifiPhase = WifiPhase.Connecting,
) {
    val states: List<StepState> = when (phase) {
        WifiPhase.Connecting -> listOf(StepState.Active, StepState.Pending, StepState.Pending)
        WifiPhase.ObtainingIp -> listOf(StepState.Done, StepState.Active, StepState.Pending)
        WifiPhase.Connected -> listOf(StepState.Done, StepState.Done, StepState.Done)
        WifiPhase.Failed -> if (failedAtConnecting) {
            listOf(StepState.Error, StepState.Pending, StepState.Pending)
        } else {
            listOf(StepState.Done, StepState.Error, StepState.Pending)
        }
        else -> listOf(StepState.Pending, StepState.Pending, StepState.Pending)
    }
    val labels = listOf("连接热点", "获取 IP", "完成")
    Row(modifier = Modifier.fillMaxWidth(), verticalAlignment = Alignment.Top) {
        labels.forEachIndexed { index, label ->
            val state = states[index]
            Column(
                modifier = Modifier.weight(1f),
                horizontalAlignment = Alignment.CenterHorizontally,
            ) {
                when (state) {
                    StepState.Done -> Box(Modifier.size(28.dp).clip(CircleShape).background(BreezeTheme.colors.successBg), contentAlignment = Alignment.Center) {
                        Icon(Icons.Rounded.Check, contentDescription = null, tint = BreezeTheme.colors.successText, modifier = Modifier.size(16.dp))
                    }
                    StepState.Active -> Box(Modifier.size(28.dp).clip(CircleShape).background(BreezeTheme.colors.activeSurface).border(2.dp, BreezeTheme.colors.brand, CircleShape), contentAlignment = Alignment.Center) {
                        CircularProgressIndicator(modifier = Modifier.size(14.dp), color = BreezeTheme.colors.brand, strokeWidth = 2.dp)
                    }
                    StepState.Error -> Box(Modifier.size(28.dp).clip(CircleShape).background(BreezeTheme.colors.errorBg), contentAlignment = Alignment.Center) {
                        Icon(Icons.Rounded.Close, contentDescription = null, tint = BreezeTheme.colors.errorText, modifier = Modifier.size(16.dp))
                    }
                    StepState.Pending -> Box(Modifier.size(28.dp).clip(CircleShape).background(BreezeTheme.colors.background).border(1.dp, BreezeTheme.colors.border, CircleShape), contentAlignment = Alignment.Center) {
                        Text(
                            "${index + 1}",
                            fontFamily = JakartaFamily,
                            fontWeight = FontWeight.SemiBold,
                            fontSize = 12.sp,
                            color = BreezeTheme.colors.muted,
                        )
                    }
                }
                Spacer(Modifier.height(6.dp))
                Text(
                    text = label,
                    fontFamily = NotoScFamily,
                    fontWeight = if (state == StepState.Active || state == StepState.Error) FontWeight.Bold else FontWeight.Medium,
                    fontSize = 11.sp,
                    color = when (state) {
                        StepState.Active, StepState.Error -> BreezeTheme.colors.onSurface
                        StepState.Done -> BreezeTheme.colors.successText
                        StepState.Pending -> BreezeTheme.colors.muted
                    },
                    maxLines = 1,
                )
            }
        }
    }
}
