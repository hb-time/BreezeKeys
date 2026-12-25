package com.codingme.wifihid.control.ui.screens

import android.content.Context
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGesturesAfterLongPress
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.pager.HorizontalPager
import androidx.compose.foundation.pager.PageSize
import androidx.compose.foundation.pager.rememberPagerState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.ArrowBack
import androidx.compose.material.icons.rounded.ChevronLeft
import androidx.compose.material.icons.rounded.ChevronRight
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.Devices
import androidx.compose.material.icons.rounded.Fullscreen
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.SwapHoriz
import androidx.compose.material.icons.rounded.ViewCarousel
import androidx.compose.material.icons.rounded.ViewWeek
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalViewConfiguration
import androidx.compose.ui.platform.ViewConfiguration
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.zIndex
import kotlin.math.roundToInt
import kotlinx.coroutines.launch
import com.codingme.wifihid.control.model.BleLinkState
import com.codingme.wifihid.control.model.DeviceState
import com.codingme.wifihid.control.model.HostEntry
import com.codingme.wifihid.control.model.HostOp
import com.codingme.wifihid.control.model.HostPhase
import com.codingme.wifihid.control.model.QuickSwitchMode
import com.codingme.wifihid.control.model.QuickSwitchStore
import com.codingme.wifihid.control.model.quickSwitchHosts
import com.codingme.wifihid.control.model.quickSwitchInitialPage
import com.codingme.wifihid.control.model.quickSwitchNeighbor
import com.codingme.wifihid.control.model.quickSwitchSlotLabel
import com.codingme.wifihid.control.ui.components.EmptyState
import com.codingme.wifihid.control.ui.components.PillBadge
import com.codingme.wifihid.control.ui.components.PrimaryButton
import com.codingme.wifihid.control.ui.components.PulseDot
import com.codingme.wifihid.control.ui.components.SecondaryButton
import com.codingme.wifihid.control.ui.theme.HbColors
import com.codingme.wifihid.control.ui.theme.JakartaFamily
import com.codingme.wifihid.control.ui.theme.MonoSmallStyle
import com.codingme.wifihid.control.ui.theme.NotoScFamily

/**
 * Full-screen landscape quick-switch panel.
 *
 * Two layouts share the same ordered host table:
 *  - Slide: a horizontal pager, one machine per page, swiped left/right.
 *  - Row: every machine side by side in table order (the spatial model used by
 *    the future "mouse at the edge -> switch to the neighbour" gesture).
 *
 * The panel is purely a view over [DeviceState.hosts]; switching is delegated to
 * the same `useHost(index)` path as the rest of the app, so offline/auth-failed
 * hosts still go through the existing prompt and the ESP `use` command.
 */
@Composable
fun QuickSwitchScreen(
    state: DeviceState,
    onUse: (Int) -> Unit,
    onSwap: (from: Int, to: Int) -> Unit,
    onClose: () -> Unit,
    onGoHosts: () -> Unit,
) {
    val context = LocalContext.current
    val prefs = remember(context) {
        context.getSharedPreferences(QuickSwitchStore.FILE, Context.MODE_PRIVATE)
    }
    var mode by remember {
        mutableStateOf(QuickSwitchMode.fromWire(prefs.getString(QuickSwitchStore.KEY_MODE, null)))
    }
    fun setMode(next: QuickSwitchMode) {
        mode = next
        prefs.edit().putString(QuickSwitchStore.KEY_MODE, next.wire).apply()
    }

    val hosts = quickSwitchHosts(state.hosts)
    val activeIndex = hosts.indexOfFirst { it.active && it.connected }

    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(HbColors.Background)
            .windowInsetsPadding(WindowInsets.safeDrawing),
    ) {
        Column(modifier = Modifier.fillMaxSize()) {
            PanelHeader(
                hostCount = hosts.size,
                mode = mode,
                linkOk = state.ble == BleLinkState.Connected,
                onMode = ::setMode,
                onClose = onClose,
                onGoHosts = onGoHosts,
            )

            if (hosts.isEmpty()) {
                Box(
                    modifier = Modifier.weight(1f).fillMaxWidth().padding(horizontal = 28.dp),
                    contentAlignment = Alignment.Center,
                ) {
                    EmptyState(
                        icon = Icons.Rounded.Devices,
                        title = "还没有已配对主机",
                        body = "先在「发现与配对」里扫码或粘贴 URI 完成配对，\n再回到这里左右滑动切换。",
                        actionText = "去配对主机",
                        onAction = onGoHosts,
                    )
                }
            } else {
                Box(modifier = Modifier.weight(1f).fillMaxWidth().padding(vertical = 10.dp)) {
                    when (mode) {
                        QuickSwitchMode.Slide -> SlideLayout(
                            hosts = hosts,
                            activeIndex = activeIndex,
                            onUse = onUse,
                        )
                        QuickSwitchMode.Row -> RowLayout(
                            hosts = hosts,
                            activeIndex = activeIndex,
                            onUse = onUse,
                            onSwap = onSwap,
                        )
                    }
                }
            }

            val activeHost = hosts.getOrNull(activeIndex)
            val prevHost = activeHost?.let { quickSwitchNeighbor(hosts, it.index, -1) }
            val nextHost = activeHost?.let { quickSwitchNeighbor(hosts, it.index, 1) }

            PanelFooter(
                mode = mode,
                hostCount = hosts.size,
                activeIndex = activeIndex,
                prevEnabled = prevHost != null,
                nextEnabled = nextHost != null,
                onPrev = { prevHost?.let { onUse(it.index) } },
                onNext = { nextHost?.let { onUse(it.index) } },
            )
        }
    }
}

