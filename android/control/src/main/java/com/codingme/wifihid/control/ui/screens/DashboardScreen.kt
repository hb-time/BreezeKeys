package com.codingme.wifihid.control.ui.screens

import com.codingme.wifihid.control.ui.theme.BreezeTheme

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.ChevronRight
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.Devices
import androidx.compose.material.icons.rounded.Fullscreen
import androidx.compose.material.icons.rounded.Keyboard
import androidx.compose.material.icons.rounded.Wifi
import androidx.compose.material.icons.rounded.WifiOff
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.codingme.wifihid.control.model.AvailabilitySeverity
import com.codingme.wifihid.control.model.BreezeUiState
import com.codingme.wifihid.control.model.DerivedAvailability
import com.codingme.wifihid.control.model.DeviceState
import com.codingme.wifihid.control.model.HomeDisplayMode
import com.codingme.wifihid.control.model.NetworkState
import com.codingme.wifihid.control.model.PhysicalHidState
import com.codingme.wifihid.control.model.TargetHost
import com.codingme.wifihid.control.model.TargetSwitchState
import com.codingme.wifihid.control.model.toBreezeUiState
import com.codingme.wifihid.control.ui.components.HbCard
import com.codingme.wifihid.control.ui.components.MiniButton
import com.codingme.wifihid.control.ui.components.PillBadge
import com.codingme.wifihid.control.ui.components.SectionLabel
import com.codingme.wifihid.control.ui.components.TopBarBrand
import com.codingme.wifihid.control.ui.theme.HbColors
import com.codingme.wifihid.control.ui.theme.MonoSmallStyle
import com.codingme.wifihid.control.ui.theme.NotoScFamily

/**
 * Page 2 — Control home (v2).
 *
 * First-time setup shows the four prerequisites as a free-order checklist.
 * Daily control shows the active target, a compact one-tap switch strip,
 * a compact link strip and an advanced-details entry. The old S1/S3 hero is
 * intentionally removed; when the BLE management link drops the last snapshot
 * stays visible as read-only "控制连接断开 · 最近状态".
 */
@Composable
fun DashboardScreen(
    state: DeviceState,
    onCapsuleClick: () -> Unit,
    onSettings: () -> Unit,
    onGoWifi: () -> Unit,
    onGoKeyboard: () -> Unit,
    onGoHostsDiscover: () -> Unit,
    onGoHostsManage: () -> Unit,
    onUseHost: (Int) -> Unit,
    onOpenQuickSwitch: () -> Unit,
) {
    val ui = remember(state) { state.toBreezeUiState() }
    val availability = remember(ui) { ui.deriveAvailability() }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 16.dp),
    ) {
        TopBarBrand(
            link = state.ble,
            onCapsuleClick = onCapsuleClick,
            onSettingsClick = onSettings,
        )

        if (availability.severity == AvailabilitySeverity.STALE) {
            StaleBanner(
                lastKnownAt = (ui.freshness as? com.codingme.wifihid.control.model.DataFreshness.Stale)
                    ?.lastConfirmedEpochMs,
                onReconnect = onCapsuleClick,
            )
            Spacer(Modifier.height(12.dp))
        }

        when (availability.homeMode) {
            HomeDisplayMode.FIRST_TIME_SETUP -> SetupChecklist(
                ui = ui,
                availability = availability,
                onGoControl = onCapsuleClick,
                onGoWifi = onGoWifi,
                onGoKeyboard = onGoKeyboard,
                onGoHosts = onGoHostsDiscover,
            )
            HomeDisplayMode.DAILY_CONTROL -> DailyControl(
                state = state,
                ui = ui,
                availability = availability,
                onGoWifi = onGoWifi,
                onGoKeyboard = onGoKeyboard,
                onGoHostsDiscover = onGoHostsDiscover,
                onGoHostsManage = onGoHostsManage,
                onUseHost = onUseHost,
                onOpenQuickSwitch = onOpenQuickSwitch,
            )
        }

        Spacer(Modifier.height(110.dp))
    }
}

