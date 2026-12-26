package com.codingme.wifihid.control.ui.components

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.RepeatMode
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.slideOutVertically
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.ArrowBack
import androidx.compose.material.icons.rounded.BluetoothDisabled
import androidx.compose.material.icons.rounded.ExpandMore
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.Settings
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.codingme.wifihid.control.model.BleLinkState
import com.codingme.wifihid.control.model.ToastEvent
import com.codingme.wifihid.control.model.rssiBars
import com.codingme.wifihid.control.ui.theme.HbColors
import com.codingme.wifihid.control.ui.theme.JakartaFamily
import com.codingme.wifihid.control.ui.theme.MonoValueStyle
import com.codingme.wifihid.control.ui.theme.NotoScFamily

/** White rounded card with a 1dp soft border — the base container of the HB style. */
@Composable
fun HbCard(
    modifier: Modifier = Modifier,
    background: Color = HbColors.White,
    borderColor: Color = HbColors.Border,
    borderWidth: Dp = 1.dp,
    corner: Dp = 20.dp,
    padding: PaddingValues = PaddingValues(16.dp),
    onClick: (() -> Unit)? = null,
    content: @Composable ColumnScope.() -> Unit,
) {
    val shape = RoundedCornerShape(corner)
    var m = modifier.clip(shape).background(background).border(borderWidth, borderColor, shape)
    if (onClick != null) m = m.clickable(onClick = onClick)
    Column(modifier = m.padding(padding), content = content)
}

@Composable
fun PrimaryButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    loading: Boolean = false,
    icon: ImageVector? = null,
    height: Dp = 50.dp,
) {
    Button(
        onClick = onClick,
        enabled = enabled && !loading,
        modifier = modifier.height(height),
        shape = RoundedCornerShape(16.dp),
        colors = ButtonDefaults.buttonColors(
            containerColor = HbColors.ActionOrange,
            contentColor = Color.White,
            disabledContainerColor = Color(0xFFFFC98F),
            disabledContentColor = Color.White,
        ),
        contentPadding = PaddingValues(horizontal = 18.dp),
        elevation = ButtonDefaults.buttonElevation(
            defaultElevation = 0.dp,
            pressedElevation = 0.dp,
            focusedElevation = 0.dp,
            hoveredElevation = 0.dp,
            disabledElevation = 0.dp,
        ),
    ) {
        if (loading) {
            CircularProgressIndicator(modifier = Modifier.size(18.dp), color = Color.White, strokeWidth = 2.dp)
        } else if (icon != null) {
            Icon(icon, contentDescription = null, modifier = Modifier.size(18.dp))
        }
        if (loading || icon != null) Spacer(Modifier.width(8.dp))
        Text(
            text = text,
            fontFamily = NotoScFamily,
            fontWeight = FontWeight.Bold,
            fontSize = 15.sp,
            maxLines = 1,
        )
    }
}

@Composable
fun SecondaryButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    loading: Boolean = false,
    icon: ImageVector? = null,
    height: Dp = 46.dp,
    contentColor: Color = HbColors.Charcoal,
    borderColor: Color = HbColors.Border,
    background: Color = HbColors.White,
) {
    OutlinedButton(
        onClick = onClick,
        enabled = enabled && !loading,
        modifier = modifier.height(height),
        shape = RoundedCornerShape(14.dp),
        colors = ButtonDefaults.outlinedButtonColors(
            containerColor = background,
            contentColor = contentColor,
            disabledContentColor = HbColors.Muted,
        ),
        border = androidx.compose.foundation.BorderStroke(1.dp, borderColor),
        contentPadding = PaddingValues(horizontal = 14.dp),
    ) {
        if (loading) {
            CircularProgressIndicator(modifier = Modifier.size(16.dp), color = HbColors.BrandOrange, strokeWidth = 2.dp)
            Spacer(Modifier.width(8.dp))
        } else if (icon != null) {
            Icon(icon, contentDescription = null, modifier = Modifier.size(17.dp))
            Spacer(Modifier.width(6.dp))
        }
        Text(text, fontFamily = NotoScFamily, fontWeight = FontWeight.Medium, fontSize = 14.sp, maxLines = 1)
    }
}

