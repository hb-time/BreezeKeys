package com.codingme.wifihid.control.ui.screens

import com.codingme.wifihid.control.ui.theme.BreezeTheme

import androidx.activity.compose.BackHandler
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
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.ArrowForward
import androidx.compose.material.icons.rounded.Add
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.ContentPaste
import androidx.compose.material.icons.rounded.DeleteOutline
import androidx.compose.material.icons.rounded.Devices
import androidx.compose.material.icons.rounded.Error
import androidx.compose.material.icons.rounded.Fullscreen
import androidx.compose.material.icons.rounded.KeyboardArrowDown
import androidx.compose.material.icons.rounded.KeyboardArrowUp
import androidx.compose.material.icons.rounded.Lock
import androidx.compose.material.icons.rounded.QrCodeScanner
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.Search
import androidx.compose.material.icons.rounded.Sync
import androidx.compose.material.icons.rounded.Warning
import androidx.compose.material.icons.rounded.WifiOff
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalClipboardManager
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.codingme.wifihid.control.model.DeviceState
import com.codingme.wifihid.control.model.HostRow
import com.codingme.wifihid.control.model.HostTab
import com.codingme.wifihid.control.model.HostUri
import com.codingme.wifihid.control.model.PairUiState
import com.codingme.wifihid.control.model.maskPsk
import com.codingme.wifihid.control.ui.components.ConfirmDialog
import com.codingme.wifihid.control.ui.components.EmptyState
import com.codingme.wifihid.control.ui.components.HbCard
import com.codingme.wifihid.control.ui.components.IconActionButton
import com.codingme.wifihid.control.ui.components.IconBadge
import com.codingme.wifihid.control.ui.components.MiniButton
import com.codingme.wifihid.control.ui.components.PillBadge
import com.codingme.wifihid.control.ui.components.PrimaryButton
import com.codingme.wifihid.control.ui.components.PulseDot
import com.codingme.wifihid.control.ui.components.QrScannerSheet
import com.codingme.wifihid.control.ui.components.ScreenHeader
import com.codingme.wifihid.control.ui.components.SecondaryButton
import com.codingme.wifihid.control.ui.components.SectionLabel
import com.codingme.wifihid.control.ui.components.SkeletonList
import com.codingme.wifihid.control.ui.theme.HbColors
import com.codingme.wifihid.control.ui.theme.MonoSmallStyle
import com.codingme.wifihid.control.ui.theme.MonoValueStyle
import com.codingme.wifihid.control.ui.theme.NotoScFamily

/** Prefill for the pairing sheet: empty = manual entry, otherwise a discovered / paired host. */
data class PairTarget(val name: String?, val host: String, val port: Int)

/**
 * Page 5 + 6 — Host hub with two tabs:
 *  - 「发现与配对」: ESP UDP 37652 host_scan results + QR/URI or manual PSK pairing.
 *  - 「切换与管理」: online / offline groups, instant switching, connect /
 *    disconnect / re-pair / delete per host, plus the auth-failed recovery entry.
 */
@Composable
fun HostsScreen(
    state: DeviceState,
    pairState: PairUiState,
    initialTab: HostTab,
    onScan: () -> Unit,
    onPair: (host: String, port: Int, psk: String, name: String?, bus: String, enc: Boolean, autoConnect: Boolean) -> Unit,
    onConsumePairDone: () -> Unit,
    onResetPairState: () -> Unit,
    onConnect: (Int) -> Unit,
    onDisconnect: (Int) -> Unit,
    onDelete: (Int) -> Unit,
    onUse: (Int) -> Unit,
    onSwap: (from: Int, to: Int) -> Unit,
    onOpenQuickSwitch: () -> Unit,
    onGoWifi: () -> Unit,
    onSettings: () -> Unit,
) {
    var tab by rememberSaveable { mutableStateOf(initialTab) }
    var pairTarget by remember { mutableStateOf<PairTarget?>(null) }
    var deleteTarget by remember { mutableStateOf<HostRow?>(null) }
    var detailTarget by remember { mutableStateOf<HostRow?>(null) }

    // Follow explicit tab navigations (e.g. dashboard「切换主机」→ Manage, bottom tab → Discover).
    LaunchedEffect(initialTab) {
        if (tab != initialTab) tab = initialTab
    }

    LaunchedEffect(pairState.done) {
        val done = pairState.done ?: return@LaunchedEffect
        pairTarget = null
        onConsumePairDone()
        if (done.autoConnect) onConnect(done.index)
    }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 20.dp),
    ) {
        ScreenHeader(
            title = "主机",
            subtitle = "局域网发现 · 配对 · 快速切换",
            onSettings = onSettings,
        )
        Spacer(Modifier.height(12.dp))
        HostTabSwitcher(tab = tab, onSelect = { tab = it })
        Spacer(Modifier.height(16.dp))

        when (tab) {
            HostTab.Discover -> {
                DiscoverTabContent(
                    state = state,
                    onScan = onScan,
                    onGoWifi = onGoWifi,
                    onOpenPair = { target -> pairTarget = target },
                    onConnect = onConnect,
                    onDisconnect = onDisconnect,
                    onUse = onUse,
                    onDetails = { detailTarget = it },
                )
            }
            HostTab.Manage -> {
                ManageTabContent(
                    state = state,
                    onScan = onScan,
                    onOpenQuickSwitch = onOpenQuickSwitch,
                    onSwitchTab = { tab = HostTab.Discover },
                    onUse = onUse,
                    onConnect = onConnect,
                    onDisconnect = onDisconnect,
                    onDelete = { row -> deleteTarget = row },
                    onRepair = { row -> pairTarget = PairTarget(row.name, row.host, row.port) },
                    onSwap = onSwap,
                    onDetails = { detailTarget = it },
                )
            }
        }

        Spacer(Modifier.height(110.dp))
    }

    deleteTarget?.let { row ->
        ConfirmDialog(
            title = "删除主机？",
            body = "将从 ESP32-C3 主机表删除「${row.name}」（${row.endpoint}）并清除其 PSK；若它当前在线，会话会先释放再移除。",
            confirmText = "删除主机",
            danger = true,
            onConfirm = {
                val index = row.index
                deleteTarget = null
                if (index != null) onDelete(index)
            },
            onDismiss = { deleteTarget = null },
        )
    }

    detailTarget?.let { row ->
        HostDetailDialog(row = row, onClose = { detailTarget = null })
    }

    pairTarget?.let { target ->
        key(target.name, target.host, target.port) {
            HostPairSheet(
                target = target,
                pairState = pairState,
                onDismiss = {
                    if (!pairState.busy) {
                        pairTarget = null
                        onResetPairState()
                    }
                },
                onPair = onPair,
            )
        }
    }
}

