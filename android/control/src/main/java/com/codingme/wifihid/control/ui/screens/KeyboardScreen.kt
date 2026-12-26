package com.codingme.wifihid.control.ui.screens

import com.codingme.wifihid.control.ui.theme.BreezeTheme

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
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
import androidx.compose.material.icons.rounded.BatteryFull
import androidx.compose.material.icons.rounded.Bluetooth
import androidx.compose.material.icons.rounded.BluetoothDisabled
import androidx.compose.material.icons.rounded.BluetoothSearching
import androidx.compose.material.icons.rounded.Error
import androidx.compose.material.icons.rounded.Keyboard
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.Sync
import androidx.compose.material.icons.rounded.Warning
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.codingme.wifihid.control.model.BleLinkState
import com.codingme.wifihid.control.model.DeviceState
import com.codingme.wifihid.control.model.KbdCandidate
import com.codingme.wifihid.control.model.KeyboardPhase
import com.codingme.wifihid.control.model.TextPhase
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
import com.codingme.wifihid.control.ui.theme.MonoSmallStyle
import com.codingme.wifihid.control.ui.theme.MonoValueStyle
import com.codingme.wifihid.control.ui.theme.NotoScFamily

/**
 * Page 4 — BLE keyboard pairing & management.
 * Guides the user to put the keyboard in BLE pairing mode, scans via the ESP
 * (`kbd_scan`), connects a HID candidate (`kbd_connect`) and offers disconnect,
 * forget and a prominent re-pair entry (BOW rotates its address on pairing).
 */