/** Compact row action button used inside host / scan cards. */
@Composable
fun MiniButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    primary: Boolean = true,
    enabled: Boolean = true,
    loading: Boolean = false,
    icon: ImageVector? = null,
    height: Dp = 36.dp,
) {
    val shape = RoundedCornerShape(12.dp)
    val bg = when {
        !enabled -> if (primary) Color(0xFFFFD9B3) else HbColors.Background
        primary -> HbColors.ActionOrange
        else -> HbColors.White
    }
    val fg = when {
        !enabled -> if (primary) Color.White else HbColors.Muted
        primary -> Color.White
        else -> HbColors.Charcoal
    }
    Row(
        modifier = modifier
            .height(height)
            .clip(shape)
            .background(bg)
            .then(if (primary) Modifier else Modifier.border(1.dp, HbColors.Border, shape))
            .clickable(enabled = enabled && !loading, onClick = onClick)
            .padding(horizontal = 12.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.Center,
    ) {
        if (loading) {
            CircularProgressIndicator(modifier = Modifier.size(13.dp), color = fg, strokeWidth = 1.8.dp)
            Spacer(Modifier.width(6.dp))
        } else if (icon != null) {
            Icon(icon, contentDescription = null, tint = fg, modifier = Modifier.size(15.dp))
            Spacer(Modifier.width(5.dp))
        }
        Text(text, fontFamily = NotoScFamily, fontWeight = FontWeight.Bold, fontSize = 13.sp, color = fg, maxLines = 1)
    }
}

@Composable
fun IconActionButton(
    icon: ImageVector,
    contentDescription: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    tint: Color = HbColors.Graphite,
    background: Color = HbColors.White,
    borderColor: Color = HbColors.Border,
    enabled: Boolean = true,
    size: Dp = 36.dp,
    iconSize: Dp = 18.dp,
    shape: androidx.compose.ui.graphics.Shape = RoundedCornerShape(12.dp),
) {
    Box(
        modifier = modifier
            .size(size)
            .clip(shape)
            .background(if (enabled) background else HbColors.Background)
            .border(1.dp, if (enabled) borderColor else HbColors.Border.copy(alpha = 0.5f), shape)
            .clickable(enabled = enabled, onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Icon(
            imageVector = icon,
            contentDescription = contentDescription,
            tint = if (enabled) tint else HbColors.Muted,
            modifier = Modifier.size(iconSize),
        )
    }
}

@Composable
fun IconBadge(
    icon: ImageVector,
    tint: Color,
    background: Color,
    modifier: Modifier = Modifier,
    size: Dp = 44.dp,
    iconSize: Dp = 22.dp,
    corner: Dp = 14.dp,
) {
    Box(
        modifier = modifier.size(size).clip(RoundedCornerShape(corner)).background(background),
        contentAlignment = Alignment.Center,
    ) {
        Icon(icon, contentDescription = null, tint = tint, modifier = Modifier.size(iconSize))
    }
}

@Composable
fun PillBadge(
    text: String,
    foreground: Color,
    background: Color,
    modifier: Modifier = Modifier,
    icon: ImageVector? = null,
    dot: Boolean = false,
    fontSize: Int = 11,
) {
    Row(
        modifier = modifier.clip(RoundedCornerShape(50)).background(background).padding(horizontal = 8.dp, vertical = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        if (dot) Box(Modifier.size(6.dp).clip(CircleShape).background(foreground))
        if (icon != null) Icon(icon, contentDescription = null, tint = foreground, modifier = Modifier.size(12.dp))
        Text(
            text = text,
            fontFamily = JakartaFamily,
            fontWeight = FontWeight.SemiBold,
            fontSize = fontSize.sp,
            color = foreground,
            lineHeight = (fontSize + 3).sp,
            maxLines = 1,
        )
    }
}

@Composable
fun PulseDot(color: Color, modifier: Modifier = Modifier, size: Dp = 8.dp) {
    val transition = rememberInfiniteTransition(label = "pulse")
    val alpha by transition.animateFloat(
        initialValue = 1f,
        targetValue = 0.28f,
        animationSpec = infiniteRepeatable(animation = tween(850), repeatMode = RepeatMode.Reverse),
        label = "pulseAlpha",
    )
    Box(modifier = modifier.size(size).clip(CircleShape).background(color.copy(alpha = alpha)))
}

/** 4-bar RSSI visual; number of lit bars derives from the dBm value. */
@Composable
fun SignalBars(
    rssi: Int?,
    modifier: Modifier = Modifier,
    activeColor: Color = HbColors.BrandOrange,
    inactiveColor: Color = HbColors.Border,
    height: Dp = 16.dp,
) {
    val active = rssiBars(rssi)
    Row(
        modifier = modifier.height(height),
        verticalAlignment = Alignment.Bottom,
        horizontalArrangement = Arrangement.spacedBy(2.dp),
    ) {
        val heights = listOf(0.36f, 0.55f, 0.78f, 1f)
        heights.forEachIndexed { index, fraction ->
            Box(
                modifier = Modifier
                    .width(3.dp)
                    .height(height * fraction)
                    .clip(RoundedCornerShape(1.5.dp))
                    .background(if (index < active) activeColor else inactiveColor),
            )
        }
    }
}

@Composable
fun SkeletonList(rows: Int = 3, modifier: Modifier = Modifier) {
    val transition = rememberInfiniteTransition(label = "skeleton")
    val alpha by transition.animateFloat(
        initialValue = 0.35f,
        targetValue = 0.85f,
        animationSpec = infiniteRepeatable(animation = tween(760), repeatMode = RepeatMode.Reverse),
        label = "skeletonAlpha",
    )
    Column(modifier = modifier, verticalArrangement = Arrangement.spacedBy(10.dp)) {
        repeat(rows) {
            val shape = RoundedCornerShape(18.dp)
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(shape)
                    .background(HbColors.White)
                    .border(1.dp, HbColors.Border, shape)
                    .padding(14.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Box(Modifier.size(42.dp).clip(RoundedCornerShape(13.dp)).background(HbColors.Border.copy(alpha = alpha)))
                Spacer(Modifier.width(12.dp))
                Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Box(Modifier.fillMaxWidth(0.52f).height(12.dp).clip(RoundedCornerShape(6.dp)).background(HbColors.Border.copy(alpha = alpha)))
                    Box(Modifier.fillMaxWidth(0.32f).height(10.dp).clip(RoundedCornerShape(5.dp)).background(HbColors.Border.copy(alpha = alpha)))
                }
                Box(Modifier.width(56.dp).height(30.dp).clip(RoundedCornerShape(10.dp)).background(HbColors.Border.copy(alpha = alpha * 0.7f)))
            }
        }
    }
}

@Composable
fun BleStatusCapsule(
    link: BleLinkState,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    showChevron: Boolean = true,
) {
    val shortLabel = when (link) {
        BleLinkState.Connected -> "已连接 ESP"
        BleLinkState.Connecting -> "连接中"
        BleLinkState.Reconnecting -> "重连中"
        BleLinkState.Disconnected -> "未连接"
        BleLinkState.Failed -> "连接失败"
    }
    val (fg, bg) = when (link) {
        BleLinkState.Connected -> HbColors.Success to HbColors.SuccessBg
        BleLinkState.Connecting, BleLinkState.Reconnecting -> HbColors.Warning to HbColors.WarningBg
        BleLinkState.Failed -> HbColors.Error to HbColors.ErrorBg
        BleLinkState.Disconnected -> HbColors.Graphite to HbColors.White
    }
    val shape = RoundedCornerShape(50)
    Row(
        modifier = modifier
            .clip(shape)
            .background(bg)
            .border(1.dp, fg.copy(alpha = 0.22f), shape)
            .clickable(onClick = onClick)
            .padding(horizontal = 10.dp, vertical = 7.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        if (link == BleLinkState.Connected) {
            PulseDot(color = fg, size = 7.dp)
        } else {
            Box(Modifier.size(7.dp).clip(CircleShape).background(fg))
        }
        Text(
            text = shortLabel,
            fontFamily = NotoScFamily,
            fontWeight = FontWeight.Medium,
            fontSize = 11.sp,
            color = fg,
            maxLines = 1,
        )
        if (showChevron) {
            Icon(Icons.Rounded.ExpandMore, contentDescription = null, tint = fg, modifier = Modifier.size(14.dp))
        }
    }
}

/** Dashboard top bar: HB mark + wordmark, BLE capsule (opens device switcher), settings. */
@Composable
fun TopBarBrand(
    link: BleLinkState,
    onCapsuleClick: () -> Unit,
    onSettingsClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Row(
        modifier = modifier.fillMaxWidth().padding(top = 6.dp, bottom = 10.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        HbLogo(size = 34.dp)
        Spacer(Modifier.width(8.dp))
        HbWordmark(compact = true)
        Spacer(Modifier.weight(1f))
        BleStatusCapsule(link = link, onClick = onCapsuleClick)
        Spacer(Modifier.width(8.dp))
        IconActionButton(
            icon = Icons.Rounded.Settings,
            contentDescription = "设置",
            onClick = onSettingsClick,
            shape = CircleShape,
            size = 38.dp,
            tint = HbColors.Charcoal,
        )
    }
}

/** Header for secondary pages: optional back button, title + subtitle, optional settings. */
@Composable
fun ScreenHeader(
    title: String,
    modifier: Modifier = Modifier,
    subtitle: String? = null,
    onBack: (() -> Unit)? = null,
    onSettings: (() -> Unit)? = null,
) {
    Row(
        modifier = modifier.fillMaxWidth().padding(top = 6.dp, bottom = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        if (onBack != null) {
            IconActionButton(
                icon = Icons.AutoMirrored.Rounded.ArrowBack,
                contentDescription = "返回",
                onClick = onBack,
                shape = CircleShape,
                size = 40.dp,
                tint = HbColors.Charcoal,
            )
            Spacer(Modifier.width(12.dp))
        }
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.headlineMedium, color = HbColors.Charcoal, maxLines = 1)
            if (!subtitle.isNullOrBlank()) {
                Text(
                    text = subtitle,
                    style = MaterialTheme.typography.bodySmall.copy(color = HbColors.Graphite),
                    maxLines = 2,
                )
            }
        }
        if (onSettings != null) {
            Spacer(Modifier.width(8.dp))
            IconActionButton(
                icon = Icons.Rounded.Settings,
                contentDescription = "设置",
                onClick = onSettings,
                shape = CircleShape,
                size = 40.dp,
                tint = HbColors.Charcoal,
            )
        }
    }
}

@Composable
fun SectionLabel(text: String, modifier: Modifier = Modifier, trailing: (@Composable () -> Unit)? = null) {
    Row(
        modifier = modifier.fillMaxWidth().padding(horizontal = 2.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(
            text = text,
            fontFamily = JakartaFamily,
            fontWeight = FontWeight.SemiBold,
            fontSize = 12.sp,
            letterSpacing = 0.6.sp,
            color = HbColors.Graphite,
            modifier = Modifier.weight(1f),
        )
        if (trailing != null) trailing()
    }
}

@Composable
fun EmptyState(
    icon: ImageVector,
    title: String,
    body: String,
    modifier: Modifier = Modifier,
    actionText: String? = null,
    onAction: (() -> Unit)? = null,
    actionIcon: ImageVector? = Icons.Rounded.Refresh,
    hbLogo: Boolean = false,
) {
    Column(
        modifier = modifier.fillMaxWidth().padding(vertical = 26.dp, horizontal = 12.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        if (hbLogo) {
            HbEmptyLogo(size = 104.dp)
        } else {
            IconBadge(
                icon = icon,
                tint = HbColors.BrandOrange,
                background = HbColors.OrangeWash,
                size = 68.dp,
                iconSize = 30.dp,
                corner = 22.dp,
            )
        }
        Spacer(Modifier.height(14.dp))
        Text(title, style = MaterialTheme.typography.titleMedium, color = HbColors.Charcoal, textAlign = TextAlign.Center)
        Spacer(Modifier.height(6.dp))
        Text(
            text = body,
            style = MaterialTheme.typography.bodySmall.copy(color = HbColors.Graphite, lineHeight = 19.sp),
            textAlign = TextAlign.Center,
        )
        if (actionText != null && onAction != null) {
            Spacer(Modifier.height(16.dp))
            PrimaryButton(
                text = actionText,
                onClick = onAction,
                icon = actionIcon,
                height = 44.dp,
            )
        }
    }
}

@Composable
fun ConfirmDialog(
    title: String,
    body: String,
    confirmText: String,
    onConfirm: () -> Unit,
    onDismiss: () -> Unit,
    dismissText: String = "取消",
    danger: Boolean = false,
) {
    AlertDialog(
        onDismissRequest = onDismiss,
        containerColor = HbColors.White,
        shape = RoundedCornerShape(24.dp),
        title = { Text(title, style = MaterialTheme.typography.titleLarge, color = HbColors.Charcoal) },
        text = {
            Text(
                text = body,
                style = MaterialTheme.typography.bodyMedium.copy(color = HbColors.Graphite, lineHeight = 21.sp),
            )
        },
        confirmButton = {
            Button(
                onClick = onConfirm,
                shape = RoundedCornerShape(14.dp),
                colors = ButtonDefaults.buttonColors(
                    containerColor = if (danger) HbColors.Error else HbColors.ActionOrange,
                    contentColor = Color.White,
                ),
                contentPadding = PaddingValues(horizontal = 18.dp, vertical = 10.dp),
                elevation = ButtonDefaults.buttonElevation(
                    defaultElevation = 0.dp,
                    pressedElevation = 0.dp,
                    focusedElevation = 0.dp,
                    hoveredElevation = 0.dp,
                    disabledElevation = 0.dp,
                ),
            ) {
                Text(confirmText, fontFamily = NotoScFamily, fontWeight = FontWeight.Bold, fontSize = 14.sp)
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) {
                Text(dismissText, fontFamily = NotoScFamily, fontWeight = FontWeight.Medium, fontSize = 14.sp, color = HbColors.Graphite)
            }
        },
    )
}

@Composable
fun ToastHost(toast: ToastEvent?, modifier: Modifier = Modifier) {
    AnimatedVisibility(
        visible = toast != null,
        enter = fadeIn(tween(160)) + slideInVertically(tween(200)) { it / 2 },
        exit = fadeOut(tween(180)) + slideOutVertically(tween(180)) { it / 2 },
        modifier = modifier,
    ) {
        val text = toast?.text.orEmpty()
        if (text.isNotEmpty()) {
            Row(
                modifier = Modifier
                    .padding(horizontal = 24.dp)
                    .clip(RoundedCornerShape(50))
                    .background(HbColors.Charcoal)
                    .padding(horizontal = 16.dp, vertical = 10.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                Box(Modifier.size(6.dp).clip(CircleShape).background(HbColors.BrandOrange))
                Text(
                    text = text,
                    style = MaterialTheme.typography.bodySmall.copy(color = Color.White, fontWeight = FontWeight.Medium),
                    maxLines = 2,
                )
            }
        }
    }
}

@Composable
fun BleReconnectBanner(
    link: BleLinkState,
    message: String?,
    onReconnect: () -> Unit,
    modifier: Modifier = Modifier,
) {
    if (link == BleLinkState.Connected) return
    val busy = link == BleLinkState.Reconnecting || link == BleLinkState.Connecting
    val fg = if (busy) HbColors.Warning else HbColors.Error
    val bg = if (busy) HbColors.WarningBg else HbColors.ErrorBg
    val shape = RoundedCornerShape(14.dp)
    val text = when {
        !message.isNullOrBlank() -> message
        busy -> "BLE 控制连接断开，正在自动重连…"
        else -> "BLE 控制连接已断开，请重新连接控制设备"
    }
    Row(
        modifier = modifier
            .fillMaxWidth()
            .padding(horizontal = 16.dp, vertical = 6.dp)
            .clip(shape)
            .background(bg)
            .border(1.dp, fg.copy(alpha = 0.25f), shape)
            .padding(horizontal = 12.dp, vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        if (busy) {
            CircularProgressIndicator(modifier = Modifier.size(14.dp), color = fg, strokeWidth = 2.dp)
        } else {
            Icon(Icons.Rounded.BluetoothDisabled, contentDescription = null, tint = fg, modifier = Modifier.size(16.dp))
        }
        Spacer(Modifier.width(8.dp))
        Text(
            text = text,
            modifier = Modifier.weight(1f),
            style = MaterialTheme.typography.bodySmall.copy(color = fg, fontWeight = FontWeight.Medium),
            maxLines = 2,
        )
        Text(
            text = if (busy) "立即重连" else "重连",
            modifier = Modifier
                .clip(RoundedCornerShape(8.dp))
                .clickable(onClick = onReconnect)
                .padding(horizontal = 8.dp, vertical = 4.dp),
            style = MaterialTheme.typography.labelMedium.copy(color = fg, fontWeight = FontWeight.Bold),
        )
    }
}

/** Label/value row for diagnostics and detail panels. */
@Composable
fun InfoRow(
    label: String,
    value: String,
    modifier: Modifier = Modifier,
    mono: Boolean = false,
    valueColor: Color = HbColors.Charcoal,
) {
    Row(
        modifier = modifier.fillMaxWidth().padding(vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(
            text = label,
            style = MaterialTheme.typography.bodySmall.copy(color = HbColors.Graphite),
            modifier = Modifier.width(96.dp),
        )
        Text(
            text = value,
            style = if (mono) MonoValueStyle.copy(color = valueColor, fontSize = 12.sp) else MaterialTheme.typography.bodyMedium.copy(color = valueColor, fontWeight = FontWeight.Medium),
            modifier = Modifier.weight(1f),
        )
    }
}
