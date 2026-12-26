package com.codingme.wifihid.control.ui.theme

import androidx.compose.runtime.Composable
import androidx.compose.runtime.Immutable
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.graphics.Color

/**
 * Adaptive semantic colors for the v2 design system. Pages must read
 * [BreezeTheme.colors] instead of the static [HbColors] constants so the
 * light/dark scheme stays consistent.
 */
@Immutable
data class BreezeColors(
    val brand: Color,
    val action: Color,
    val onAction: Color,
    val actionPressed: Color,
    val indicator: Color,
    val activeSurface: Color,
    val activeBorder: Color,
    val surface: Color,
    val background: Color,
    val surfaceSubtle: Color,
    val onSurface: Color,
    val onSurfaceVariant: Color,
    val muted: Color,
    val border: Color,
    val borderStrong: Color,
    val mutedSurface: Color,
    val successText: Color,
    val successBg: Color,
    val warningText: Color,
    val warningBg: Color,
    val errorText: Color,
    val errorBg: Color,
)

val LightBreezeColors = BreezeColors(
    brand = HbColors.BrandOrange,
    action = HbColors.ActionOrange,
    onAction = HbColors.White,
    actionPressed = HbColors.ActionOrangePressed,
    indicator = HbColors.IndicatorOrange,
    activeSurface = HbColors.OrangeWash,
    activeBorder = HbColors.IndicatorOrange,
    surface = HbColors.White,
    background = HbColors.Background,
    surfaceSubtle = HbColors.SurfaceSubtle,
    onSurface = HbColors.Charcoal,
    onSurfaceVariant = HbColors.Graphite,
    muted = HbColors.Muted,
    border = HbColors.Border,
    borderStrong = HbColors.BorderStrong,
    mutedSurface = HbColors.MutedSurface,
    successText = HbColors.Success,
    successBg = HbColors.SuccessBg,
    warningText = HbColors.Warning,
    warningBg = HbColors.WarningBg,
    errorText = HbColors.Error,
    errorBg = HbColors.ErrorBg,
)

val DarkBreezeColors = BreezeColors(
    brand = HbColors.BrandOrange,
    // Dark mode uses the brand orange with graphite content (6.59:1).
    action = HbColors.BrandOrange,
    onAction = HbColors.Charcoal,
    actionPressed = Color(0xFFE67300),
    indicator = HbColors.BrandOrange,
    activeSurface = Color(0x26FF8000),
    activeBorder = HbColors.BrandOrange,
    surface = HbColors.DarkSurface,
    background = HbColors.DarkPageBg,
    surfaceSubtle = HbColors.DarkSurfaceElevated,
    onSurface = HbColors.DarkTextPrimary,
    onSurfaceVariant = HbColors.DarkTextSecondary,
    muted = Color(0xFF8B90A0),
    border = HbColors.DarkBorder,
    borderStrong = Color(0xFF4B4E5E),
    mutedSurface = HbColors.DarkSurfaceElevated,
    successText = Color(0xFF6EE7B7),
    successBg = Color(0xFF064E3B),
    warningText = Color(0xFFFCD34D),
    warningBg = Color(0xFF451A03),
    errorText = Color(0xFFFCA5A5),
    errorBg = Color(0xFF450A0A),
)

val LocalBreezeColors = staticCompositionLocalOf { LightBreezeColors }

object BreezeTheme {
    val colors: BreezeColors
        @Composable get() = LocalBreezeColors.current
}