@Composable
private fun HostTabSwitcher(tab: HostTab, onSelect: (HostTab) -> Unit) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(16.dp))
            .background(BreezeTheme.colors.mutedSurface)
            .padding(4.dp),
    ) {
        HostTab.entries.forEach { item ->
            val selected = item == tab
            Row(
                modifier = Modifier
                    .weight(1f)
                    .clip(RoundedCornerShape(12.dp))
                    .background(if (selected) BreezeTheme.colors.surface else Color.Transparent)
                    .clickable { onSelect(item) }
                    .padding(vertical = 10.dp),
                horizontalArrangement = Arrangement.Center,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                if (selected) {
                    Box(Modifier.size(6.dp).clip(CircleShape).background(BreezeTheme.colors.brand))
                    Spacer(Modifier.width(6.dp))
                }
                Text(
                    text = item.label,
                    fontFamily = NotoScFamily,
                    fontWeight = if (selected) FontWeight.Bold else FontWeight.Medium,
                    fontSize = 13.sp,
                    color = if (selected) BreezeTheme.colors.onSurface else BreezeTheme.colors.onSurfaceVariant,
                )
            }
        }
    }
}

// ---------------------------------------------------------------- Discover tab

@Composable
private fun DiscoverTabContent(
    state: DeviceState,
    onScan: () -> Unit,
    onGoWifi: () -> Unit,
    onOpenPair: (PairTarget) -> Unit,
    onConnect: (Int) -> Unit,
    onDisconnect: (Int) -> Unit,
    onUse: (Int) -> Unit,
    onDetails: (HostRow) -> Unit,
) {
    val rows = state.hostRows

    if (!state.wifi.connected) {
        HbCard(
            modifier = Modifier.fillMaxWidth(),
            background = BreezeTheme.colors.warningBg,
            borderColor = BreezeTheme.colors.warningText.copy(alpha = 0.25f),
            padding = PaddingValues(14.dp),
        ) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Icon(Icons.Rounded.WifiOff, contentDescription = null, tint = BreezeTheme.colors.warningText, modifier = Modifier.size(20.dp))
                Spacer(Modifier.width(10.dp))
                Column(Modifier.weight(1f)) {
                    Text("尚未配网", style = MaterialTheme.typography.titleSmall.copy(fontWeight = FontWeight.Bold), color = BreezeTheme.colors.onSurface)
                    Text(
                        "主机发现依赖 ESP32-C3 的 Wi-Fi 网络，请先完成 2.4G 配网。",
                        style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant, lineHeight = 17.sp),
                    )
                }
                Spacer(Modifier.width(8.dp))
                MiniButton(text = "去配网", onClick = onGoWifi, height = 34.dp)
            }
        }
        Spacer(Modifier.height(12.dp))
    }

    // Scan card
    HbCard(modifier = Modifier.fillMaxWidth()) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            IconBadge(
                icon = Icons.Rounded.Devices,
                tint = BreezeTheme.colors.brand,
                background = BreezeTheme.colors.activeSurface,
                size = 46.dp,
                iconSize = 22.dp,
            )
            Spacer(Modifier.width(12.dp))
            Column(Modifier.weight(1f)) {
                Text("局域网主机", style = MaterialTheme.typography.titleMedium.copy(fontSize = 16.sp), color = BreezeTheme.colors.onSurface)
                Text("UDP 37652 发现 · 去重展示", style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant))
            }
            Spacer(Modifier.width(8.dp))
            MiniButton(
                text = if (state.hostScanning) "发现中…" else "扫描局域网",
                onClick = onScan,
                loading = state.hostScanning,
                enabled = state.wifi.connected,
                icon = Icons.Rounded.Search,
                height = 36.dp,
            )
        }
        Spacer(Modifier.height(10.dp))
        Text(
            "发现基于 WHID-DISC/1 广播：请确保手机桥接 App 已启动服务或 PC 目标 serve 正在运行，并与 ESP32-C3 处于同一局域网。",
            style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted, lineHeight = 15.sp),
        )
    }
    Spacer(Modifier.height(10.dp))
    SecondaryButton(
        text = "扫码 / 粘贴 URI · 手动 PSK 配对",
        onClick = { onOpenPair(PairTarget(null, "", 37650)) },
        modifier = Modifier.fillMaxWidth(),
        icon = Icons.Rounded.QrCodeScanner,
        height = 46.dp,
    )

    Spacer(Modifier.height(16.dp))

    when {
        state.hostScanning && rows.isEmpty() -> {
            SectionLabel("局域网主机")
            Spacer(Modifier.height(10.dp))
            SkeletonList(rows = 3)
        }
        rows.isNotEmpty() -> {
            SectionLabel("局域网主机 · ${rows.size}")
            if (state.hostScanning) {
                Spacer(Modifier.height(8.dp))
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    CircularProgressIndicator(modifier = Modifier.size(12.dp), color = BreezeTheme.colors.brand, strokeWidth = 2.dp)
                    Text("正在发现局域网广播…", style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.brand))
                }
            } else if (state.hostScanDone && state.discoveredHosts.isEmpty()) {
                Spacer(Modifier.height(8.dp))
                Text(
                    "本次扫描未发现新的主机；已配对主机仍列在下方。",
                    style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted),
                )
            }
            Spacer(Modifier.height(10.dp))
            Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                rows.forEach { row ->
                    key(row.key) {
                        HostCard(
                            row = row,
                            manage = false,
                            onUse = { row.index?.let(onUse) },
                            onConnect = { row.index?.let(onConnect) },
                            onDisconnect = { row.index?.let(onDisconnect) },
                            onDelete = {},
                            onRepair = { onOpenPair(PairTarget(row.name, row.host, row.port)) },
                            onPair = { onOpenPair(PairTarget(row.name, row.host, row.port)) },
                            onDetails = { onDetails(row) },
                        )
                    }
                }
            }
        }
        state.hostScanDone -> {
            HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(8.dp)) {
                EmptyState(
                    icon = Icons.Rounded.Devices,
                    title = "未发现局域网主机",
                    body = "请确认：\n· 手机桥接 App 已启动服务，或 PC 目标 serve 正在运行\n· 两端与 ESP32-C3 在同一局域网\n· 防火墙已放行 UDP 37652",
                    actionText = "重新扫描",
                    onAction = onScan,
                )
            }
        }
        else -> {
            HbCard(modifier = Modifier.fillMaxWidth()) {
                Text(
                    "点击「扫描局域网」发现手机桥接 / PC 目标主机；也可以直接扫码或粘贴配对 URI。",
                    style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant, lineHeight = 18.sp),
                )
            }
        }
    }
}