@Composable
private fun StaleBanner(lastKnownAt: Long?, onReconnect: () -> Unit) {
    val secondsAgo = lastKnownAt?.let { ((System.currentTimeMillis() - it) / 1000).coerceAtLeast(0) }
    val age = when {
        secondsAgo == null -> "最近状态"
        secondsAgo < 60 -> "${secondsAgo.coerceAtLeast(1)} 秒前"
        else -> "${secondsAgo / 60} 分钟前"
    }
    HbCard(
        modifier = Modifier.fillMaxWidth(),
        background = BreezeTheme.colors.warningBg,
        borderColor = BreezeTheme.colors.warningText.copy(alpha = 0.55f),
        padding = PaddingValues(14.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Icon(
                Icons.Rounded.WifiOff,
                contentDescription = null,
                tint = BreezeTheme.colors.warningText,
                modifier = Modifier.size(22.dp),
            )
            Spacer(Modifier.width(10.dp))
            Column(Modifier.weight(1f)) {
                Text(
                    "控制连接断开 · 最近状态（$age）",
                    style = MaterialTheme.typography.titleSmall,
                    color = BreezeTheme.colors.warningText,
                )
                Text(
                    "管理链路中断不代表键鼠转发已停止；重连后同步实时状态。",
                    style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.warningText),
                )
            }
            Spacer(Modifier.width(8.dp))
            MiniButton("重新连接", onClick = onReconnect, primary = true, height = 36.dp)
        }
    }
}

@Composable
private fun SetupChecklist(
    ui: BreezeUiState,
    availability: DerivedAvailability,
    onGoControl: () -> Unit,
    onGoWifi: () -> Unit,
    onGoKeyboard: () -> Unit,
    onGoHosts: () -> Unit,
) {
    val checklist = availability.setupChecklist
    Spacer(Modifier.height(12.dp))
    Text(
        "完成基础配置，开始多设备键鼠控制",
        style = MaterialTheme.typography.titleLarge,
        color = BreezeTheme.colors.onSurface,
    )
    Spacer(Modifier.height(4.dp))
    Text(
        "各项可以任意顺序完成；键盘可稍后连接，远程文字不依赖物理键盘。",
        style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant),
    )
    Spacer(Modifier.height(12.dp))
    HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(horizontal = 14.dp, vertical = 6.dp)) {
        SetupRow(
            number = 1,
            title = "连接控制设备",
            detail = when (val link = ui.controlLink) {
                is com.codingme.wifihid.control.model.ControlLinkState.Connected ->
                    "已连接 ${link.deviceName}"
                else -> "扫描并连接 wifihid-ctrl"
            },
            done = checklist.controlDeviceReady,
            action = if (checklist.controlDeviceReady) null else "去连接",
            onAction = onGoControl,
        )
        SetupRow(
            number = 2,
            title = "ESP 网络接入",
            detail = when (val network = ui.network) {
                is NetworkState.Connected -> "已连接 ${network.ssid}"
                else -> "连接 2.4G Wi-Fi 以访问局域网主机"
            },
            done = checklist.networkReady,
            action = if (checklist.networkReady) null else "去配网",
            onAction = onGoWifi,
        )
        SetupRow(
            number = 3,
            title = "连接物理输入源",
            detail = when (val hid = ui.input.physicalHid) {
                is PhysicalHidState.Connected -> "已连接 ${hid.deviceName}"
                else -> "BLE 键盘/触控板（可稍后连接）"
            },
            done = checklist.inputSourceReady,
            action = if (checklist.inputSourceReady) null else "去连接",
            onAction = onGoKeyboard,
        )
        SetupRow(
            number = 4,
            title = "添加目标主机",
            detail = if (checklist.hasPairedHost) {
                "已配对 ${ui.pairedHosts.size} 台"
            } else {
                "扫码 / 粘贴 URI / 手动 PSK"
            },
            done = checklist.hasPairedHost,
            action = if (checklist.hasPairedHost) null else "去发现",
            onAction = onGoHosts,
        )
    }
}

