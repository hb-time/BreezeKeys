package com.codingme.wifihid.control.ui.screens

import com.codingme.wifihid.control.ui.theme.BreezeTheme

import android.widget.Toast
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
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
import androidx.compose.material.icons.rounded.BluetoothDisabled
import androidx.compose.material.icons.rounded.SystemUpdate
import androidx.compose.material.icons.rounded.ChevronRight
import androidx.compose.material.icons.rounded.DeleteForever
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.RestartAlt
import androidx.compose.material.icons.rounded.Warning
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalClipboardManager
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.codingme.wifihid.control.model.BleLinkState
import com.codingme.wifihid.control.model.DeviceState
import com.codingme.wifihid.control.model.GattLog
import com.codingme.wifihid.control.model.HostAuthOutcome
import com.codingme.wifihid.control.model.HostScanOutcome
import com.codingme.wifihid.control.model.KbdConnectOutcome
import com.codingme.wifihid.control.model.KbdScanOutcome
import com.codingme.wifihid.control.model.LogDir
import com.codingme.wifihid.control.model.MockScenarios
import com.codingme.wifihid.control.model.WifiOutcome
import com.codingme.wifihid.control.model.formatUptime
import com.codingme.wifihid.control.ui.components.ConfirmDialog
import com.codingme.wifihid.control.ui.components.HbCard
import com.codingme.wifihid.control.ui.components.HbLogo
import com.codingme.wifihid.control.ui.components.IconActionButton
import com.codingme.wifihid.control.ui.components.IconBadge
import com.codingme.wifihid.control.ui.components.InfoRow
import com.codingme.wifihid.control.ui.components.MiniButton
import com.codingme.wifihid.control.ui.components.PillBadge
import com.codingme.wifihid.control.ui.components.ScreenHeader
import com.codingme.wifihid.control.ui.components.SecondaryButton
import com.codingme.wifihid.control.ui.components.SectionLabel
import com.codingme.wifihid.control.ui.theme.FredokaFamily
import com.codingme.wifihid.control.ui.theme.HbColors
import com.codingme.wifihid.control.ui.theme.JakartaFamily
import com.codingme.wifihid.control.ui.theme.MonoSmallStyle
import com.codingme.wifihid.control.ui.theme.NotoScFamily

/**
 * Page 7 — Settings & diagnostics.
 * Device header with HB mark, monospace diagnostic panel, maintenance actions
 * (reboot / factory reset with double confirmation), demo-mode fault injection
 * and the live App ↔ ESP32-C3 GATT log panel.
 */