// ---------------------------------------------------------------- Manage tab

@Composable
private fun ManageTabContent(
    state: DeviceState,
    onScan: () -> Unit,
    onOpenQuickSwitch: () -> Unit,
    onSwitchTab: () -> Unit,
    onUse: (Int) -> Unit,
    onConnect: (Int) -> Unit,
    onDisconnect: (Int) -> Unit,
    onDelete: (HostRow) -> Unit,
    onRepair: (HostRow) -> Unit,
    onSwap: (from: Int, to: Int) -> Unit,
    onDetails: (HostRow) -> Unit,
) {
    val pairedRows = state.hostRows.filter { it.paired }
    val online = pairedRows.filter { it.connected }.sortedByDescending { it.active }
    val offline = pairedRows.filter { !it.connected }.sortedBy { it.index ?: 0 }

    if (pairedRows.isEmpty()) {
        HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(8.dp)) {
            EmptyState(
                icon = Icons.Rounded.Devices,
                title = "还没有已配对主机",
                body = "先在「发现与配对」扫描局域网主机，\n再通过扫码 URI 或 64 位 PSK 完成配对。",
                actionText = "去发现主机",
                onAction = onSwitchTab,
                actionIcon = Icons.AutoMirrored.Rounded.ArrowForward,
            )
        }
        return
    }

    // Summary hero strip (charcoal with a small orange slash)
    val active = state.activeHost
    Box(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(20.dp))
            .background(MaterialTheme.colorScheme.inverseSurface),
    ) {
        Box(
            modifier = Modifier
                .align(Alignment.TopEnd)
                .width(54.dp)
                .height(10.dp)
                .background(BreezeTheme.colors.brand),
        )
        Column(Modifier.fillMaxWidth().padding(16.dp)) {
            Row(verticalAlignment = Alignment.Top) {
                Column(Modifier.weight(1f)) {
                    Text(
                        "当前活动主机",
                        style = MaterialTheme.typography.labelSmall.copy(color = MaterialTheme.colorScheme.inverseOnSurface.copy(alpha = 0.6f), letterSpacing = 0.6.sp),
                    )
                    Spacer(Modifier.height(3.dp))
                    Text(
                        active?.name ?: "未选择",
                        style = MaterialTheme.typography.titleLarge.copy(fontSize = 21.sp),
                        color = MaterialTheme.colorScheme.inverseOnSurface,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                    Text(
                        if (active != null) {
                            "${active.endpoint} · RTT ${active.rttMs ?: "—"} ms · ${if (active.enc) "ChaCha20-Poly1305" else "明文 v1"}"
                        } else {
                            "点击下方在线主机即可瞬时切换"
                        },
                        style = MonoSmallStyle.copy(color = MaterialTheme.colorScheme.inverseOnSurface.copy(alpha = 0.68f), fontSize = 10.sp),
                        maxLines = 2,
                    )
                }
                Spacer(Modifier.width(8.dp))
                Column(horizontalAlignment = Alignment.End, verticalArrangement = Arrangement.spacedBy(5.dp)) {
                    PillBadge("在线 ${online.size}", BreezeTheme.colors.successText, BreezeTheme.colors.successBg, dot = true, fontSize = 10)
                    PillBadge("离线 ${offline.size}", BreezeTheme.colors.onSurfaceVariant, BreezeTheme.colors.surface, fontSize = 10)
                }
            }
        }
    }

    Spacer(Modifier.height(12.dp))
    SecondaryButton(
        text = "打开横屏快速切换面板",
        onClick = onOpenQuickSwitch,
        modifier = Modifier.fillMaxWidth(),
        icon = Icons.Rounded.Fullscreen,
    )
    Spacer(Modifier.height(16.dp))
    if (online.isNotEmpty()) {
        SectionLabel("在线主机 · ${online.size}")
        Spacer(Modifier.height(10.dp))
        Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
            online.forEach { row ->
                key(row.key) {
                    HostCard(
                        row = row,
                        manage = true,
                        onUse = { row.index?.let(onUse) },
                        onConnect = { row.index?.let(onConnect) },
                        onDisconnect = { row.index?.let(onDisconnect) },
                        onDelete = { onDelete(row) },
                        onRepair = { onRepair(row) },
                        onPair = { onRepair(row) },
                        onDetails = { onDetails(row) },
                    )
                }
            }
        }
        Spacer(Modifier.height(16.dp))
    }
    if (offline.isNotEmpty()) {
        SectionLabel("离线主机 · ${offline.size}")
        Spacer(Modifier.height(10.dp))
        Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
            offline.forEach { row ->
                key(row.key) {
                    HostCard(
                        row = row,
                        manage = true,
                        onUse = { row.index?.let(onUse) },
                        onConnect = { row.index?.let(onConnect) },
                        onDisconnect = { row.index?.let(onDisconnect) },
                        onDelete = { onDelete(row) },
                        onRepair = { onRepair(row) },
                        onPair = { onRepair(row) },
                        onDetails = { onDetails(row) },
                    )
                }
            }
        }
        Spacer(Modifier.height(12.dp))
        SecondaryButton(
            text = if (state.hostScanning) "正在扫描局域网…" else "扫描局域网主机",
            onClick = onScan,
            modifier = Modifier.fillMaxWidth(),
            icon = Icons.Rounded.Search,
            loading = state.hostScanning,
            enabled = state.wifi.connected,
        )
    }

    Spacer(Modifier.height(16.dp))
    HostOrderSection(rows = pairedRows.sortedBy { it.index ?: 0 }, onSwap = onSwap)
}