@Composable
private fun SetupRow(
    number: Int,
    title: String,
    detail: String,
    done: Boolean,
    action: String?,
    onAction: () -> Unit,
) {
    Row(
        modifier = Modifier.fillMaxWidth().heightIn(min = 56.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Box(
            modifier = Modifier
                .size(30.dp)
                .clip(RoundedCornerShape(9.dp))
                .background(if (done) BreezeTheme.colors.successBg else BreezeTheme.colors.mutedSurface),
            contentAlignment = Alignment.Center,
        ) {
            if (done) {
                Icon(Icons.Rounded.CheckCircle, contentDescription = null, tint = BreezeTheme.colors.successText, modifier = Modifier.size(18.dp))
            } else {
                Text("$number", style = MaterialTheme.typography.labelMedium, color = BreezeTheme.colors.onSurfaceVariant)
            }
        }
        Spacer(Modifier.width(10.dp))
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.titleSmall, color = BreezeTheme.colors.onSurface)
            Text(
                detail,
                style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant),
                maxLines = 2,
                overflow = TextOverflow.Ellipsis,
            )
        }
        if (action != null) {
            MiniButton(action, onClick = onAction, primary = true, height = 36.dp)
        } else {
            PillBadge("已完成", BreezeTheme.colors.successText, BreezeTheme.colors.successBg, fontSize = 10)
        }
    }
}

@Composable
private fun DailyControl(
    state: DeviceState,
    ui: BreezeUiState,
    availability: DerivedAvailability,
    onGoWifi: () -> Unit,
    onGoKeyboard: () -> Unit,
    onGoHostsDiscover: () -> Unit,
    onGoHostsManage: () -> Unit,
    onUseHost: (Int) -> Unit,
    onOpenQuickSwitch: () -> Unit,
) {
    Spacer(Modifier.height(10.dp))
    ActiveTargetPanel(
        ui = ui,
        availability = availability,
        onClick = if (ui.activeHost != null) onGoHostsManage else onGoHostsDiscover,
    )

    Spacer(Modifier.height(14.dp))
    QuickSwitchSection(
        ui = ui,
        canSwitch = availability.canSwitchTargetNow,
        onUseHost = onUseHost,
        onOpenQuickSwitch = onOpenQuickSwitch,
        onManage = onGoHostsManage,
        onDiscover = onGoHostsDiscover,
    )

    Spacer(Modifier.height(14.dp))
    LinkStrip(
        ui = ui,
        availability = availability,
        onGoWifi = onGoWifi,
        onGoKeyboard = onGoKeyboard,
        onGoHosts = onGoHostsManage,
    )

    Spacer(Modifier.height(12.dp))
    HbCard(
        modifier = Modifier.fillMaxWidth(),
        onClick = onGoHostsManage,
        padding = PaddingValues(horizontal = 14.dp, vertical = 12.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(
                "主机详情、诊断与高级控制",
                style = MaterialTheme.typography.bodyMedium,
                color = BreezeTheme.colors.onSurface,
                modifier = Modifier.weight(1f),
            )
            Icon(Icons.Rounded.ChevronRight, contentDescription = null, tint = BreezeTheme.colors.onSurfaceVariant, modifier = Modifier.size(18.dp))
        }
    }
}

@Composable
private fun ActiveTargetPanel(
    ui: BreezeUiState,
    availability: DerivedAvailability,
    onClick: () -> Unit,
) {
    val active = ui.activeHost
    val switching = ui.switchState as? TargetSwitchState.Switching
    val accent = when {
        availability.severity == AvailabilitySeverity.STALE -> BreezeTheme.colors.muted
        availability.severity == AvailabilitySeverity.READY -> BreezeTheme.colors.brand
        else -> BreezeTheme.colors.warningText
    }
    HbCard(
        modifier = Modifier.fillMaxWidth(),
        background = if (active != null) BreezeTheme.colors.activeSurface else BreezeTheme.colors.surface,
        borderColor = if (active != null) BreezeTheme.colors.indicator else BreezeTheme.colors.border,
        borderWidth = if (active != null) 2.dp else 1.dp,
        onClick = onClick,
        padding = PaddingValues(0.dp),
    ) {
        Row {
            Box(
                modifier = Modifier
                    .width(4.dp)
                    .height(112.dp)
                    .background(accent),
            )
            Column(Modifier.padding(14.dp)) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text(
                        "当前活动目标",
                        style = MaterialTheme.typography.labelMedium.copy(color = BreezeTheme.colors.onSurfaceVariant),
                    )
                    Spacer(Modifier.width(8.dp))
                    PillBadge(
                        availability.headline,
                        when (availability.severity) {
                            AvailabilitySeverity.READY -> BreezeTheme.colors.successText
                            AvailabilitySeverity.STALE -> BreezeTheme.colors.muted
                            else -> BreezeTheme.colors.warningText
                        },
                        when (availability.severity) {
                            AvailabilitySeverity.READY -> BreezeTheme.colors.successBg
                            AvailabilitySeverity.STALE -> BreezeTheme.colors.mutedSurface
                            else -> BreezeTheme.colors.warningBg
                        },
                        fontSize = 10,
                    )
                }
                Spacer(Modifier.height(4.dp))
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Icon(Icons.Rounded.Devices, contentDescription = null, tint = if (active != null) BreezeTheme.colors.action else BreezeTheme.colors.muted, modifier = Modifier.size(24.dp))
                    Spacer(Modifier.width(8.dp))
                    Text(
                        active?.displayName ?: "尚未选择活动目标",
                        style = MaterialTheme.typography.titleLarge,
                        color = if (active != null) BreezeTheme.colors.onSurface else BreezeTheme.colors.onSurfaceVariant,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                }
                Spacer(Modifier.height(2.dp))
                Text(
                    when {
                        switching != null -> "正在切换至 ${switching.toHostName}"
                        active == null -> availability.subline
                        else -> "输入指向：${inputSourceLabel(ui)} → ${active.displayName}"
                    },
                    style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant),
                    maxLines = 2,
                    overflow = TextOverflow.Ellipsis,
                )
            }
        }
    }
}

