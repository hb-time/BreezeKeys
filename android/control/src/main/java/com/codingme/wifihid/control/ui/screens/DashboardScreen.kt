package com.codingme.wifihid.control.ui.screens

import androidx.compose.foundation.Canvas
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
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.ArrowForward
import androidx.compose.material.icons.rounded.ChevronRight
import androidx.compose.material.icons.rounded.Devices
import androidx.compose.material.icons.rounded.Fullscreen
import androidx.compose.material.icons.rounded.Keyboard
import androidx.compose.material.icons.rounded.Lock
import androidx.compose.material.icons.rounded.Warning
import androidx.compose.material.icons.rounded.Wifi
import androidx.compose.material.icons.rounded.WifiOff
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.codingme.wifihid.control.model.DeviceState
import com.codingme.wifihid.control.model.HostEntry
import com.codingme.wifihid.control.model.HostOp
import com.codingme.wifihid.control.model.KeyboardPhase
import com.codingme.wifihid.control.model.MainState
import com.codingme.wifihid.control.model.WifiPhase
import com.codingme.wifihid.control.ui.components.HbCard
import com.codingme.wifihid.control.ui.components.IconBadge
import com.codingme.wifihid.control.ui.components.MiniButton
import com.codingme.wifihid.control.ui.components.PillBadge
import com.codingme.wifihid.control.ui.components.PrimaryButton
import com.codingme.wifihid.control.ui.components.PulseDot
import com.codingme.wifihid.control.ui.components.SectionLabel
import com.codingme.wifihid.control.ui.components.SignalBars
import com.codingme.wifihid.control.ui.components.TopBarBrand
import com.codingme.wifihid.control.ui.theme.FredokaFamily
import com.codingme.wifihid.control.ui.theme.HbColors
import com.codingme.wifihid.control.ui.theme.JakartaFamily
import com.codingme.wifihid.control.ui.theme.MonoSmallStyle
import com.codingme.wifihid.control.ui.theme.NotoScFamily