@Composable
private fun HostOrderSection(rows: List<HostRow>, onSwap: (from: Int, to: Int) -> Unit) {
    SectionLabel("主机顺序 · 贴边/分区")
    Spacer(Modifier.height(6.dp))
    Text(
        "贴边、分区和快速切换面板都按这个顺序。上移/下移会与相邻主机交换槽位，当前活动目标不变。",
        style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.muted),
    )
    Spacer(Modifier.height(10.dp))
    HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(horizontal = 12.dp, vertical = 6.dp)) {
        rows.forEachIndexed { pos, row ->
            val index = row.index ?: return@forEachIndexed
            val prev = rows.getOrNull(pos - 1)?.index
            val next = rows.getOrNull(pos + 1)?.index
            Row(
                modifier = Modifier.fillMaxWidth().padding(vertical = 5.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(
                    (pos + 1).toString().padStart(2, '0'),
                    style = MonoSmallStyle.copy(fontSize = 11.sp, color = BreezeTheme.colors.muted),
                    modifier = Modifier.width(26.dp),
                )
                Column(Modifier.weight(1f)) {
                    Text(
                        row.name,
                        style = MaterialTheme.typography.bodyMedium,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                    Text(
                        row.endpoint,
                        style = MonoSmallStyle.copy(fontSize = 10.sp, color = BreezeTheme.colors.muted),
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                }
                if (row.active && row.connected) {
                    Text(
                        "活动",
                        style = MaterialTheme.typography.labelSmall.copy(
                            color = BreezeTheme.colors.brand,
                            fontSize = 10.sp,
                        ),
                        modifier = Modifier.padding(end = 2.dp),
                    )
                }
                IconButton(
                    onClick = { prev?.let { onSwap(index, it) } },
                    enabled = prev != null,
                    modifier = Modifier.size(32.dp),
                ) {
                    Icon(
                        Icons.Rounded.KeyboardArrowUp,
                        contentDescription = "上移",
                        modifier = Modifier.size(20.dp),
                    )
                }
                IconButton(
                    onClick = { next?.let { onSwap(index, it) } },
                    enabled = next != null,
                    modifier = Modifier.size(32.dp),
                ) {
                    Icon(
                        Icons.Rounded.KeyboardArrowDown,
                        contentDescription = "下移",
                        modifier = Modifier.size(20.dp),
                    )
                }
            }
        }
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun HostCard(
    row: HostRow,
    manage: Boolean,
    onUse: () -> Unit,
    onConnect: () -> Unit,
    onDisconnect: () -> Unit,
    onDelete: () -> Unit,
    onRepair: () -> Unit,
    onPair: () -> Unit,
    onDetails: () -> Unit,
) {
    val active = row.active && row.connected
    val shape = RoundedCornerShape(20.dp)
    val bg = if (active) BreezeTheme.colors.activeSurface else BreezeTheme.colors.surface
    val border = if (active) BreezeTheme.colors.brand else BreezeTheme.colors.border
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .clip(shape)
            .background(bg)
            .border(if (active) 2.dp else 1.dp, border, shape)
            .padding(14.dp),
    ) {
        Row(verticalAlignment = Alignment.Top) {
            IconBadge(
                icon = Icons.Rounded.Devices,
                tint = when {
                    active -> BreezeTheme.colors.action
                    row.connected -> BreezeTheme.colors.onSurface
                    !row.paired -> BreezeTheme.colors.indicator
                    else -> BreezeTheme.colors.muted
                },
                background = when {
                    active -> BreezeTheme.colors.surface
                    !row.paired -> BreezeTheme.colors.activeSurface
                    else -> BreezeTheme.colors.background
                },
                size = 44.dp,
                iconSize = 21.dp,
            )
            Spacer(Modifier.width(12.dp))
            Column(Modifier.weight(1f)) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text(
                        text = row.name,
                        style = MaterialTheme.typography.titleMedium.copy(fontSize = 16.sp),
                        color = if (row.connected || !row.paired) BreezeTheme.colors.onSurface else BreezeTheme.colors.onSurfaceVariant,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                        modifier = Modifier.weight(1f, fill = false),
                    )
                    if (active) PulseDot(color = BreezeTheme.colors.brand, size = 7.dp)
                    Text(
                        "详情",
                        style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.indicator, fontWeight = FontWeight.Bold),
                        modifier = Modifier
                            .clip(RoundedCornerShape(8.dp))
                            .clickable(onClick = onDetails)
                            .padding(horizontal = 6.dp, vertical = 4.dp),
                    )
                }
                Spacer(Modifier.height(8.dp))
                FlowRow(
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    PhasePill(row)
                }
            }
        }

        if (row.authFailed) {
            Spacer(Modifier.height(10.dp))
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(12.dp))
                    .background(BreezeTheme.colors.warningBg)
                    .padding(horizontal = 10.dp, vertical = 8.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(7.dp),
            ) {
                Icon(Icons.Rounded.Warning, contentDescription = null, tint = BreezeTheme.colors.warningText, modifier = Modifier.size(15.dp))
                Text(
                    row.error ?: "认证失败：PSK 已轮换（如手机桥接服务重启），需重新配对",
                    style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.warningText, fontWeight = FontWeight.Medium, fontSize = 11.sp),
                )
            }
        } else if (!row.authFailed && row.error != null && row.op == null) {
            Spacer(Modifier.height(10.dp))
            Text(
                row.error,
                style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.errorText, fontSize = 11.sp),
            )
        }

        Spacer(Modifier.height(12.dp))
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            when {
                row.op != null -> {
                    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        CircularProgressIndicator(modifier = Modifier.size(14.dp), color = BreezeTheme.colors.brand, strokeWidth = 2.dp)
                        Text(
                            row.op.label,
                            style = MaterialTheme.typography.labelMedium.copy(color = BreezeTheme.colors.brand, fontWeight = FontWeight.Bold),
                        )
                    }
                }
                !row.paired -> {
                    MiniButton(text = "配对", onClick = onPair, primary = true, icon = Icons.Rounded.Add, height = 36.dp)
                    Text(
                        "已发现 · 尚未配对",
                        style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.onSurfaceVariant, fontSize = 11.sp),
                    )
                }
                row.authFailed -> {
                    MiniButton(text = "重新配对", onClick = onRepair, primary = true, icon = Icons.Rounded.Sync, height = 36.dp)
                    Text(
                        "需要新的 PSK",
                        style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.warningText, fontSize = 11.sp),
                    )
                }
                active -> {
                    MiniButton(text = "活动中", onClick = {}, primary = false, enabled = false, height = 36.dp)
                    if (manage) {
                        MiniButton(text = "断开", onClick = onDisconnect, primary = false, height = 36.dp)
                    }
                    Text(
                        "输入已指向此主机",
                        style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.brand, fontSize = 11.sp),
                    )
                }
                row.connected -> {
                    MiniButton(text = "切换", onClick = onUse, primary = true, height = 36.dp)
                    if (manage) {
                        MiniButton(text = "断开", onClick = onDisconnect, primary = false, height = 36.dp)
                    } else {
                        Text(
                            "在线 · 点击切换",
                            style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.successText, fontSize = 11.sp),
                        )
                    }
                }
                else -> {
                    MiniButton(text = "连接", onClick = onConnect, primary = true, height = 36.dp)
                    MiniButton(text = "重新配对", onClick = onRepair, primary = false, icon = Icons.Rounded.Sync, height = 36.dp)
                }
            }
            if (manage) {
                Spacer(Modifier.weight(1f))
                IconActionButton(
                    icon = Icons.Rounded.DeleteOutline,
                    contentDescription = "删除主机",
                    onClick = onDelete,
                    tint = BreezeTheme.colors.errorText.copy(alpha = 0.8f),
                    background = BreezeTheme.colors.surface,
                    size = 36.dp,
                    iconSize = 17.dp,
                    enabled = row.op == null,
                )
            }
        }
    }
}