private fun inputSourceLabel(ui: BreezeUiState): String = when (val hid = ui.input.physicalHid) {
    is PhysicalHidState.Connected -> hid.deviceName
    else -> "远程文字"
}

@Composable
private fun QuickSwitchSection(
    ui: BreezeUiState,
    canSwitch: Boolean,
    onUseHost: (Int) -> Unit,
    onOpenQuickSwitch: () -> Unit,
    onManage: () -> Unit,
    onDiscover: () -> Unit,
) {
    SectionLabel(
        text = "快速切换",
        trailing = {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Row(
                    modifier = Modifier
                        .clip(RoundedCornerShape(8.dp))
                        .clickable(onClick = onOpenQuickSwitch)
                        .padding(horizontal = 6.dp, vertical = 2.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Icon(Icons.Rounded.Fullscreen, contentDescription = "横屏快速切换面板", tint = BreezeTheme.colors.indicator, modifier = Modifier.size(15.dp))
                    Spacer(Modifier.width(4.dp))
                    Text("全屏面板", style = MaterialTheme.typography.labelMedium.copy(color = BreezeTheme.colors.indicator, fontWeight = FontWeight.Bold))
                }
                Spacer(Modifier.width(8.dp))
                Row(
                    modifier = Modifier
                        .clip(RoundedCornerShape(8.dp))
                        .clickable(onClick = onManage)
                        .padding(horizontal = 6.dp, vertical = 2.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Text("管理主机", style = MaterialTheme.typography.labelMedium.copy(color = BreezeTheme.colors.indicator, fontWeight = FontWeight.Bold))
                    Icon(Icons.Rounded.ChevronRight, contentDescription = null, tint = BreezeTheme.colors.indicator, modifier = Modifier.size(16.dp))
                }
            }
        },
    )
    Spacer(Modifier.height(8.dp))
    if (ui.pairedHosts.isEmpty()) {
        HbCard(modifier = Modifier.fillMaxWidth(), onClick = onDiscover) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Icon(Icons.Rounded.Devices, contentDescription = null, tint = BreezeTheme.colors.indicator, modifier = Modifier.size(22.dp))
                Spacer(Modifier.width(10.dp))
                Column(Modifier.weight(1f)) {
                    Text("还没有已配对主机", style = MaterialTheme.typography.titleSmall, color = BreezeTheme.colors.onSurface)
                    Text("去发现局域网里的手机桥接或 PC 目标", style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant))
                }
            }
        }
        return
    }
    LazyRow(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
        items(ui.pairedHosts, key = { it.id }) { host ->
            QuickSwitchTile(
                host = host,
                active = host.id == ui.activeHostId,
                enabled = canSwitch && host.id != ui.activeHostId,
                onClick = { host.id.toIntOrNull()?.let(onUseHost) },
            )
        }
    }
}