@Composable
fun KeyboardScreen(
    state: DeviceState,
    onScan: () -> Unit,
    onConnect: (KbdCandidate) -> Unit,
    onDisconnect: () -> Unit,
    onForget: () -> Unit,
    onRepair: () -> Unit,
    onSettings: () -> Unit,
    onSendText: (String) -> Unit,
    onStopText: () -> Unit,
) {
    var showForgetConfirm by remember { mutableStateOf(false) }
    var showRepairConfirm by remember { mutableStateOf(false) }
    var guideExpanded by remember { mutableStateOf(false) }

    val kbd = state.keyboard
    val connected = kbd.connected
    val connecting = kbd.phase == KeyboardPhase.Connecting
    val failed = kbd.phase == KeyboardPhase.Failed
    val scanning = state.kbdScanning

    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 20.dp),
    ) {
        ScreenHeader(
            title = "BLE 键盘",
            subtitle = "BLE HID 键盘 / 触控板 · ESP32-C3 作为 GATTC 主机",
            onSettings = onSettings,
        )
        Spacer(Modifier.height(12.dp))

        if (connected) {
            ConnectedKeyboardCard(
                state = state,
                onDisconnect = onDisconnect,
                onForget = { showForgetConfirm = true },
                onRepair = { showRepairConfirm = true },
            )
            Spacer(Modifier.height(12.dp))
            HbCard(modifier = Modifier.fillMaxWidth(), background = BreezeTheme.colors.warningBg, borderColor = BreezeTheme.colors.warningText.copy(alpha = 0.25f), padding = PaddingValues(12.dp)) {
                Row(verticalAlignment = Alignment.Top) {
                    Icon(Icons.Rounded.Warning, contentDescription = null, tint = BreezeTheme.colors.warningText, modifier = Modifier.size(16.dp))
                    Spacer(Modifier.width(8.dp))
                    Text(
                        "B.O.W 每次重新进入 BLE 配对模式后地址都会变化。若键盘无法自动重连，请点击「重新配对」清空旧记录并重新扫描。",
                        style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurface, lineHeight = 18.sp),
                    )
                }
            }
        } else {
            // ---- Instruction card ----
            HbCard(
                modifier = Modifier.fillMaxWidth(),
                background = BreezeTheme.colors.activeSurface,
                borderColor = BreezeTheme.colors.brand.copy(alpha = 0.25f),
                padding = PaddingValues(16.dp),
            ) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    IconBadge(
                        icon = Icons.Rounded.BluetoothSearching,
                        tint = BreezeTheme.colors.surface,
                        background = BreezeTheme.colors.brand,
                        size = 44.dp,
                        iconSize = 22.dp,
                    )
                    Spacer(Modifier.width(12.dp))
                    Column(Modifier.weight(1f)) {
                        Text("请先让键盘进入 BLE 配对模式", style = MaterialTheme.typography.titleMedium.copy(fontSize = 16.sp), color = BreezeTheme.colors.onSurface)
                        Spacer(Modifier.height(2.dp))
                        Text(
                            "ESP32-C3 仅支持 BLE（低功耗蓝牙），不支持经典蓝牙键盘。",
                            style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant, lineHeight = 17.sp),
                        )
                    }
                }
                Spacer(Modifier.height(12.dp))
                if (guideExpanded) {
                    GuideStep(number = "1", text = "打开 B.O.W 等 BLE 键盘电源，长按配对键，直到指示灯闪烁（进入广播）。")
                    Spacer(Modifier.height(8.dp))
                    GuideStep(number = "2", text = "点击下方「开始扫描」，在结果列表中选择要连接的键盘并点击「连接」。")
                    TextButton(
                        onClick = { guideExpanded = false },
                        modifier = Modifier.align(Alignment.End),
                    ) {
                        Text("收起步骤")
                    }
                } else {
                    TextButton(
                        onClick = { guideExpanded = true },
                        contentPadding = PaddingValues(0.dp),
                    ) {
                        Text("查看配对步骤")
                    }
                }
            }

            Spacer(Modifier.height(14.dp))

            PrimaryButton(
                text = when {
                    scanning -> "正在扫描 BLE 键盘…"
                    failed -> "重新扫描"
                    else -> "开始扫描"
                },
                onClick = onScan,
                modifier = Modifier.fillMaxWidth(),
                loading = scanning,
                icon = Icons.Rounded.BluetoothSearching,
            )
            Spacer(Modifier.height(8.dp))
            Text(
                "扫描期间请保持键盘靠近 ESP32-C3（1 米内），并确保它没有被手机或电脑占用。",
                style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted, lineHeight = 15.sp),
            )

            if (failed) {
                Spacer(Modifier.height(12.dp))
                HbCard(
                    modifier = Modifier.fillMaxWidth(),
                    background = BreezeTheme.colors.errorBg,
                    borderColor = BreezeTheme.colors.errorText.copy(alpha = 0.25f),
                    padding = PaddingValues(14.dp),
                ) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Icon(Icons.Rounded.Error, contentDescription = null, tint = BreezeTheme.colors.errorText, modifier = Modifier.size(20.dp))
                        Spacer(Modifier.width(10.dp))
                        Column(Modifier.weight(1f)) {
                            Text(
                                "连接失败${kbd.name?.let { "：$it" } ?: ""}",
                                style = MaterialTheme.typography.titleSmall.copy(fontWeight = FontWeight.Bold),
                                color = BreezeTheme.colors.errorText,
                            )
                            Spacer(Modifier.height(2.dp))
                            Text(
                                kbd.errorMessage ?: "请确认键盘处于配对模式后重试",
                                style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.errorText),
                            )
                        }
                        Spacer(Modifier.width(8.dp))
                        MiniButton(
                            text = "重新扫描",
                            onClick = onScan,
                            enabled = !scanning,
                            icon = Icons.Rounded.Refresh,
                            height = 34.dp,
                        )
                    }
                }
            }

            Spacer(Modifier.height(16.dp))

            if (state.kbdCandidates.isNotEmpty()) {
                SectionLabel(
                    text = "发现的 BLE 设备 · ${state.kbdCandidates.size}",
                    trailing = {
                        if (scanning) {
                            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(5.dp)) {
                                CircularProgressIndicator(modifier = Modifier.size(11.dp), color = BreezeTheme.colors.brand, strokeWidth = 1.8.dp)
                                Text("扫描中…", style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.brand))
                            }
                        }
                    },
                )
                Spacer(Modifier.height(10.dp))
                Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                    state.kbdCandidates.forEach { candidate ->
                        CandidateRow(
                            candidate = candidate,
                            connecting = connecting && kbd.address.equals(candidate.address, ignoreCase = true),
                            blocked = connecting,
                            onConnect = { onConnect(candidate) },
                        )
                    }
                }
            } else if (scanning) {
                SectionLabel("发现的 BLE 设备")
                Spacer(Modifier.height(10.dp))
                SkeletonList(rows = 3)
            } else if (state.kbdScanDone) {
                HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(8.dp)) {
                    EmptyState(
                        icon = Icons.Rounded.BluetoothSearching,
                        title = "未发现 BLE 键盘",
                        body = "请确认键盘已进入 BLE 配对模式（指示灯闪烁）、\n电量充足且未被其他设备占用，然后重新扫描。",
                        actionText = "重新扫描",
                        onAction = onScan,
                    )
                }
            }

            if (connecting) {
                Spacer(Modifier.height(12.dp))
                Row(
                    modifier = Modifier.fillMaxWidth().clip(RoundedCornerShape(14.dp)).background(BreezeTheme.colors.warningBg).padding(12.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    CircularProgressIndicator(modifier = Modifier.size(15.dp), color = BreezeTheme.colors.warningText, strokeWidth = 2.dp)
                    Text(
                        "正在连接 ${kbd.name ?: "BLE 键盘"}，请稍候（超时约 10 秒）…",
                        style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.warningText, fontWeight = FontWeight.Medium),
                    )
                }
            }
        }

        Spacer(Modifier.height(16.dp))
        SectionLabel("远程文字输入 · 独立于物理键盘")
        Spacer(Modifier.height(10.dp))
        TextInputCard(state = state, onSend = onSendText, onStop = onStopText)

        Spacer(Modifier.height(110.dp))
    }

    if (showForgetConfirm) {
        ConfirmDialog(
            title = "忘记已连接的键盘？",
            body = "将断开当前 BLE 键盘并清除 ESP32-C3 NVS 中的键盘记录。之后需要重新扫描并配对（BOW 会使用新的蓝牙地址）。",
            confirmText = "忘记键盘",
            danger = true,
            onConfirm = {
                showForgetConfirm = false
                onForget()
            },
            onDismiss = { showForgetConfirm = false },
        )
    }
    if (showRepairConfirm) {
        ConfirmDialog(
            title = "重新配对键盘？",
            body = "将清空旧键盘记录并立即开始 BLE 扫描。请先让键盘进入配对模式（指示灯闪烁），然后在扫描结果中选择 B.O.W 连接。",
            confirmText = "清空并重新扫描",
            onConfirm = {
                showRepairConfirm = false
                onRepair()
            },
            onDismiss = { showRepairConfirm = false },
        )
    }
}