@Composable
private fun PhasePill(row: HostRow) {
    when (row.phase) {
        com.codingme.wifihid.control.model.HostPhase.OnlineActive ->
            PillBadge("在线 · 活动中", BreezeTheme.colors.onSurface, BreezeTheme.colors.activeSurface, dot = true, fontSize = 10)
        com.codingme.wifihid.control.model.HostPhase.OnlineInactive ->
            PillBadge("在线", BreezeTheme.colors.successText, BreezeTheme.colors.successBg, dot = true, fontSize = 10)
        com.codingme.wifihid.control.model.HostPhase.AuthFailed ->
            PillBadge("认证失败", BreezeTheme.colors.warningText, BreezeTheme.colors.warningBg, dot = true, fontSize = 10)
        com.codingme.wifihid.control.model.HostPhase.PairedOffline ->
            PillBadge("已配对 · 离线", BreezeTheme.colors.onSurfaceVariant, BreezeTheme.colors.background, dot = true, fontSize = 10)
        com.codingme.wifihid.control.model.HostPhase.Discovered ->
            PillBadge("已发现 · 未配对", BreezeTheme.colors.brand, BreezeTheme.colors.activeSurface, fontSize = 10)
        com.codingme.wifihid.control.model.HostPhase.Undiscovered ->
            PillBadge("未发现", BreezeTheme.colors.muted, BreezeTheme.colors.background, fontSize = 10)
    }
}

// ---------------------------------------------------------------- Pairing sheet

private enum class PairMode { Uri, Manual }