@Composable
private fun PanelHeader(
    hostCount: Int,
    mode: QuickSwitchMode,
    linkOk: Boolean,
    onMode: (QuickSwitchMode) -> Unit,
    onClose: () -> Unit,
    onGoHosts: () -> Unit,
) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .padding(start = 18.dp, end = 20.dp, top = 8.dp, bottom = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Icon(
            imageVector = Icons.AutoMirrored.Rounded.ArrowBack,
            contentDescription = "返回",
            tint = HbColors.Charcoal,
            modifier = Modifier
                .size(40.dp)
                .clip(CircleShape)
                .clickable(onClick = onClose)
                .padding(8.dp),
        )
        Spacer(Modifier.width(6.dp))
        Column(modifier = Modifier.weight(1f)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(
                    text = "快速切换",
                    fontFamily = NotoScFamily,
                    fontWeight = FontWeight.Black,
                    fontSize = 26.sp,
                    color = HbColors.Charcoal,
                )
                Spacer(Modifier.width(10.dp))
                PillBadge(
                    text = if (linkOk) "控制链路在线" else "控制链路断开",
                    foreground = if (linkOk) HbColors.Success else HbColors.Warning,
                    background = if (linkOk) HbColors.SuccessBg else HbColors.WarningBg,
                    dot = true,
                    fontSize = 10,
                )
            }
            Text(
                text = "$hostCount 台已配对主机 · ${mode.hint}",
                fontFamily = JakartaFamily,
                fontSize = 12.sp,
                color = HbColors.Graphite,
            )
        }

        ModeSwitch(mode = mode, onMode = onMode)
        Spacer(Modifier.width(12.dp))
        Row(
            modifier = Modifier
                .clip(RoundedCornerShape(12.dp))
                .clickable(onClick = onGoHosts)
                .padding(horizontal = 10.dp, vertical = 8.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Icon(
                imageVector = Icons.Rounded.Devices,
                contentDescription = null,
                tint = HbColors.BrandOrange,
                modifier = Modifier.size(16.dp),
            )
            Spacer(Modifier.width(5.dp))
            Text(
                text = "管理主机",
                fontFamily = NotoScFamily,
                fontWeight = FontWeight.SemiBold,
                fontSize = 12.sp,
                color = HbColors.BrandOrange,
            )
        }
    }
}

@Composable
private fun ModeSwitch(mode: QuickSwitchMode, onMode: (QuickSwitchMode) -> Unit) {
    Row(
        modifier = Modifier
            .clip(RoundedCornerShape(50))
            .background(HbColors.White)
            .border(1.dp, HbColors.Border, RoundedCornerShape(50))
            .padding(4.dp),
        horizontalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        ModeChip(
            selected = mode == QuickSwitchMode.Slide,
            icon = Icons.Rounded.ViewCarousel,
            label = "单屏",
            onClick = { onMode(QuickSwitchMode.Slide) },
        )
        ModeChip(
            selected = mode == QuickSwitchMode.Row,
            icon = Icons.Rounded.ViewWeek,
            label = "左右布局",
            onClick = { onMode(QuickSwitchMode.Row) },
        )
    }
}