@OptIn(ExperimentalLayoutApi::class)
@Composable
fun SettingsScreen(
    state: DeviceState,
    logs: List<GattLog>,
    onBack: () -> Unit,
    onDisconnectBle: () -> Unit,
    onReboot: () -> Unit,
    onFactoryReset: () -> Unit,
    onSetScenarios: (MockScenarios) -> Unit,
    onSimulateDrop: () -> Unit,
    onClearLogs: () -> Unit,
    onOpenFirmware: () -> Unit = {},
) {
    var showRebootConfirm by remember { mutableStateOf(false) }
    var showFactoryConfirm by remember { mutableStateOf(false) }
    val clipboard = LocalClipboardManager.current
    val context = LocalContext.current

    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 20.dp),
    ) {
        ScreenHeader(title = "设置与诊断", subtitle = "设备信息 · 维护 · GATT 协议日志", onBack = onBack)
        Spacer(Modifier.height(12.dp))

        // ---- Device header with HB mark ----
        HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(16.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Box(
                    modifier = Modifier.size(66.dp).clip(CircleShape).background(BreezeTheme.colors.activeSurface),
                    contentAlignment = Alignment.Center,
                ) {
                    HbLogo(size = 52.dp)
                }
                Spacer(Modifier.width(12.dp))
                Column(Modifier.weight(1f)) {
                    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                        Text(
                            state.device.name,
                            fontFamily = FredokaFamily,
                            fontWeight = FontWeight.Bold,
                            fontSize = 19.sp,
                            color = BreezeTheme.colors.onSurface,
                            maxLines = 1,
                        )
                        if (state.mockMode) PillBadge("演示", BreezeTheme.colors.brand, BreezeTheme.colors.activeSurface, fontSize = 10)
                    }
                    Spacer(Modifier.height(3.dp))
                    Text(
                        "fw ${state.device.firmware}",
                        style = MonoSmallStyle.copy(color = BreezeTheme.colors.onSurfaceVariant, fontSize = 11.sp),
                    )
                    Spacer(Modifier.height(5.dp))
                    val (fg, bg, label) = when (state.ble) {
                        BleLinkState.Connected -> Triple(BreezeTheme.colors.successText, BreezeTheme.colors.successBg, "BLE 已连接" + (state.bleDeviceName?.let { " · $it" } ?: ""))
                        BleLinkState.Connecting -> Triple(BreezeTheme.colors.warningText, BreezeTheme.colors.warningBg, "BLE 连接中")
                        BleLinkState.Reconnecting -> Triple(BreezeTheme.colors.warningText, BreezeTheme.colors.warningBg, "BLE 重连中")
                        BleLinkState.Failed -> Triple(BreezeTheme.colors.errorText, BreezeTheme.colors.errorBg, "BLE 连接失败")
                        BleLinkState.Disconnected -> Triple(BreezeTheme.colors.onSurfaceVariant, BreezeTheme.colors.background, "BLE 未连接")
                    }
                    PillBadge(label, fg, bg, dot = state.ble == BleLinkState.Connected, fontSize = 10)
                }
            }
            Spacer(Modifier.height(14.dp))
            SecondaryButton(
                text = "断开 BLE 控制连接",
                onClick = onDisconnectBle,
                modifier = Modifier.fillMaxWidth(),
                enabled = state.ble != BleLinkState.Disconnected,
                icon = Icons.Rounded.BluetoothDisabled,
                height = 44.dp,
                contentColor = BreezeTheme.colors.errorText,
                borderColor = BreezeTheme.colors.errorText.copy(alpha = 0.3f),
            )
        }

        // ---- Firmware / OTA ----
        Spacer(Modifier.height(16.dp))
        SectionLabel("固件与升级")
        Spacer(Modifier.height(10.dp))
        HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(16.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text(
                        "当前固件 ${state.device.firmware}",
                        fontFamily = NotoScFamily,
                        fontWeight = FontWeight.SemiBold,
                        fontSize = 14.sp,
                        color = BreezeTheme.colors.onSurface,
                    )
                    Spacer(Modifier.height(3.dp))
                    val ota = state.device.ota
                    Text(
                        when (ota.state) {
                            com.codingme.wifihid.control.model.OtaPhase.Success -> "最近升级成功"
                            com.codingme.wifihid.control.model.OtaPhase.RolledBack -> "最近升级已回滚"
                            com.codingme.wifihid.control.model.OtaPhase.Failed -> "最近升级失败"
                            com.codingme.wifihid.control.model.OtaPhase.Idle ->
                                if (ota.available) "可升级到 ${ota.targetVersion ?: "新版本"}" else "已是最新 / 未检查"
                            else -> ota.state.label
                        },
                        fontFamily = NotoScFamily,
                        fontSize = 12.sp,
                        color = BreezeTheme.colors.onSurfaceVariant,
                    )
                }
                SecondaryButton(
                    text = "固件页面",
                    onClick = onOpenFirmware,
                    height = 38.dp,
                    icon = Icons.Rounded.SystemUpdate,
                )
            }
        }

        // ---- Diagnostics ----
        Spacer(Modifier.height(16.dp))
        SectionLabel("诊断信息")
        Spacer(Modifier.height(10.dp))
        HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(horizontal = 16.dp, vertical = 10.dp)) {
            InfoRow("设备名", state.device.name)
            InfoRow("固件版本", "fw ${state.device.firmware}", mono = true)
            InfoRow("BLE 控制链路", state.bleDeviceName?.let { "$it · ${state.ble.label}" } ?: state.ble.label, mono = false)
            InfoRow("MAC 地址", state.device.mac, mono = true)
            InfoRow("当前 IP", state.device.ip ?: "—", mono = true)
            InfoRow(
                label = "剩余 Flash",
                value = state.device.freeFlashBytes?.let { "%,d KB 可用（${state.device.partition ?: "app"} 槽位）".format(it / 1024) } ?: "—",
                mono = true,
            )
            InfoRow(
                label = "剩余 Heap",
                value = state.device.freeHeapBytes?.let { "%,d KB".format(it / 1024) } ?: "—",
                mono = true,
            )
            state.device.minFreeHeapBytes?.let {
                InfoRow("历史最小堆", "%,d KB".format(it / 1024), mono = true)
            }
            state.device.largestFreeBlockBytes?.let {
                InfoRow("最大连续块", "%,d KB".format(it / 1024), mono = true)
            }
            state.device.resetReason?.let { InfoRow("复位原因", it, mono = true) }
            InfoRow("运行时间", formatUptime(state.device.uptimeSec), mono = true)

            Box(Modifier.fillMaxWidth().padding(vertical = 8.dp).height(1.dp).background(BreezeTheme.colors.border))
            Text(
                "当前活动连接列表",
                style = MaterialTheme.typography.labelMedium.copy(color = BreezeTheme.colors.onSurfaceVariant, fontWeight = FontWeight.Bold),
            )
            Spacer(Modifier.height(6.dp))
            val online = state.hosts.filter { it.connected }.sortedByDescending { it.active }
            if (online.isEmpty()) {
                Text(
                    "暂无在线主机会话",
                    style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.muted),
                )
            } else {
                online.forEach { h ->
                    Row(
                        modifier = Modifier.fillMaxWidth().padding(vertical = 4.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                    ) {
                        Text(
                            "[${h.index}]",
                            style = MonoSmallStyle.copy(color = BreezeTheme.colors.brand, fontSize = 11.sp),
                        )
                        Column(Modifier.weight(1f)) {
                            Text(
                                "${h.name} · ${h.host}:${h.port}",
                                style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurface, fontWeight = FontWeight.Medium, fontSize = 12.sp),
                                maxLines = 1,
                            )
                            Text(
                                "${if (h.enc) "ChaCha20-Poly1305" else "明文 v1"} · RTT ${h.rttMs ?: "—"} ms",
                                style = MonoSmallStyle.copy(color = BreezeTheme.colors.onSurfaceVariant, fontSize = 10.sp),
                            )
                        }
                        if (h.active) {
                            PillBadge("活动", BreezeTheme.colors.onSurface, BreezeTheme.colors.activeSurface, fontSize = 10)
                        }
                    }
                }
            }
            Spacer(Modifier.height(8.dp))
            SecondaryButton(
                text = "复制脱敏诊断",
                onClick = {
                    clipboard.setText(AnnotatedString(controlDiagnosticSnapshot(state)))
                    Toast.makeText(context, "已复制脱敏诊断（不含 MAC / IP / PSK / 主机地址）", Toast.LENGTH_SHORT).show()
                },
                modifier = Modifier.fillMaxWidth(),
                height = 48.dp,
            )
        }

        // ---- Maintenance ----
        Spacer(Modifier.height(16.dp))
        SectionLabel("维护操作")
        Spacer(Modifier.height(10.dp))
        HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(horizontal = 16.dp, vertical = 6.dp)) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(12.dp))
                    .clickable { showRebootConfirm = true }
                    .padding(vertical = 10.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                IconBadge(icon = Icons.Rounded.RestartAlt, tint = BreezeTheme.colors.onSurface, background = BreezeTheme.colors.background, size = 40.dp, iconSize = 20.dp, corner = 12.dp)
                Spacer(Modifier.width(12.dp))
                Column(Modifier.weight(1f)) {
                    Text("重启 ESP", style = MaterialTheme.typography.titleSmall.copy(fontWeight = FontWeight.Bold), color = BreezeTheme.colors.onSurface)
                    Text(
                        "释放全部会话并软重启；NVS 中的 Wi-Fi、主机表与键盘记录保留。",
                        style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant, lineHeight = 17.sp),
                    )
                }
                Icon(Icons.Rounded.ChevronRight, contentDescription = null, tint = BreezeTheme.colors.muted, modifier = Modifier.size(20.dp))
            }
            Box(Modifier.fillMaxWidth().height(1.dp).background(BreezeTheme.colors.border))
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(12.dp))
                    .clickable { showFactoryConfirm = true }
                    .padding(vertical = 10.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                IconBadge(icon = Icons.Rounded.DeleteForever, tint = BreezeTheme.colors.errorText, background = BreezeTheme.colors.errorBg, size = 40.dp, iconSize = 20.dp, corner = 12.dp)
                Spacer(Modifier.width(12.dp))
                Column(Modifier.weight(1f)) {
                    Text("恢复出厂设置", style = MaterialTheme.typography.titleSmall.copy(fontWeight = FontWeight.Bold), color = BreezeTheme.colors.errorText)
                    Text(
                        "释放全部会话并清空 NVS：Wi-Fi、主机表 / PSK、键盘记录；重启后回到 S1。",
                        style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant, lineHeight = 17.sp),
                    )
                }
                Icon(Icons.Rounded.ChevronRight, contentDescription = null, tint = BreezeTheme.colors.errorText, modifier = Modifier.size(20.dp))
            }
        }

        // ---- Demo fault injection ----
        if (state.mockMode) {
            Spacer(Modifier.height(16.dp))
            SectionLabel("演示与异常注入（仅演示模式）")
            Spacer(Modifier.height(10.dp))
            HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(14.dp)) {
                val sc = state.mockScenarios
                ScenarioGroup("配网结果") {
                    WifiOutcome.entries.forEach { option ->
                        ChoicePill(option.label, sc.wifiOutcome == option) {
                            onSetScenarios(sc.copy(wifiOutcome = option))
                        }
                    }
                }
                ScenarioGroup("键盘扫描") {
                    KbdScanOutcome.entries.forEach { option ->
                        ChoicePill(option.label, sc.kbdScanOutcome == option) {
                            onSetScenarios(sc.copy(kbdScanOutcome = option))
                        }
                    }
                }
                ScenarioGroup("键盘连接") {
                    KbdConnectOutcome.entries.forEach { option ->
                        ChoicePill(option.label, sc.kbdConnectOutcome == option) {
                            onSetScenarios(sc.copy(kbdConnectOutcome = option))
                        }
                    }
                }
                ScenarioGroup("主机发现") {
                    HostScanOutcome.entries.forEach { option ->
                        ChoicePill(option.label, sc.hostScanOutcome == option) {
                            onSetScenarios(sc.copy(hostScanOutcome = option))
                        }
                    }
                }
                ScenarioGroup("主机认证") {
                    HostAuthOutcome.entries.forEach { option ->
                        ChoicePill(option.label, sc.hostAuthOutcome == option) {
                            onSetScenarios(sc.copy(hostAuthOutcome = option))
                        }
                    }
                }
                Spacer(Modifier.height(6.dp))
                Text(
                    "用于验证扫描为空、密码错误、获取 IP 超时、非 HID、PSK 轮换、目标离线与断线自动重连等过渡 / 错误态。",
                    style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted, lineHeight = 15.sp),
                )
                Spacer(Modifier.height(12.dp))
                SecondaryButton(
                    text = "模拟 BLE 断线 4 秒后自动重连",
                    onClick = onSimulateDrop,
                    modifier = Modifier.fillMaxWidth(),
                    enabled = state.ble == BleLinkState.Connected,
                    icon = Icons.Rounded.BluetoothDisabled,
                    height = 42.dp,
                )
                Spacer(Modifier.height(8.dp))
                SecondaryButton(
                    text = "恢复默认场景",
                    onClick = { onSetScenarios(MockScenarios()) },
                    modifier = Modifier.fillMaxWidth(),
                    icon = Icons.Rounded.Refresh,
                    height = 42.dp,
                )
            }
        }

        // ---- GATT log panel ----
        Spacer(Modifier.height(16.dp))
        SectionLabel(
            text = "GATT 通信日志 · App ↔ ESP32-C3",
            trailing = {
                MiniButton(
                    text = "清空",
                    onClick = onClearLogs,
                    primary = false,
                    enabled = logs.isNotEmpty(),
                    height = 30.dp,
                )
            },
        )
        Spacer(Modifier.height(10.dp))
        val panelShape = RoundedCornerShape(20.dp)
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .clip(panelShape)
                .background(BreezeTheme.colors.onSurface)
                .padding(horizontal = 14.dp, vertical = 12.dp),
        ) {
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                Box(Modifier.size(7.dp).clip(CircleShape).background(BreezeTheme.colors.brand))
                Text(
                    "wifihid-ctrl · write 0x…0002 / notify 0x…0003",
                    style = MonoSmallStyle.copy(color = Color.White.copy(alpha = 0.55f), fontSize = 9.sp),
                    maxLines = 1,
                )
            }
            Spacer(Modifier.height(8.dp))
            if (logs.isEmpty()) {
                Text(
                    "暂无通信记录。连接控制设备后会自动记录 get_state 等 JSON 帧（PSK / Wi-Fi 密码已脱敏）。",
                    style = MonoSmallStyle.copy(color = Color.White.copy(alpha = 0.5f), fontSize = 10.sp, lineHeight = 15.sp),
                )
            } else {
                logs.takeLast(16).forEach { entry ->
                    val tagColor = when (entry.dir) {
                        LogDir.Tx -> BreezeTheme.colors.brand
                        LogDir.Rx -> BreezeTheme.colors.successText
                        LogDir.Sys -> BreezeTheme.colors.muted
                    }
                    val tag = when (entry.dir) {
                        LogDir.Tx -> "TX"
                        LogDir.Rx -> "RX"
                        LogDir.Sys -> "SYS"
                    }
                    Row(modifier = Modifier.fillMaxWidth().padding(vertical = 2.dp)) {
                        Text(
                            entry.time.take(8),
                            style = MonoSmallStyle.copy(color = Color.White.copy(alpha = 0.38f), fontSize = 9.sp),
                        )
                        Spacer(Modifier.width(6.dp))
                        Text(
                            tag,
                            style = MonoSmallStyle.copy(color = tagColor, fontSize = 9.sp, fontWeight = FontWeight.Medium),
                            modifier = Modifier.width(24.dp),
                        )
                        Text(
                            entry.text,
                            style = MonoSmallStyle.copy(
                                color = if (entry.dir == LogDir.Sys) Color.White.copy(alpha = 0.62f) else Color.White.copy(alpha = 0.9f),
                                fontSize = 9.5.sp,
                                lineHeight = 13.sp,
                            ),
                            modifier = Modifier.weight(1f),
                            maxLines = 3,
                        )
                    }
                }
            }
        }

        Spacer(Modifier.height(16.dp))
        Text(
            "BreezeKeys Control Terminal 0.1.0 · 独立 BLE GATT Client\n控制链路不依赖 Wi-Fi；Just Works 配对仅建议在可信环境使用。",
            style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted, lineHeight = 15.sp),
        )
        Spacer(Modifier.height(32.dp))
    }

    if (showRebootConfirm) {
        ConfirmDialog(
            title = "重启 ESP？",
            body = "设备会立即释放全部主机与键盘会话并在约 2 秒后重启；Wi-Fi、主机表 / PSK、键盘记录保留。重启后控制 App 会自动重连并重新 get_state。",
            confirmText = "重启",
            onConfirm = {
                showRebootConfirm = false
                onReboot()
            },
            onDismiss = { showRebootConfirm = false },
        )
    }
    if (showFactoryConfirm) {
        ConfirmDialog(
            title = "恢复出厂设置？",
            body = "此操作不可撤销：\n· 立即释放全部活动会话（旧主机上的按键状态会被清零）\n· 清空 NVS 中的 Wi-Fi 凭据、主机表与 PSK、BLE 键盘记录\n· 设备重启后回到 S1（未配网 · 未连接键盘）\n\n控制 App 会自动重连，需重新完成配网、键盘配对与主机配对。",
            confirmText = "清空并重启",
            danger = true,
            onConfirm = {
                showFactoryConfirm = false
                onFactoryReset()
            },
            onDismiss = { showFactoryConfirm = false },
        )
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun ScenarioGroup(label: String, content: @Composable () -> Unit) {
    Text(
        label,
        style = MaterialTheme.typography.labelMedium.copy(color = BreezeTheme.colors.onSurfaceVariant, fontWeight = FontWeight.Bold),
        modifier = Modifier.padding(top = 8.dp, bottom = 6.dp),
    )
    FlowRow(
        horizontalArrangement = Arrangement.spacedBy(7.dp),
        verticalArrangement = Arrangement.spacedBy(7.dp),
    ) {
        content()
    }
}

@Composable
private fun ChoicePill(label: String, selected: Boolean, onClick: () -> Unit) {
    val shape = RoundedCornerShape(50)
    Row(
        modifier = Modifier
            .clip(shape)
            .background(if (selected) BreezeTheme.colors.activeSurface else BreezeTheme.colors.surface)
            .border(1.dp, if (selected) BreezeTheme.colors.brand else BreezeTheme.colors.border, shape)
            .clickable(onClick = onClick)
            .padding(horizontal = 10.dp, vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(5.dp),
    ) {
        if (selected) Box(Modifier.size(6.dp).clip(CircleShape).background(BreezeTheme.colors.brand))
        Text(
            text = label,
            fontFamily = NotoScFamily,
            fontWeight = if (selected) FontWeight.Bold else FontWeight.Medium,
            fontSize = 11.sp,
            color = if (selected) BreezeTheme.colors.onSurface else BreezeTheme.colors.onSurfaceVariant,
            maxLines = 1,
        )
    }
}

/** Redacted support blob: no MAC, IP, PSK or peer addresses. */
private fun controlDiagnosticSnapshot(state: DeviceState): String = buildString {
    appendLine("BreezeKeys control diagnostics")
    appendLine("ble.link=${state.ble.label}")
    appendLine("fw=${state.device.firmware}")
    appendLine("partition=${state.device.partition ?: "unknown"}")
    appendLine("wifi.connected=${state.wifi.connected}")
    appendLine("wifi.rssi=${state.wifi.rssi ?: "n/a"}")
    appendLine("keyboard.connected=${state.keyboard.connected}")
    appendLine("hosts.total=${state.hosts.size}")
    appendLine("hosts.online=${state.hosts.count { it.connected }}")
    appendLine("ota.state=${state.device.ota.state.wire}")
    appendLine("freeFlashKB=${state.device.freeFlashBytes?.let { it / 1024 } ?: "unknown"}")
    appendLine("freeHeapKB=${state.device.freeHeapBytes?.let { it / 1024 } ?: "unknown"}")
    appendLine("uptimeSec=${state.device.uptimeSec}")
    appendLine("mac=redacted")
    append("ip=redacted")
}