@Composable
private fun hbFieldColors() = OutlinedTextFieldDefaults.colors(
    focusedBorderColor = BreezeTheme.colors.brand,
    unfocusedBorderColor = BreezeTheme.colors.border,
    disabledBorderColor = BreezeTheme.colors.border,
    focusedContainerColor = BreezeTheme.colors.surface,
    unfocusedContainerColor = BreezeTheme.colors.surface,
    disabledContainerColor = BreezeTheme.colors.background,
    cursorColor = BreezeTheme.colors.brand,
    focusedTextColor = BreezeTheme.colors.onSurface,
    unfocusedTextColor = BreezeTheme.colors.onSurface,
    focusedLabelColor = BreezeTheme.colors.brand,
    unfocusedLabelColor = BreezeTheme.colors.onSurfaceVariant,
    errorBorderColor = BreezeTheme.colors.errorText,
    errorLabelColor = BreezeTheme.colors.errorText,
)

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun HostPairSheet(
    target: PairTarget,
    pairState: PairUiState,
    onDismiss: () -> Unit,
    onPair: (host: String, port: Int, psk: String, name: String?, bus: String, enc: Boolean, autoConnect: Boolean) -> Unit,
) {
    val sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)
    val clipboard = LocalClipboardManager.current

    var mode by remember { mutableStateOf(PairMode.Uri) }
    var showQr by remember { mutableStateOf(false) }
    var showDiscard by remember { mutableStateOf(false) }
    var uriText by remember { mutableStateOf("") }

    var host by remember { mutableStateOf(target.host) }
    var name by remember { mutableStateOf(target.name.orEmpty()) }
    var portText by remember { mutableStateOf(target.port.toString()) }
    var psk by remember { mutableStateOf("") }
    var enc by remember { mutableStateOf(true) }
    var bus by remember { mutableStateOf("virtual") }

    val parsedResult = remember(uriText) { if (uriText.isBlank()) null else HostUri.parse(uriText) }
    val parsed = parsedResult?.getOrNull()
    val uriError = if (uriText.isNotBlank() && parsed == null) {
        parsedResult?.exceptionOrNull()?.message ?: "URI 解析失败"
    } else {
        null
    }
    val pskValid = HostUri.isValidPsk(psk)
    val portValid = HostUri.isValidPort(portText)
    val manualValid = host.isNotBlank() && portValid && pskValid
    val busy = pairState.busy
    val hasDraft = !busy && (
        uriText.isNotBlank() ||
            psk.isNotBlank() ||
            (
                mode == PairMode.Manual &&
                    (
                        host != target.host ||
                            portText != target.port.toString() ||
                            name != target.name.orEmpty()
                        )
                )
        )

    BackHandler(enabled = hasDraft) { showDiscard = true }

    ModalBottomSheet(
        onDismissRequest = {
            if (!busy) {
                if (hasDraft) showDiscard = true else onDismiss()
            }
        },
        sheetState = sheetState,
        containerColor = BreezeTheme.colors.surface,
        shape = RoundedCornerShape(topStart = 28.dp, topEnd = 28.dp),
        dragHandle = { androidx.compose.material3.BottomSheetDefaults.DragHandle(color = BreezeTheme.colors.border) },
    ) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 20.dp)
                .padding(bottom = 24.dp)
                .imePadding()
                .verticalScroll(rememberScrollState()),
        ) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                IconBadge(
                    icon = Icons.Rounded.Devices,
                    tint = BreezeTheme.colors.brand,
                    background = BreezeTheme.colors.activeSurface,
                    size = 42.dp,
                    iconSize = 21.dp,
                )
                Spacer(Modifier.width(12.dp))
                Column(Modifier.weight(1f)) {
                    Text("配对主机", style = MaterialTheme.typography.headlineMedium.copy(fontSize = 22.sp), color = BreezeTheme.colors.onSurface)
                    Text(
                        if (target.host.isNotBlank()) {
                            "${target.name ?: target.host} · ${target.host}:${target.port}"
                        } else {
                            "扫码 / 粘贴 URI（推荐）或手动输入 64 位 PSK"
                        },
                        style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant),
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                }
            }

            Spacer(Modifier.height(14.dp))
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(14.dp))
                    .background(BreezeTheme.colors.mutedSurface)
                    .padding(4.dp),
            ) {
                PairModeTab(
                    label = "扫码 / 粘贴 URI",
                    selected = mode == PairMode.Uri,
                    modifier = Modifier.weight(1f),
                    onClick = { mode = PairMode.Uri },
                )
                PairModeTab(
                    label = "手动输入 PSK",
                    selected = mode == PairMode.Manual,
                    modifier = Modifier.weight(1f),
                    onClick = { mode = PairMode.Manual },
                )
            }

            if (mode == PairMode.Uri) {
                Spacer(Modifier.height(8.dp))
                Text(
                    "方式 ① 推荐：自动解析 host / port / psk / bus / enc",
                    style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted),
                )
                Spacer(Modifier.height(12.dp))
                SecondaryButton(
                    text = "打开相机扫码",
                    onClick = { showQr = true },
                    modifier = Modifier.fillMaxWidth(),
                    icon = Icons.Rounded.QrCodeScanner,
                    height = 48.dp,
                    contentColor = BreezeTheme.colors.brand,
                    borderColor = BreezeTheme.colors.brand.copy(alpha = 0.4f),
                    background = BreezeTheme.colors.activeSurface,
                )
                Spacer(Modifier.height(10.dp))
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Box(Modifier.weight(1f).height(1.dp).background(BreezeTheme.colors.border))
                    Text("  或粘贴 URI  ", style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted))
                    Box(Modifier.weight(1f).height(1.dp).background(BreezeTheme.colors.border))
                }
                Spacer(Modifier.height(10.dp))
                OutlinedTextField(
                    value = uriText,
                    onValueChange = { uriText = it },
                    modifier = Modifier.fillMaxWidth(),
                    minLines = 3,
                    maxLines = 5,
                    textStyle = MonoSmallStyle.copy(color = BreezeTheme.colors.onSurface, fontSize = 12.sp),
                    placeholder = {
                        Text(
                            "wifihid://192.168.2.204:37650/?psk=<64位hex>&bus=virtual&enc=1",
                            style = MonoSmallStyle.copy(color = BreezeTheme.colors.muted, fontSize = 11.sp),
                        )
                    },
                    trailingIcon = {
                        IconButton(onClick = {
                            val text = clipboard.getText()?.text
                            if (!text.isNullOrBlank()) uriText = text.trim()
                        }) {
                            Icon(Icons.Rounded.ContentPaste, contentDescription = "粘贴", tint = BreezeTheme.colors.onSurfaceVariant)
                        }
                    },
                    shape = RoundedCornerShape(14.dp),
                    colors = hbFieldColors(),
                )
                if (uriError != null) {
                    Spacer(Modifier.height(6.dp))
                    Text(
                        "URI 无效：$uriError",
                        style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.errorText, fontWeight = FontWeight.Medium),
                    )
                }
                if (parsed != null) {
                    Spacer(Modifier.height(10.dp))
                    Column(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(14.dp))
                            .background(BreezeTheme.colors.successBg)
                            .border(1.dp, BreezeTheme.colors.successText.copy(alpha = 0.3f), RoundedCornerShape(14.dp))
                            .padding(12.dp),
                        verticalArrangement = Arrangement.spacedBy(6.dp),
                    ) {
                        Row(verticalAlignment = Alignment.CenterVertically) {
                            Icon(Icons.Rounded.CheckCircle, contentDescription = null, tint = BreezeTheme.colors.successText, modifier = Modifier.size(15.dp))
                            Spacer(Modifier.width(5.dp))
                            Text(
                                "已识别配对 URI",
                                style = MaterialTheme.typography.labelMedium.copy(color = BreezeTheme.colors.successText, fontWeight = FontWeight.Bold),
                            )
                        }
                        ParsedLine("主机", "${parsed.host}:${parsed.port}")
                        ParsedLine("PSK", maskPsk(parsed.psk))
                        ParsedLine("总线", parsed.bus)
                        Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                            PillBadge(if (parsed.enc) "enc=1 · 加密会话" else "未带 enc=1 · 明文 v1", if (parsed.enc) BreezeTheme.colors.successText else BreezeTheme.colors.warningText, BreezeTheme.colors.surface, fontSize = 10)
                            parsed.name?.let { PillBadge("name=$it", BreezeTheme.colors.onSurfaceVariant, BreezeTheme.colors.surface, fontSize = 10) }
                        }
                    }
                } else if (parsed == null && uriText.isBlank()) {
                    Spacer(Modifier.height(8.dp))
                    Text(
                        "示例：wifihid://192.168.2.204:37650/?psk=<64 位 hex>&bus=virtual&enc=1\n可从手机桥接 App 二维码或 PC 目标 serve 输出中获取。",
                        style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted, lineHeight = 15.sp),
                    )
                }

                PairErrorStrip(pairState.error)

                Spacer(Modifier.height(16.dp))
                Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    PrimaryButton(
                        text = "配对并连接",
                        onClick = {
                            parsed?.let {
                                onPair(it.host, it.port, it.psk, it.name ?: target.name, it.bus, it.enc, true)
                            }
                        },
                        modifier = Modifier.weight(1f),
                        enabled = parsed != null && !busy,
                        loading = busy,
                        height = 48.dp,
                    )
                    SecondaryButton(
                        text = "仅配对",
                        onClick = {
                            parsed?.let {
                                onPair(it.host, it.port, it.psk, it.name ?: target.name, it.bus, it.enc, false)
                            }
                        },
                        modifier = Modifier.weight(1f),
                        enabled = parsed != null && !busy,
                        height = 48.dp,
                    )
                }
            } else {
                Spacer(Modifier.height(8.dp))
                Text(
                    "方式 ② 手动：在手机桥接 App 或 PC 目标 serve 输出中复制 64 位十六进制 PSK",
                    style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted, lineHeight = 15.sp),
                )
                Spacer(Modifier.height(12.dp))
                Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    OutlinedTextField(
                        value = host,
                        onValueChange = { host = it.trim() },
                        modifier = Modifier.weight(1.5f),
                        label = { Text("主机 / IP") },
                        placeholder = { Text("192.168.2.204", color = BreezeTheme.colors.muted) },
                        singleLine = true,
                        shape = RoundedCornerShape(14.dp),
                        colors = hbFieldColors(),
                    )
                    OutlinedTextField(
                        value = portText,
                        onValueChange = { value -> portText = value.filter { it.isDigit() }.take(5) },
                        modifier = Modifier.weight(0.9f),
                        label = { Text("端口") },
                        singleLine = true,
                        isError = portText.isNotEmpty() && !portValid,
                        shape = RoundedCornerShape(14.dp),
                        colors = hbFieldColors(),
                    )
                }
                Spacer(Modifier.height(10.dp))
                OutlinedTextField(
                    value = name,
                    onValueChange = { name = it },
                    modifier = Modifier.fillMaxWidth(),
                    label = { Text("名称（可选）") },
                    placeholder = { Text("如 PC-Target", color = BreezeTheme.colors.muted) },
                    singleLine = true,
                    shape = RoundedCornerShape(14.dp),
                    colors = hbFieldColors(),
                )
                Spacer(Modifier.height(10.dp))
                OutlinedTextField(
                    value = psk,
                    onValueChange = { value -> psk = value.filter { it.isLetterOrDigit() }.take(64) },
                    modifier = Modifier.fillMaxWidth(),
                    label = { Text("PSK（64 位十六进制）") },
                    placeholder = { Text("粘贴或输入 64 位 hex", color = BreezeTheme.colors.muted) },
                    textStyle = MonoSmallStyle.copy(color = BreezeTheme.colors.onSurface, fontSize = 13.sp),
                    singleLine = true,
                    isError = psk.isNotEmpty() && !pskValid,
                    supportingText = {
                        Text(
                            "${psk.length}/64 · ${if (pskValid) "格式有效" else "需要 0-9 / a-f"}"
                                + if (!portValid && portText.isNotEmpty()) " · 端口需为 1–65535" else "",
                            style = MaterialTheme.typography.labelSmall.copy(
                                color = when {
                                    pskValid && portValid -> BreezeTheme.colors.successText
                                    psk.isNotEmpty() || (!portValid && portText.isNotEmpty()) -> BreezeTheme.colors.errorText
                                    else -> BreezeTheme.colors.muted
                                },
                            ),
                        )
                    },
                    shape = RoundedCornerShape(14.dp),
                    colors = hbFieldColors(),
                )
                Spacer(Modifier.height(8.dp))
                Text("传输安全与总线", style = MaterialTheme.typography.labelMedium.copy(color = BreezeTheme.colors.onSurfaceVariant, fontWeight = FontWeight.Bold))
                Spacer(Modifier.height(8.dp))
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    ChoiceChip(text = if (enc) "ChaCha20-Poly1305 已启用" else "明文 v1", selected = enc, onClick = { enc = !enc })
                    ChoiceChip(text = "bus=virtual", selected = bus == "virtual", onClick = { bus = "virtual" })
                    ChoiceChip(text = "bus=usb", selected = bus == "usb", onClick = { bus = "usb" })
                }

                PairErrorStrip(pairState.error)

                Spacer(Modifier.height(16.dp))
                Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    PrimaryButton(
                        text = "配对并连接",
                        onClick = {
                            if (manualValid) {
                                onPair(host.trim(), portText.toInt(), psk.trim().lowercase(), name.trim().takeIf { it.isNotEmpty() }, bus, enc, true)
                            }
                        },
                        modifier = Modifier.weight(1f),
                        enabled = manualValid && !busy,
                        loading = busy,
                        height = 48.dp,
                    )
                    SecondaryButton(
                        text = "仅配对",
                        onClick = {
                            if (manualValid) {
                                onPair(host.trim(), portText.toInt(), psk.trim().lowercase(), name.trim().takeIf { it.isNotEmpty() }, bus, enc, false)
                            }
                        },
                        modifier = Modifier.weight(1f),
                        enabled = manualValid && !busy,
                        height = 48.dp,
                    )
                }
            }
        }
    }

    if (showDiscard) {
        AlertDialog(
            onDismissRequest = { showDiscard = false },
            title = { Text("放弃配对草稿？") },
            text = {
                Text(
                    "已填写的配对 URI、PSK 或主机信息不会保存；关闭后需要重新扫码或粘贴。",
                    style = MaterialTheme.typography.bodyMedium.copy(color = BreezeTheme.colors.onSurfaceVariant),
                )
            },
            confirmButton = {
                TextButton(onClick = {
                    showDiscard = false
                    onDismiss()
                }) {
                    Text("放弃草稿", color = BreezeTheme.colors.errorText)
                }
            },
            dismissButton = {
                TextButton(onClick = { showDiscard = false }) { Text("继续编辑") }
            },
        )
    }

    if (showQr) {
        QrScannerSheet(
            onScanned = { value ->
                showQr = false
                mode = PairMode.Uri
                uriText = value.trim()
            },
            onDismiss = { showQr = false },
        )
    }
}