@Composable
private fun GuideStep(number: String, text: String) {
    Row(verticalAlignment = Alignment.Top) {
        Box(
            modifier = Modifier.size(20.dp).clip(CircleShape).background(BreezeTheme.colors.surface),
            contentAlignment = Alignment.Center,
        ) {
            Text(
                number,
                fontFamily = com.codingme.wifihid.control.ui.theme.JakartaFamily,
                fontWeight = FontWeight.SemiBold,
                fontSize = 11.sp,
                color = BreezeTheme.colors.brand,
            )
        }
        Spacer(Modifier.width(8.dp))
        Text(
            text,
            style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurface, lineHeight = 18.sp, fontWeight = FontWeight.Medium),
            modifier = Modifier.weight(1f),
        )
    }
}

@Composable
private fun ConnectedKeyboardCard(
    state: DeviceState,
    onDisconnect: () -> Unit,
    onForget: () -> Unit,
    onRepair: () -> Unit,
) {
    val kbd = state.keyboard
    HbCard(
        modifier = Modifier.fillMaxWidth(),
        borderColor = BreezeTheme.colors.successText.copy(alpha = 0.35f),
        padding = PaddingValues(18.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            IconBadge(
                icon = Icons.Rounded.Keyboard,
                tint = BreezeTheme.colors.successText,
                background = BreezeTheme.colors.successBg,
                size = 52.dp,
                iconSize = 26.dp,
                corner = 17.dp,
            )
            Spacer(Modifier.width(12.dp))
            Column(Modifier.weight(1f)) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    PillBadge("已连接", BreezeTheme.colors.successText, BreezeTheme.colors.successBg, dot = true, fontSize = 10)
                    PillBadge("BLE HID", BreezeTheme.colors.onSurfaceVariant, BreezeTheme.colors.background, fontSize = 10)
                }
                Spacer(Modifier.height(4.dp))
                Text(
                    kbd.name ?: "BLE 键盘",
                    style = MaterialTheme.typography.titleLarge.copy(fontSize = 21.sp),
                    color = BreezeTheme.colors.onSurface,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
        }
        Spacer(Modifier.height(12.dp))
        Column(
            modifier = Modifier.fillMaxWidth().clip(RoundedCornerShape(14.dp)).background(BreezeTheme.colors.background).padding(horizontal = 12.dp, vertical = 10.dp),
            verticalArrangement = Arrangement.spacedBy(7.dp),
        ) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("BLE 地址", style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted), modifier = Modifier.width(72.dp))
                Text(kbd.address ?: "—", style = MonoSmallStyle.copy(color = BreezeTheme.colors.onSurface, fontSize = 11.sp))
            }
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("信号", style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted), modifier = Modifier.width(72.dp))
                SignalBars(rssi = kbd.rssi, height = 13.dp)
                Spacer(Modifier.width(6.dp))
                Text("${kbd.rssi ?: "—"} dBm", style = MonoSmallStyle.copy(color = BreezeTheme.colors.onSurface, fontSize = 11.sp))
            }
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("电量", style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted), modifier = Modifier.width(72.dp))
                Icon(Icons.Rounded.BatteryFull, contentDescription = null, tint = BreezeTheme.colors.successText, modifier = Modifier.size(15.dp))
                Spacer(Modifier.width(5.dp))
                Text(kbd.battery?.let { "$it%" } ?: "未上报", style = MonoSmallStyle.copy(color = BreezeTheme.colors.onSurface, fontSize = 11.sp))
            }
        }
        Spacer(Modifier.height(14.dp))
        Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            SecondaryButton(
                text = "断开",
                onClick = onDisconnect,
                modifier = Modifier.weight(1f),
                icon = Icons.Rounded.BluetoothDisabled,
                height = 44.dp,
            )
            SecondaryButton(
                text = "忘记",
                onClick = onForget,
                modifier = Modifier.weight(1f),
                height = 44.dp,
                contentColor = BreezeTheme.colors.errorText,
                borderColor = BreezeTheme.colors.errorText.copy(alpha = 0.3f),
            )
        }
        Spacer(Modifier.height(10.dp))
        PrimaryButton(
            text = "重新配对",
            onClick = onRepair,
            modifier = Modifier.fillMaxWidth(),
            icon = Icons.Rounded.Sync,
            height = 46.dp,
        )
    }
}