/**
 * Page 2 — Dashboard.
 * Top bar (HB mark, BLE capsule, settings) + dark charcoal hero with orange
 * diagonal geometry showing the device main state S1 / S1 variant / S2 / S3,
 * then Wi-Fi, keyboard and active-host cards plus the quick-switch strip.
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
    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 20.dp),
    ) {
        TopBarBrand(
            link = state.ble,
            onCapsuleClick = onCapsuleClick,
            onSettingsClick = onSettings,
        )

        HeroCard(
            state = state,
            onGoWifi = onGoWifi,
            onGoKeyboard = onGoKeyboard,
            onGoHostsDiscover = onGoHostsDiscover,
            onGoHostsManage = onGoHostsManage,
        )

        Spacer(Modifier.height(18.dp))
        SectionLabel("核心状态")
        Spacer(Modifier.height(10.dp))

        WifiStatusCard(state = state, onClick = onGoWifi)
        Spacer(Modifier.height(10.dp))
        KeyboardStatusCard(state = state, onClick = onGoKeyboard)
        Spacer(Modifier.height(10.dp))
        ActiveHostCard(
            state = state,
            onGoHostsDiscover = onGoHostsDiscover,
            onGoHostsManage = onGoHostsManage,
        )

        Spacer(Modifier.height(18.dp))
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
                        Icon(
                            imageVector = Icons.Rounded.Fullscreen,
                            contentDescription = "横屏快速切换面板",
                            tint = HbColors.BrandOrange,
                            modifier = Modifier.size(15.dp),
                        )
                        Spacer(Modifier.width(4.dp))
                        Text(
                            "全屏面板",
                            style = MaterialTheme.typography.labelMedium.copy(
                                color = HbColors.BrandOrange,
                                fontWeight = FontWeight.Bold,
                            ),
                        )
                    }
                    Spacer(Modifier.width(10.dp))
                    Row(
                        modifier = Modifier
                            .clip(RoundedCornerShape(8.dp))
                            .clickable(onClick = onGoHostsManage)
                            .padding(horizontal = 6.dp, vertical = 2.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Text("管理主机", style = MaterialTheme.typography.labelMedium.copy(color = HbColors.BrandOrange, fontWeight = FontWeight.Bold))
                        Icon(Icons.Rounded.ChevronRight, contentDescription = null, tint = HbColors.BrandOrange, modifier = Modifier.size(16.dp))
                    }
                }
            },
        )
        Spacer(Modifier.height(10.dp))

        if (state.pairedHosts.isEmpty()) {
            HbCard(
                modifier = Modifier.fillMaxWidth(),
                background = HbColors.White,
                onClick = onGoHostsDiscover,
            ) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    IconBadge(
                        icon = Icons.Rounded.Devices,
                        tint = HbColors.BrandOrange,
                        background = HbColors.OrangeWash,
                        size = 40.dp,
                        iconSize = 20.dp,
                        corner = 12.dp,
                    )
                    Spacer(Modifier.width(10.dp))
                    Column(Modifier.weight(1f)) {
                        Text("还没有已配对主机", style = MaterialTheme.typography.titleSmall, color = HbColors.Charcoal)
                        Text(
                            "去发现局域网里的手机桥接或 PC 目标 →",
                            style = MaterialTheme.typography.bodySmall.copy(color = HbColors.Graphite),
                        )
                    }
                }
            }
        } else {
            LazyRow(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                items(state.pairedHosts.sortedBy { it.index }, key = { it.index }) { host ->
                    QuickSwitchCard(host = host, onClick = { if (host.op == null) onUseHost(host.index) })
                }
            }
        }

        Spacer(Modifier.height(110.dp))
    }
}

@Composable
private fun HeroCard(
    state: DeviceState,
    onGoWifi: () -> Unit,
    onGoKeyboard: () -> Unit,
    onGoHostsDiscover: () -> Unit,
    onGoHostsManage: () -> Unit,
) {
    val main = state.mainState
    val active = state.activeHost
    val keyboardName = state.keyboard.name ?: "BLE 键盘"
    val guide = when (main) {
        MainState.S1 -> main.guide
        MainState.S1_KEYBOARD -> "键盘 $keyboardName 已连接；完成 2.4G Wi-Fi 配网后即可转发输入"
        MainState.S2 -> if (active != null) {
            "已连接 ${active.name}，但尚未连接 BLE 键盘：当前无输入源"
        } else {
            "网络已就绪，连接 BLE 键盘后即可输入并切换主机"
        }
        MainState.S3 -> if (active != null) {
            "$keyboardName → ${active.name} · 加密会话在线，触控板可移动指针"
        } else {
            "键盘已就绪；请先发现并连接一台主机"
        }
    }
    val ctaText: String
    val ctaAction: () -> Unit
    val secondaryText: String?
    val secondaryAction: (() -> Unit)?
    when (main) {
        MainState.S1 -> {
            ctaText = "开始配网"; ctaAction = onGoWifi; secondaryText = "先连接键盘"; secondaryAction = onGoKeyboard
        }
        MainState.S1_KEYBOARD -> {
            ctaText = "继续配网"; ctaAction = onGoWifi; secondaryText = "查看键盘"; secondaryAction = onGoKeyboard
        }
        MainState.S2 -> {
            ctaText = "连接 BLE 键盘"; ctaAction = onGoKeyboard; secondaryText = "去发现主机"; secondaryAction = onGoHostsDiscover
        }
        MainState.S3 -> {
            ctaText = "切换主机"; ctaAction = onGoHostsManage; secondaryText = null; secondaryAction = null
        }
    }

    val shape = RoundedCornerShape(26.dp)
    Box(
        modifier = Modifier
            .fillMaxWidth()
            .clip(shape)
            .background(HbColors.Charcoal),
    ) {
        // Crisp geometric diagonal slashes (top-right), flat colors only.
        Canvas(modifier = Modifier.matchParentSize()) {
            val w = size.width
            val h = size.height
            val slashA = Path().apply {
                moveTo(w * 0.735f, 0f)
                lineTo(w * 0.875f, 0f)
                lineTo(w * 0.665f, h * 0.56f)
                lineTo(w * 0.525f, h * 0.56f)
                close()
            }
            drawPath(slashA, HbColors.BrandOrange)
            val slashB = Path().apply {
                moveTo(w * 0.93f, 0f)
                lineTo(w * 0.985f, 0f)
                lineTo(w * 0.80f, h * 0.56f)
                lineTo(w * 0.745f, h * 0.56f)
                close()
            }
            drawPath(slashB, HbColors.OrangeLight.copy(alpha = 0.92f))
            // Small flat amber dot as a visual anchor
            drawCircle(
                color = HbColors.BrandOrange,
                radius = w * 0.018f,
                center = Offset(w * 0.915f, h * 0.73f),
            )
        }

        Column(modifier = Modifier.fillMaxWidth().padding(20.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                PillBadge(
                    text = "设备主状态 · ${main.tag}",
                    foreground = Color.White,
                    background = Color.White.copy(alpha = 0.12f),
                )
                if (state.mockMode) {
                    PillBadge(text = "演示", foreground = HbColors.OrangeLight, background = Color.White.copy(alpha = 0.10f))
                }
            }
            Spacer(Modifier.height(14.dp))
            Row(
                modifier = Modifier.fillMaxWidth(0.70f),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(
                    text = main.code,
                    fontFamily = FredokaFamily,
                    fontWeight = FontWeight.Bold,
                    fontSize = 46.sp,
                    lineHeight = 48.sp,
                    color = Color.White,
                )
                Spacer(Modifier.width(12.dp))
                Column(Modifier.weight(1f)) {
                    Text(
                        text = main.title,
                        fontFamily = NotoScFamily,
                        fontWeight = FontWeight.Bold,
                        fontSize = 15.sp,
                        lineHeight = 20.sp,
                        color = Color.White,
                    )
                    Spacer(Modifier.height(4.dp))
                    Text(
                        text = guide,
                        fontFamily = NotoScFamily,
                        fontWeight = FontWeight.Normal,
                        fontSize = 11.sp,
                        lineHeight = 16.sp,
                        color = Color.White.copy(alpha = 0.72f),
                    )
                }
            }
            Spacer(Modifier.height(18.dp))
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                PrimaryButton(
                    text = ctaText,
                    onClick = ctaAction,
                    icon = Icons.AutoMirrored.Rounded.ArrowForward,
                    height = 44.dp,
                )
                if (secondaryText != null && secondaryAction != null) {
                    Text(
                        text = secondaryText,
                        modifier = Modifier
                            .clip(RoundedCornerShape(10.dp))
                            .clickable(onClick = secondaryAction)
                            .padding(horizontal = 8.dp, vertical = 10.dp),
                        style = MaterialTheme.typography.labelMedium.copy(color = Color.White.copy(alpha = 0.86f), fontWeight = FontWeight.SemiBold),
                    )
                }
            }
        }
    }
}

@Composable
private fun WifiStatusCard(state: DeviceState, onClick: () -> Unit) {
    val wifi = state.wifi
    val (tint, bg, pillFg, pillBg, pillText) = when {
        wifi.connected -> WifiTuple(HbColors.Success, HbColors.SuccessBg, HbColors.Success, HbColors.SuccessBg, "已连接")
        wifi.phase == WifiPhase.Failed -> WifiTuple(HbColors.Error, HbColors.ErrorBg, HbColors.Error, HbColors.ErrorBg, "配网失败")
        wifi.provisioned -> WifiTuple(HbColors.Success, HbColors.SuccessBg, HbColors.Success, HbColors.SuccessBg, "已配网")
        else -> WifiTuple(HbColors.BrandOrange, HbColors.OrangeWash, HbColors.Warning, HbColors.WarningBg, "未配网")
    }
    HbCard(modifier = Modifier.fillMaxWidth(), onClick = onClick) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            IconBadge(
                icon = if (wifi.provisioned || wifi.connected) Icons.Rounded.Wifi else Icons.Rounded.WifiOff,
                tint = tint,
                background = bg,
            )
            Spacer(Modifier.width(12.dp))
            Column(Modifier.weight(1f)) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text("Wi-Fi 配网", style = MaterialTheme.typography.labelMedium.copy(color = HbColors.Graphite))
                    PillBadge(pillText, pillFg, pillBg, fontSize = 10)
                }
                Spacer(Modifier.height(3.dp))
                when {
                    wifi.connected -> {
                        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            Text(
                                wifi.ssid ?: "—",
                                style = MaterialTheme.typography.titleMedium.copy(fontSize = 16.sp),
                                color = HbColors.Charcoal,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                            SignalBars(rssi = wifi.rssi, height = 13.dp)
                        }
                        Spacer(Modifier.height(2.dp))
                        Text(
                            "${wifi.ip ?: "—"} · RSSI ${wifi.rssi ?: "—"} dBm",
                            style = MonoSmallStyle.copy(color = HbColors.Graphite, fontSize = 11.sp),
                            maxLines = 1,
                        )
                    }
                    wifi.phase == WifiPhase.Failed -> {
                        Text(
                            wifi.ssid ?: "上次网络",
                            style = MaterialTheme.typography.titleMedium.copy(fontSize = 16.sp),
                            color = HbColors.Charcoal,
                            maxLines = 1,
                        )
                        Text(
                            wifi.errorMessage ?: "配网失败，请重试",
                            style = MaterialTheme.typography.bodySmall.copy(color = HbColors.Error),
                            maxLines = 2,
                        )
                    }
                    wifi.provisioned -> {
                        Text(
                            wifi.ssid ?: "已保存网络",
                            style = MaterialTheme.typography.titleMedium.copy(fontSize = 16.sp),
                            color = HbColors.Charcoal,
                            maxLines = 1,
                        )
                        Text("已配网 · 尚未获取 IP", style = MaterialTheme.typography.bodySmall.copy(color = HbColors.Graphite))
                    }
                    else -> {
                        Text("未配网", style = MaterialTheme.typography.titleMedium.copy(fontSize = 16.sp), color = HbColors.Charcoal)
                        Text("设备尚未保存 2.4G Wi-Fi 凭据", style = MaterialTheme.typography.bodySmall.copy(color = HbColors.Graphite))
                    }
                }
            }
            Spacer(Modifier.width(8.dp))
            if (!wifi.provisioned || wifi.phase == WifiPhase.Failed) {
                MiniButton(text = "去配网", onClick = onClick, height = 34.dp)
            } else {
                Icon(Icons.Rounded.ChevronRight, contentDescription = null, tint = HbColors.Muted, modifier = Modifier.size(22.dp))
            }
        }
    }
}

private data class WifiTuple(
    val tint: Color,
    val bg: Color,
    val pillFg: Color,
    val pillBg: Color,
    val pillText: String,
)

@Composable
private fun KeyboardStatusCard(state: DeviceState, onClick: () -> Unit) {
    val kbd = state.keyboard
    val connected = kbd.connected
    val connecting = kbd.phase == KeyboardPhase.Connecting
    val failed = kbd.phase == KeyboardPhase.Failed
    val (tint, bg) = when {
        connected -> HbColors.Success to HbColors.SuccessBg
        connecting -> HbColors.Warning to HbColors.WarningBg
        failed -> HbColors.Error to HbColors.ErrorBg
        else -> HbColors.BrandOrange to HbColors.OrangeWash
    }
    HbCard(modifier = Modifier.fillMaxWidth(), onClick = onClick) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            IconBadge(icon = Icons.Rounded.Keyboard, tint = tint, background = bg)
            Spacer(Modifier.width(12.dp))
            Column(Modifier.weight(1f)) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text("BLE 键盘", style = MaterialTheme.typography.labelMedium.copy(color = HbColors.Graphite))
                    when {
                        connected -> PillBadge("已连接", HbColors.Success, HbColors.SuccessBg, fontSize = 10)
                        connecting -> PillBadge("连接中", HbColors.Warning, HbColors.WarningBg, fontSize = 10)
                        failed -> PillBadge("连接失败", HbColors.Error, HbColors.ErrorBg, fontSize = 10)
                        else -> PillBadge("未连接", HbColors.Graphite, HbColors.Background, fontSize = 10)
                    }
                }
                Spacer(Modifier.height(3.dp))
                when {
                    connected -> {
                        Text(
                            kbd.name ?: "BLE 键盘",
                            style = MaterialTheme.typography.titleMedium.copy(fontSize = 16.sp),
                            color = HbColors.Charcoal,
                            maxLines = 1,
                        )
                        val extra = buildList {
                            add("BLE HID")
                            kbd.battery?.let { add("电量 $it%") }
                            kbd.rssi?.let { add("RSSI $it dBm") }
                        }.joinToString(" · ")
                        Text(extra, style = MaterialTheme.typography.bodySmall.copy(color = HbColors.Graphite), maxLines = 1)
                    }
                    connecting -> {
                        Text(
                            kbd.name ?: "正在连接键盘…",
                            style = MaterialTheme.typography.titleMedium.copy(fontSize = 16.sp),
                            color = HbColors.Charcoal,
                            maxLines = 1,
                        )
                        Text("正在建立 BLE HID 连接…", style = MaterialTheme.typography.bodySmall.copy(color = HbColors.Warning))
                    }
                    failed -> {
                        Text(
                            kbd.name ?: "BLE 键盘",
                            style = MaterialTheme.typography.titleMedium.copy(fontSize = 16.sp),
                            color = HbColors.Charcoal,
                            maxLines = 1,
                        )
                        Text(
                            kbd.errorMessage ?: "连接失败，请重试",
                            style = MaterialTheme.typography.bodySmall.copy(color = HbColors.Error),
                            maxLines = 2,
                        )
                    }
                    else -> {
                        Text("未连接键盘", style = MaterialTheme.typography.titleMedium.copy(fontSize = 16.sp), color = HbColors.Charcoal)
                        Text("连接 BLE 键盘后即可向主机转发输入", style = MaterialTheme.typography.bodySmall.copy(color = HbColors.Graphite))
                    }
                }
            }
            Spacer(Modifier.width(8.dp))
            if (!connected) {
                MiniButton(text = if (failed) "重试" else "去连接", onClick = onClick, height = 34.dp)
            } else {
                Icon(Icons.Rounded.ChevronRight, contentDescription = null, tint = HbColors.Muted, modifier = Modifier.size(22.dp))
            }
        }
    }
}

@Composable
private fun ActiveHostCard(
    state: DeviceState,
    onGoHostsDiscover: () -> Unit,
    onGoHostsManage: () -> Unit,
) {
    val active = state.activeHost
    HbCard(modifier = Modifier.fillMaxWidth(), onClick = if (state.pairedCount > 0) onGoHostsManage else onGoHostsDiscover) {
        Row(verticalAlignment = Alignment.Top) {
            IconBadge(
                icon = Icons.Rounded.Devices,
                tint = if (active != null) HbColors.BrandOrange else HbColors.Graphite,
                background = if (active != null) HbColors.OrangeWash else HbColors.Background,
            )
            Spacer(Modifier.width(12.dp))
            Column(Modifier.weight(1f)) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text("当前活动主机", style = MaterialTheme.typography.labelMedium.copy(color = HbColors.Graphite))
                    if (state.mainState == MainState.S2) {
                        PillBadge("无输入源", HbColors.Warning, HbColors.WarningBg, fontSize = 10)
                    }
                }
                Spacer(Modifier.height(3.dp))
                if (active != null) {
                    Text(
                        active.name,
                        style = MaterialTheme.typography.titleMedium.copy(fontSize = 16.sp),
                        color = HbColors.Charcoal,
                        maxLines = 1,
                    )
                    Spacer(Modifier.height(2.dp))
                    Text(
                        "${active.host}:${active.port}",
                        style = MonoSmallStyle.copy(color = HbColors.Graphite, fontSize = 11.sp),
                        maxLines = 1,
                    )
                    Spacer(Modifier.height(8.dp))
                    Row(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalAlignment = Alignment.CenterVertically) {
                        PillBadge(
                            text = if (active.enc) "ChaCha20-Poly1305" else "明文 v1",
                            foreground = if (active.enc) HbColors.Success else HbColors.Graphite,
                            background = if (active.enc) HbColors.SuccessBg else HbColors.Background,
                            icon = Icons.Rounded.Lock,
                            fontSize = 10,
                        )
                        PillBadge(
                            text = "RTT ${active.rttMs ?: "—"} ms",
                            foreground = HbColors.BrandOrange,
                            background = HbColors.OrangeWash,
                            fontSize = 10,
                        )
                        PillBadge(
                            text = "在线 ${state.onlineCount}/${state.pairedCount}",
                            foreground = HbColors.Graphite,
                            background = HbColors.Background,
                            fontSize = 10,
                        )
                    }
                } else {
                    Text(
                        if (state.pairedCount == 0) "尚未配对主机" else "未选择活动主机",
                        style = MaterialTheme.typography.titleMedium.copy(fontSize = 16.sp),
                        color = HbColors.Charcoal,
                    )
                    Text(
                        if (state.pairedCount == 0) {
                            "发现局域网内的手机桥接或 PC 目标并完成配对"
                        } else {
                            "已配对 ${state.pairedCount} 台 · 在线 ${state.onlineCount} 台"
                        },
                        style = MaterialTheme.typography.bodySmall.copy(color = HbColors.Graphite),
                    )
                }
            }
            Spacer(Modifier.width(8.dp))
            if (active == null) {
                MiniButton(
                    text = if (state.pairedCount == 0) "去发现" else "去切换",
                    onClick = if (state.pairedCount == 0) onGoHostsDiscover else onGoHostsManage,
                    height = 34.dp,
                )
            } else {
                Icon(Icons.Rounded.ChevronRight, contentDescription = null, tint = HbColors.Muted, modifier = Modifier.size(22.dp))
            }
        }
        if (state.mainState == MainState.S2) {
            Spacer(Modifier.height(12.dp))
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(12.dp))
                    .background(HbColors.WarningBg)
                    .padding(horizontal = 10.dp, vertical = 8.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                Icon(Icons.Rounded.Warning, contentDescription = null, tint = HbColors.Warning, modifier = Modifier.size(15.dp))
                Text(
                    "无输入源：尚未连接 BLE 键盘，按键与触控板输入不会转发",
                    style = MaterialTheme.typography.bodySmall.copy(color = HbColors.Warning, fontWeight = FontWeight.Medium, fontSize = 11.sp),
                )
            }
        }
    }
}

@Composable
private fun QuickSwitchCard(host: HostEntry, onClick: () -> Unit) {
    val shape = RoundedCornerShape(18.dp)
    val active = host.active && host.connected
    val bg = when {
        active -> HbColors.OrangeWash
        host.connected -> HbColors.White
        else -> Color(0xFFF1F1F4)
    }
    val border = when {
        active -> HbColors.BrandOrange
        host.connected -> HbColors.Border
        else -> HbColors.Border.copy(alpha = 0.7f)
    }
    Column(
        modifier = Modifier
            .width(158.dp)
            .clip(shape)
            .background(bg)
            .border(if (active) 2.dp else 1.dp, border, shape)
            .clickable(onClick = onClick)
            .padding(horizontal = 12.dp, vertical = 12.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            when {
                active -> PulseDot(color = HbColors.BrandOrange, size = 8.dp)
                host.connected -> Box(Modifier.size(8.dp).clip(CircleShape).background(HbColors.Success))
                host.authFailed -> Box(Modifier.size(8.dp).clip(CircleShape).background(HbColors.Warning))
                else -> Box(Modifier.size(8.dp).clip(CircleShape).background(HbColors.Muted))
            }
            Text(
                text = host.name,
                fontFamily = NotoScFamily,
                fontWeight = FontWeight.Bold,
                fontSize = 14.sp,
                color = if (host.connected) HbColors.Charcoal else HbColors.Muted,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f),
            )
        }
        Spacer(Modifier.height(5.dp))
        Text(
            text = host.endpoint,
            style = MonoSmallStyle.copy(color = if (host.connected) HbColors.Graphite else HbColors.Muted, fontSize = 10.sp),
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
        )
        Spacer(Modifier.height(8.dp))
        when {
            host.op != null -> Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(5.dp)) {
                CircularProgressIndicator(modifier = Modifier.size(11.dp), color = HbColors.BrandOrange, strokeWidth = 1.8.dp)
                Text(host.op.label, style = MaterialTheme.typography.labelSmall.copy(color = HbColors.BrandOrange, fontSize = 11.sp))
            }
            active -> Text(
                "活动主机",
                fontFamily = JakartaFamily,
                fontWeight = FontWeight.SemiBold,
                fontSize = 11.sp,
                color = HbColors.BrandOrange,
            )
            host.authFailed -> Text(
                "需重新配对",
                fontFamily = JakartaFamily,
                fontWeight = FontWeight.SemiBold,
                fontSize = 11.sp,
                color = HbColors.Warning,
            )
            host.connected -> Text(
                "在线${host.rttMs?.let { " · $it ms" } ?: ""}",
                fontFamily = JakartaFamily,
                fontWeight = FontWeight.SemiBold,
                fontSize = 11.sp,
                color = HbColors.Success,
            )
            else -> Text(
                "离线 · 点击重连",
                fontFamily = JakartaFamily,
                fontWeight = FontWeight.SemiBold,
                fontSize = 11.sp,
                color = HbColors.Muted,
            )
        }
    }
}