@Composable
private fun PairModeTab(label: String, selected: Boolean, modifier: Modifier = Modifier, onClick: () -> Unit) {
    Box(
        modifier = modifier
            .clip(RoundedCornerShape(10.dp))
            .background(if (selected) BreezeTheme.colors.surface else Color.Transparent)
            .clickable(onClick = onClick)
            .padding(vertical = 9.dp),
        contentAlignment = Alignment.Center,
    ) {
        Text(
            text = label,
            fontFamily = NotoScFamily,
            fontWeight = if (selected) FontWeight.Bold else FontWeight.Medium,
            fontSize = 12.sp,
            color = if (selected) BreezeTheme.colors.onSurface else BreezeTheme.colors.onSurfaceVariant,
            maxLines = 1,
        )
    }
}

@Composable
private fun ChoiceChip(text: String, selected: Boolean, onClick: () -> Unit) {
    val shape = RoundedCornerShape(50)
    Row(
        modifier = Modifier
            .clip(shape)
            .background(if (selected) BreezeTheme.colors.activeSurface else BreezeTheme.colors.surface)
            .border(1.dp, if (selected) BreezeTheme.colors.brand else BreezeTheme.colors.border, shape)
            .clickable(onClick = onClick)
            .padding(horizontal = 10.dp, vertical = 7.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(5.dp),
    ) {
        if (selected) Box(Modifier.size(6.dp).clip(CircleShape).background(BreezeTheme.colors.brand))
        Text(
            text = text,
            fontFamily = NotoScFamily,
            fontWeight = if (selected) FontWeight.Bold else FontWeight.Medium,
            fontSize = 11.sp,
            color = if (selected) BreezeTheme.colors.onSurface else BreezeTheme.colors.onSurfaceVariant,
            maxLines = 1,
        )
    }
}

@Composable
private fun ParsedLine(label: String, value: String) {
    Row(verticalAlignment = Alignment.CenterVertically) {
        Text(label, style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.onSurfaceVariant), modifier = Modifier.width(56.dp))
        Text(value, style = MonoSmallStyle.copy(color = BreezeTheme.colors.onSurface, fontSize = 12.sp))
    }
}