@Composable
private fun CandidateRow(
    candidate: KbdCandidate,
    connecting: Boolean,
    blocked: Boolean,
    onConnect: () -> Unit,
) {
    HbCard(
        modifier = Modifier.fillMaxWidth(),
        padding = PaddingValues(14.dp),
        borderColor = if (connecting) BreezeTheme.colors.brand else BreezeTheme.colors.border,
        background = if (connecting) BreezeTheme.colors.activeSurface else BreezeTheme.colors.surface,
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            IconBadge(
                icon = if (candidate.isHid) Icons.Rounded.Keyboard else Icons.Rounded.Bluetooth,
                tint = when {
                    connecting -> BreezeTheme.colors.brand
                    candidate.isHid -> BreezeTheme.colors.onSurface
                    else -> BreezeTheme.colors.muted
                },
                background = when {
                    connecting -> BreezeTheme.colors.surface
                    candidate.isHid -> BreezeTheme.colors.background
                    else -> BreezeTheme.colors.background
                },
                size = 44.dp,
                iconSize = 21.dp,
            )
            Spacer(Modifier.width(12.dp))
            Column(Modifier.weight(1f)) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text(
                        candidate.name,
                        style = MaterialTheme.typography.titleMedium.copy(fontSize = 15.sp),
                        color = if (candidate.isHid) BreezeTheme.colors.onSurface else BreezeTheme.colors.muted,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                        modifier = Modifier.weight(1f, fill = false),
                    )
                }
                Spacer(Modifier.height(2.dp))
                Text(
                    candidate.address,
                    style = MonoSmallStyle.copy(color = BreezeTheme.colors.muted, fontSize = 10.sp),
                    maxLines = 1,
                )
                Spacer(Modifier.height(5.dp))
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    SignalBars(rssi = candidate.rssi, height = 12.dp)
                    Text(
                        "${candidate.rssi} dBm",
                        style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.onSurfaceVariant, fontSize = 10.sp),
                    )
                    if (candidate.isHid) {
                        PillBadge("HID 输入设备", BreezeTheme.colors.successText, BreezeTheme.colors.successBg, fontSize = 10)
                    } else {
                        PillBadge("非 HID", BreezeTheme.colors.muted, BreezeTheme.colors.background, fontSize = 10)
                    }
                }
            }
            Spacer(Modifier.width(8.dp))
            if (candidate.isHid) {
                MiniButton(
                    text = if (connecting) "连接中" else "连接",
                    onClick = onConnect,
                    enabled = !blocked,
                    loading = connecting,
                    height = 38.dp,
                )
            } else {
                MiniButton(text = "不支持", onClick = {}, primary = false, enabled = false, height = 38.dp)
            }
        }
    }
}