@Composable
private fun ModeChip(
    selected: Boolean,
    icon: androidx.compose.ui.graphics.vector.ImageVector,
    label: String,
    onClick: () -> Unit,
) {
    Row(
        modifier = Modifier
            .clip(RoundedCornerShape(50))
            .background(if (selected) HbColors.OrangeWash else Color.Transparent)
            .clickable(onClick = onClick)
            .padding(horizontal = 10.dp, vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Icon(
            imageVector = icon,
            contentDescription = null,
            tint = if (selected) HbColors.BrandOrange else HbColors.Muted,
            modifier = Modifier.size(15.dp),
        )
        Spacer(Modifier.width(5.dp))
        Text(
            text = label,
            fontFamily = NotoScFamily,
            fontWeight = if (selected) FontWeight.Bold else FontWeight.Medium,
            fontSize = 11.sp,
            color = if (selected) HbColors.Charcoal else HbColors.Graphite,
        )
    }
}

@Composable
private fun SlideLayout(
    hosts: List<HostEntry>,
    activeIndex: Int,
    onUse: (Int) -> Unit,
) {
    val pagerState = rememberPagerState(initialPage = quickSwitchInitialPage(hosts)) { hosts.size }
    val scope = rememberCoroutineScope()

    LaunchedEffect(hosts.size, activeIndex) {
        if (hosts.isNotEmpty() && pagerState.currentPage > hosts.lastIndex) {
            pagerState.scrollToPage(hosts.lastIndex)
        }
    }

    Column(modifier = Modifier.fillMaxSize()) {
        HorizontalPager(
            state = pagerState,
            modifier = Modifier.weight(1f).fillMaxWidth(),
            contentPadding = PaddingValues(horizontal = 62.dp),
            pageSpacing = 18.dp,
            pageSize = PageSize.Fixed(500.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) { page ->
            val host = hosts[page]
            val active = host.active && host.connected
            QuickHostCard(
                host = host,
                active = active,
                slot = quickSwitchSlotLabel(page),
                onUse = { onUse(host.index) },
                modifier = Modifier.fillMaxWidth().height(250.dp),
                large = true,
            )
        }

        Spacer(Modifier.height(4.dp))
        PagerIndicators(
            hosts = hosts,
            currentPage = pagerState.currentPage,
            onJump = { page ->
                scope.launch { pagerState.animateScrollToPage(page) }
            },
        )
        Spacer(Modifier.height(2.dp))
    }
}

@Composable
private fun PagerIndicators(
    hosts: List<HostEntry>,
    currentPage: Int,
    onJump: (Int) -> Unit,
) {
    Row(
        modifier = Modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.Center,
        verticalAlignment = Alignment.CenterVertically,
    ) {
        hosts.forEachIndexed { page, host ->
            val selected = page == currentPage
            Row(
                modifier = Modifier
                    .padding(horizontal = 3.dp)
                    .clip(RoundedCornerShape(50))
                    .background(if (selected) HbColors.Charcoal else HbColors.White)
                    .border(1.dp, if (selected) HbColors.Charcoal else HbColors.Border, RoundedCornerShape(50))
                    .clickable { onJump(page) }
                    .padding(horizontal = 10.dp, vertical = 4.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Box(
                    modifier = Modifier
                        .size(6.dp)
                        .clip(CircleShape)
                        .background(
                            when {
                                host.active && host.connected -> HbColors.BrandOrange
                                host.connected -> HbColors.Success
                                else -> if (selected) Color.White.copy(alpha = 0.5f) else HbColors.Muted
                            },
                        ),
                )
                Spacer(Modifier.width(5.dp))
                Text(
                    text = quickSwitchSlotLabel(page),
                    fontFamily = JakartaFamily,
                    fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Medium,
                    fontSize = 10.sp,
                    color = if (selected) Color.White else HbColors.Graphite,
                )
            }
        }
    }
}

@Composable
private fun RowLayout(
    hosts: List<HostEntry>,
    activeIndex: Int,
    onUse: (Int) -> Unit,
    onSwap: (from: Int, to: Int) -> Unit,
) {
    val listState = rememberLazyListState(
        initialFirstVisibleItemIndex = (activeIndex - 1).coerceAtLeast(0),
    )
    val density = LocalDensity.current
    val gapPx = with(density) { 16.dp.toPx() }
    var draggingIndex by remember { mutableStateOf<Int?>(null) }
    var dragOffset by remember { mutableFloatStateOf(0f) }
    var cardWidthPx by remember { mutableIntStateOf(0) }
    // 350 ms reorder hold: still deliberate, but short enough for scripted
    // long-press gestures (adb's draganddrop holds ~500 ms).
    val baseViewConfig = LocalViewConfiguration.current
    val reorderConfig = remember(baseViewConfig) {
        object : ViewConfiguration by baseViewConfig {
            override val longPressTimeoutMillis: Long = 350L
        }
    }

    Column(modifier = Modifier.fillMaxSize()) {
        Text(
            "长按卡片拖动 · 松手与目标卡片交换顺序",
            style = MaterialTheme.typography.bodySmall.copy(color = HbColors.Muted),
            modifier = Modifier.padding(start = 32.dp, end = 32.dp, bottom = 4.dp),
        )
        CompositionLocalProvider(LocalViewConfiguration provides reorderConfig) {
            LazyRow(
            state = listState,
            modifier = Modifier.weight(1f).fillMaxWidth(),
            contentPadding = PaddingValues(horizontal = 32.dp, vertical = 4.dp),
            horizontalArrangement = Arrangement.spacedBy(16.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            items(hosts, key = { it.index }) { host ->
                val position = hosts.indexOf(host)
                val isDragging = draggingIndex == host.index
                QuickHostCard(
                    host = host,
                    active = host.active && host.connected,
                    slot = quickSwitchSlotLabel(position),
                    onUse = { onUse(host.index) },
                    modifier = Modifier
                        .fillParentMaxWidth(0.43f)
                        .height(250.dp)
                        .onSizeChanged { cardWidthPx = it.width }
                        .graphicsLayer {
                            translationX = if (isDragging) dragOffset else 0f
                            shadowElevation = if (isDragging) 18f else 0f
                        }
                        .zIndex(if (isDragging) 1f else 0f)
                        .pointerInput(host.index, hosts.size) {
                            detectDragGesturesAfterLongPress(
                                onDragStart = {
                                    draggingIndex = host.index
                                    dragOffset = 0f
                                },
                                onDrag = { change, amount ->
                                    change.consume()
                                    dragOffset += amount.x
                                },
                                onDragEnd = {
                                    if (cardWidthPx > 0) {
                                        val steps = (dragOffset / (cardWidthPx + gapPx)).roundToInt()
                                        val target = (position + steps).coerceIn(0, hosts.lastIndex)
                                        if (target != position) {
                                            onSwap(host.index, hosts[target].index)
                                        }
                                    }
                                    draggingIndex = null
                                    dragOffset = 0f
                                },
                                onDragCancel = {
                                    draggingIndex = null
                                    dragOffset = 0f
                                },
                            )
                        },
                    large = true,
                )
            }
        }
        }
    }
}

@Composable
private fun QuickHostCard(
    host: HostEntry,
    active: Boolean,
    slot: String,
    onUse: () -> Unit,
    modifier: Modifier = Modifier,
    large: Boolean = false,
) {
    val shape = RoundedCornerShape(22.dp)
    val bg = when {
        active -> HbColors.OrangeWash
        host.connected -> HbColors.White
        else -> Color(0xFFF1F1F4)
    }
    val borderColor = when {
        active -> HbColors.BrandOrange
        host.connected -> HbColors.Border
        else -> HbColors.Border.copy(alpha = 0.7f)
    }
    Column(
        modifier = modifier
            .clip(shape)
            .background(bg)
            .border(if (active) 2.dp else 1.dp, borderColor, shape)
            .clickable(enabled = host.op == null && !active) { onUse() }
            .padding(horizontal = if (large) 22.dp else 16.dp, vertical = if (large) 18.dp else 14.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Box(
                modifier = Modifier
                    .size(if (large) 40.dp else 34.dp)
                    .clip(RoundedCornerShape(12.dp))
                    .background(if (active) HbColors.BrandOrange else Color(0xFFEAEBEF)),
                contentAlignment = Alignment.Center,
            ) {
                Text(
                    text = slot,
                    fontFamily = JakartaFamily,
                    fontWeight = FontWeight.Bold,
                    fontSize = if (large) 17.sp else 14.sp,
                    color = if (active) Color.White else HbColors.Graphite,
                )
            }
            Spacer(Modifier.width(10.dp))
            Column(modifier = Modifier.weight(1f)) {
                Text(
                    text = host.name,
                    fontFamily = NotoScFamily,
                    fontWeight = FontWeight.Black,
                    fontSize = if (large) 24.sp else 20.sp,
                    color = if (host.connected) HbColors.Charcoal else HbColors.Muted,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
                Text(
                    text = host.endpoint,
                    style = MonoSmallStyle.copy(
                        fontSize = if (large) 12.sp else 10.sp,
                        color = if (host.connected) HbColors.Graphite else HbColors.Muted,
                    ),
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
            if (active) {
                PulseDot(color = HbColors.BrandOrange, size = 9.dp)
            }
        }

        Spacer(Modifier.height(12.dp))
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            PhasePill(host)
            PillBadge(
                text = if (host.enc) "加密" else "明文",
                foreground = HbColors.Graphite,
                background = Color.White,
                fontSize = 10,
            )
            if (host.connected && host.rttMs != null) {
                PillBadge(
                    text = "RTT ${host.rttMs} ms",
                    foreground = HbColors.Graphite,
                    background = Color.White,
                    fontSize = 10,
                )
            }
        }

        Spacer(Modifier.weight(1f))

        when {
            host.op != null -> Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                CircularProgressIndicator(
                    modifier = Modifier.size(16.dp),
                    color = HbColors.BrandOrange,
                    strokeWidth = 2.dp,
                )
                Text(
                    text = host.op.label,
                    fontFamily = NotoScFamily,
                    fontWeight = FontWeight.SemiBold,
                    fontSize = 13.sp,
                    color = HbColors.BrandOrange,
                )
            }
            active -> Row(verticalAlignment = Alignment.CenterVertically) {
                Icon(
                    imageVector = Icons.Rounded.CheckCircle,
                    contentDescription = null,
                    tint = HbColors.BrandOrange,
                    modifier = Modifier.size(18.dp),
                )
                Spacer(Modifier.width(6.dp))
                Text(
                    text = "当前活动主机",
                    fontFamily = NotoScFamily,
                    fontWeight = FontWeight.Bold,
                    fontSize = 14.sp,
                    color = HbColors.BrandOrange,
                )
            }
            host.connected -> PrimaryButton(
                text = "切换到这里",
                onClick = onUse,
                modifier = Modifier.fillMaxWidth(),
                icon = Icons.Rounded.SwapHoriz,
                height = 46.dp,
            )
            host.authFailed -> SecondaryButton(
                text = "认证失败 · 重新配对",
                onClick = onUse,
                modifier = Modifier.fillMaxWidth(),
                icon = Icons.Rounded.Refresh,
                height = 44.dp,
                contentColor = HbColors.Warning,
                borderColor = HbColors.Warning,
            )
            else -> SecondaryButton(
                text = "离线 · 重连并切换",
                onClick = onUse,
                modifier = Modifier.fillMaxWidth(),
                icon = Icons.Rounded.Refresh,
                height = 44.dp,
            )
        }
    }
}

@Composable
private fun PhasePill(host: HostEntry) {
    val (text, fg, bg) = when (host.phase) {
        HostPhase.OnlineActive -> Triple("当前活动", HbColors.BrandOrange, HbColors.OrangeWash)
        HostPhase.OnlineInactive -> Triple("在线", HbColors.Success, HbColors.SuccessBg)
        HostPhase.AuthFailed -> Triple("认证失败", HbColors.Warning, HbColors.WarningBg)
        HostPhase.PairedOffline -> Triple("离线", HbColors.Muted, Color.White)
        HostPhase.Discovered -> Triple("未配对", HbColors.Graphite, Color.White)
        HostPhase.Undiscovered -> Triple("未知", HbColors.Graphite, Color.White)
    }
    PillBadge(text = text, foreground = fg, background = bg, dot = true, fontSize = 10)
}

@Composable
private fun PanelFooter(
    mode: QuickSwitchMode,
    hostCount: Int,
    activeIndex: Int,
    prevEnabled: Boolean,
    nextEnabled: Boolean,
    onPrev: () -> Unit,
    onNext: () -> Unit,
) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .padding(start = 24.dp, end = 24.dp, top = 4.dp, bottom = 12.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Icon(
            imageVector = if (mode == QuickSwitchMode.Slide) Icons.Rounded.ViewCarousel else Icons.Rounded.ViewWeek,
            contentDescription = null,
            tint = HbColors.Muted,
            modifier = Modifier.size(15.dp),
        )
        Spacer(Modifier.width(6.dp))
        Text(
            text = when (mode) {
                QuickSwitchMode.Slide -> "左右滑动查看每一台 · 点击卡片下方的按钮切换"
                QuickSwitchMode.Row -> "全部机器按左右顺序排列 · 点击卡片立即切换"
            },
            fontFamily = JakartaFamily,
            fontSize = 11.sp,
            color = HbColors.Graphite,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
            modifier = Modifier.weight(1f),
        )
        Spacer(Modifier.width(12.dp))
        NeighborChip(
            label = "上一台",
            leading = true,
            enabled = prevEnabled,
            onClick = onPrev,
        )
        Spacer(Modifier.width(6.dp))
        NeighborChip(
            label = "下一台",
            leading = false,
            enabled = nextEnabled,
            onClick = onNext,
        )
        Spacer(Modifier.width(12.dp))
        if (hostCount > 0) {
            Text(
                text = if (activeIndex >= 0) {
                    "活动 ${quickSwitchSlotLabel(activeIndex)} / $hostCount"
                } else {
                    "未选择 · $hostCount 台"
                },
                fontFamily = JakartaFamily,
                fontWeight = FontWeight.SemiBold,
                fontSize = 11.sp,
                color = if (activeIndex >= 0) HbColors.BrandOrange else HbColors.Muted,
            )
        }
    }
}

@Composable
private fun NeighborChip(
    label: String,
    leading: Boolean,
    enabled: Boolean,
    onClick: () -> Unit,
) {
    val shape = RoundedCornerShape(50)
    val fg = if (enabled) HbColors.Charcoal else HbColors.Muted
    Row(
        modifier = Modifier
            .clip(shape)
            .background(if (enabled) HbColors.White else Color(0xFFF1F1F4))
            .border(1.dp, HbColors.Border, shape)
            .clickable(enabled = enabled, onClick = onClick)
            .padding(horizontal = 10.dp, vertical = 5.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        if (leading) {
            Icon(
                imageVector = Icons.Rounded.ChevronLeft,
                contentDescription = null,
                tint = if (enabled) HbColors.BrandOrange else HbColors.Muted,
                modifier = Modifier.size(14.dp),
            )
            Spacer(Modifier.width(3.dp))
        }
        Text(
            text = label,
            fontFamily = NotoScFamily,
            fontWeight = FontWeight.SemiBold,
            fontSize = 10.sp,
            color = fg,
            maxLines = 1,
        )
        if (!leading) {
            Spacer(Modifier.width(3.dp))
            Icon(
                imageVector = Icons.Rounded.ChevronRight,
                contentDescription = null,
                tint = if (enabled) HbColors.BrandOrange else HbColors.Muted,
                modifier = Modifier.size(14.dp),
            )
        }
    }
}

/** Small helper kept for callers that want a landscape panel hint in portrait. */
@Composable
fun QuickSwitchEntryHint(modifier: Modifier = Modifier) {
    Row(
        modifier = modifier
            .clip(RoundedCornerShape(12.dp))
            .background(HbColors.White)
            .border(1.dp, HbColors.Border, RoundedCornerShape(12.dp))
            .padding(horizontal = 12.dp, vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Icon(
            imageVector = Icons.Rounded.Fullscreen,
            contentDescription = null,
            tint = HbColors.BrandOrange,
            modifier = Modifier.size(16.dp),
        )
        Spacer(Modifier.width(6.dp))
        Text(
            text = "横屏快速切换面板",
            fontFamily = NotoScFamily,
            fontWeight = FontWeight.SemiBold,
            fontSize = 12.sp,
            color = HbColors.Charcoal,
        )
    }
}