@Composable
private fun PairErrorStrip(error: String?) {
    if (error.isNullOrBlank()) return
    Spacer(Modifier.height(10.dp))
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(12.dp))
            .background(BreezeTheme.colors.errorBg)
            .border(1.dp, BreezeTheme.colors.errorText.copy(alpha = 0.25f), RoundedCornerShape(12.dp))
            .padding(horizontal = 10.dp, vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(7.dp),
    ) {
        Icon(Icons.Rounded.Error, contentDescription = null, tint = BreezeTheme.colors.errorText, modifier = Modifier.size(15.dp))
        Text(
            error,
            style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.errorText, fontWeight = FontWeight.Medium, fontSize = 11.sp),
        )
    }
}

/** Read-only diagnostics; low-frequency fields live here instead of the list. */
@Composable
private fun HostDetailDialog(row: HostRow, onClose: () -> Unit) {
    AlertDialog(
        onDismissRequest = onClose,
        title = {
            Text(
                "主机详情",
                style = MaterialTheme.typography.titleMedium,
                color = BreezeTheme.colors.onSurface,
            )
        },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                DetailLine("槽位", row.index?.toString() ?: "未分配")
                DetailLine("名称", row.name)
                DetailLine("状态", row.phase.label)
                DetailLine("地址", row.endpoint, mono = true)
                DetailLine("总线", if (row.bus == "usb") "USB" else "Virtual")
                DetailLine("加密", if (row.enc) "ChaCha20-Poly1305" else "明文 v1")
                DetailLine("RTT", row.rttMs?.let { "$it ms" } ?: "—")
                DetailLine("配对", if (row.paired) "已配对" else "未配对")
                if (row.error != null) DetailLine("错误", row.error)
            }
        },
        confirmButton = {
            TextButton(onClick = onClose) { Text("关闭") }
        },
    )
}

@Composable
private fun DetailLine(label: String, value: String, mono: Boolean = false) {
    Row(Modifier.fillMaxWidth().padding(vertical = 3.dp), verticalAlignment = Alignment.Top) {
        Text(
            label,
            style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant),
            modifier = Modifier.width(72.dp),
        )
        Text(
            value,
            style = if (mono) {
                MonoSmallStyle.copy(fontSize = 12.sp, color = BreezeTheme.colors.onSurface)
            } else {
                MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurface)
            },
            modifier = Modifier.weight(1f),
        )
    }
}