@Composable
private fun QuickSwitchTile(
    host: TargetHost,
    active: Boolean,
    enabled: Boolean,
    onClick: () -> Unit,
) {
    val bg = if (active) BreezeTheme.colors.activeSurface else BreezeTheme.colors.surface
    val border = if (active) BreezeTheme.colors.indicator else BreezeTheme.colors.border
    Column(
        modifier = Modifier
            .width(164.dp)
            .height(92.dp)
            .clip(RoundedCornerShape(16.dp))
            .background(bg)
            .border(if (active) 2.dp else 1.dp, border, RoundedCornerShape(16.dp))
            .clickable(enabled = enabled, onClick = onClick)
            .padding(horizontal = 12.dp, vertical = 10.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Icon(Icons.Rounded.Devices, contentDescription = null, tint = if (active) BreezeTheme.colors.action else BreezeTheme.colors.onSurfaceVariant, modifier = Modifier.size(18.dp))
            Spacer(Modifier.width(6.dp))
            Text(
                host.displayName,
                style = MaterialTheme.typography.titleSmall,
                color = BreezeTheme.colors.onSurface,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f),
            )
        }
        Spacer(Modifier.weight(1f))
        Text(
            when {
                active -> "当前接收输入"
                host.connectionState == com.codingme.wifihid.control.model.TargetConnectionState.ONLINE ->
                    if (enabled) "在线 · 点击切换" else "在线 · 重连后可切换"
                host.pairingState == com.codingme.wifihid.control.model.PairingState.AUTH_FAILED -> "认证失败 · 重新配对"
                else -> "离线 · 点击重连"
            },
            style = MonoSmallStyle.copy(fontSize = 10.sp, color = if (active) BreezeTheme.colors.action else BreezeTheme.colors.onSurfaceVariant),
            maxLines = 1,
        )
    }
}

@Composable
private fun LinkStrip(
    ui: BreezeUiState,
    availability: DerivedAvailability,
    onGoWifi: () -> Unit,
    onGoKeyboard: () -> Unit,
    onGoHosts: () -> Unit,
) {
    val network = ui.network
    val hid = ui.input.physicalHid
    HbCard(
        modifier = Modifier.fillMaxWidth(),
        padding = PaddingValues(horizontal = 6.dp, vertical = 10.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            LinkCell(
                modifier = Modifier.weight(1f),
                icon = if (network is NetworkState.Connected) Icons.Rounded.Wifi else Icons.Rounded.WifiOff,
                title = "Wi-Fi",
                value = when (network) {
                    is NetworkState.Connected -> network.ssid
                    is NetworkState.Failed -> "连接失败"
                    else -> "未配置"
                },
                tint = if (network is NetworkState.Connected) BreezeTheme.colors.successText else BreezeTheme.colors.warningText,
                onClick = onGoWifi,
            )
            LinkCell(
                modifier = Modifier.weight(1f),
                icon = Icons.Rounded.Keyboard,
                title = "键盘",
                value = (hid as? PhysicalHidState.Connected)?.deviceName ?: "未连接",
                tint = if (hid is PhysicalHidState.Connected) BreezeTheme.colors.successText else BreezeTheme.colors.muted,
                onClick = onGoKeyboard,
            )
            LinkCell(
                modifier = Modifier.weight(1f),
                icon = Icons.Rounded.Devices,
                title = "远程文字",
                value = when {
                    !availability.canSendRemoteTextNow -> "等待目标"
                    ui.input.remoteText.supported -> "可用"
                    else -> "固件不支持"
                },
                tint = if (availability.canSendRemoteTextNow) BreezeTheme.colors.successText else BreezeTheme.colors.muted,
                onClick = onGoKeyboard,
            )
        }
    }
}

@Composable
private fun LinkCell(
    modifier: Modifier,
    icon: androidx.compose.ui.graphics.vector.ImageVector,
    title: String,
    value: String,
    tint: Color,
    onClick: () -> Unit,
) {
    Row(
        modifier = modifier.clip(RoundedCornerShape(10.dp)).clickable(onClick = onClick).padding(horizontal = 8.dp, vertical = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Icon(icon, contentDescription = null, tint = tint, modifier = Modifier.size(18.dp))
        Spacer(Modifier.width(6.dp))
        Column(modifier = Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.onSurfaceVariant, fontSize = 10.sp))
            Text(
                value,
                style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurface, fontSize = 11.sp),
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
        }
    }
}
