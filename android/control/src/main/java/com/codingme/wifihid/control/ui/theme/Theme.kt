package com.codingme.wifihid.control.ui.theme

import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Shapes
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.unit.dp

private val HbColorScheme = lightColorScheme(
    primary = HbColors.BrandOrange,
    onPrimary = HbColors.White,
    primaryContainer = HbColors.OrangeWash,
    onPrimaryContainer = HbColors.Charcoal,
    secondary = HbColors.OrangeLight,
    onSecondary = HbColors.Charcoal,
    secondaryContainer = HbColors.OrangeWash,
    onSecondaryContainer = HbColors.Charcoal,
    tertiary = HbColors.Charcoal,
    onTertiary = HbColors.White,
    background = HbColors.Background,
    onBackground = HbColors.Charcoal,
    surface = HbColors.White,
    onSurface = HbColors.Charcoal,
    surfaceVariant = HbColors.Background,
    onSurfaceVariant = HbColors.Graphite,
    outline = HbColors.Border,
    outlineVariant = HbColors.Border,
    error = HbColors.Error,
    onError = HbColors.White,
    errorContainer = HbColors.ErrorBg,
    onErrorContainer = HbColors.Error,
)

private val HbShapes = Shapes(
    extraSmall = RoundedCornerShape(8.dp),
    small = RoundedCornerShape(12.dp),
    medium = RoundedCornerShape(16.dp),
    large = RoundedCornerShape(22.dp),
    extraLarge = RoundedCornerShape(28.dp),
)

@Composable
fun WifiHidControlTheme(content: @Composable () -> Unit) {
    MaterialTheme(
        colorScheme = HbColorScheme,
        typography = AppTypography,
        shapes = HbShapes,
        content = content,
    )
}