/**
 * Remote text pipeline: the App sends ASCII chunks over the BLE control GATT;
 * the ESP types them on the active host as a boot HID keyboard.
 */
@Composable
private fun TextInputCard(
    state: DeviceState,
    onSend: (String) -> Unit,
    onStop: () -> Unit,
) {
    var text by remember { mutableStateOf("") }
    val info = state.textInput
    val host = state.activeHost
    val send = state.textSend
    val enabled = state.ble == BleLinkState.Connected && info.supported && host != null
    val busy = send.active
    val canSend = enabled && !busy && text.isNotBlank()

    val status = when {
        !info.supported -> "固件未声明 text_input 能力，升级 ESP 固件后可用"
        host == null && !busy -> "没有活动在线主机：请先在「主机」页连接并切换"
        send.phase == TextPhase.Typing ->
            "正在向 ${send.targetName ?: host?.name ?: "目标"} 输入 ${send.sent}/${send.total} · 队列 ${send.queuedChunks} 块"
        send.phase == TextPhase.Done -> "已完成 ${send.total} 字符"
        send.phase == TextPhase.Aborted -> send.message ?: "已停止输入"
        send.phase == TextPhase.Error -> send.message ?: "输入失败"
        else -> "支持中文等 BMP 字符（需新版 Windows 目标端）"
    }
    val statusColor = when {
        send.phase == TextPhase.Error || send.phase == TextPhase.Aborted -> BreezeTheme.colors.errorText
        send.phase == TextPhase.Done -> BreezeTheme.colors.successText
        else -> BreezeTheme.colors.muted
    }

    HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(16.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            IconBadge(
                icon = Icons.Rounded.Keyboard,
                tint = BreezeTheme.colors.surface,
                background = BreezeTheme.colors.action,
                size = 40.dp,
                iconSize = 20.dp,
            )
            Spacer(Modifier.width(10.dp))
            Column(Modifier.weight(1f)) {
                Text(
                    "远程文字输入",
                    style = MaterialTheme.typography.titleMedium.copy(fontSize = 16.sp, fontWeight = FontWeight.Bold),
                    color = BreezeTheme.colors.onSurface,
                )
                Text(
                    if (busy) {
                        "发送至 ${send.targetName ?: host?.name ?: "目标"}（锁定）"
                    } else if (host != null) {
                        "注入到活动主机 ${host.name}"
                    } else {
                        "等待活动主机"
                    },
                    style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant),
                )
            }
            if (busy) {
                CircularProgressIndicator(
                    modifier = Modifier.size(20.dp),
                    color = BreezeTheme.colors.indicator,
                    strokeWidth = 2.dp,
                )
            }
        }
        Spacer(Modifier.height(10.dp))
        OutlinedTextField(
            value = text,
            onValueChange = { text = it },
            modifier = Modifier.fillMaxWidth(),
            enabled = enabled && !busy,
            minLines = 2,
            maxLines = 4,
            textStyle = MonoSmallStyle,
            placeholder = { Text("例如：你好，BreezeKeys！") },
        )
        Spacer(Modifier.height(10.dp))
        Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            PrimaryButton(
                text = "发送",
                onClick = {
                    if (canSend) {
                        onSend(text)
                        text = ""
                    }
                },
                enabled = canSend,
                modifier = Modifier.weight(1f),
                height = 44.dp,
            )
            SecondaryButton(
                text = "停止",
                onClick = onStop,
                enabled = busy,
                modifier = Modifier.weight(1f),
                height = 44.dp,
            )
        }
        Spacer(Modifier.height(8.dp))
        Text(
            status,
            style = MaterialTheme.typography.labelSmall.copy(color = statusColor, lineHeight = 16.sp),
        )
        if (info.supported) {
            Spacer(Modifier.height(4.dp))
            Text(
                "单块 ${info.maxChars} 字符 · ${info.defaultIntervalMs} ms 间隔 · 支持中文（BMP），emoji 不支持",
                style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted, lineHeight = 15.sp),
            )
        }
    }
}
