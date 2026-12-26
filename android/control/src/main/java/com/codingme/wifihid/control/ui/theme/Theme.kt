package com.codingme.wifihid.control.ui.theme

import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Shapes
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.unit.dp

private val HbLightColorScheme = lightColorScheme(
    primary = HbColors.ActionOrange,
    onPrimary = Color.White,
    primaryContainer = HbColors.OrangeWash,
    onPrimaryContainer = HbColors.Charcoal,
    secondary = HbColors.IndicatorOrange,
    onSecondary = Color.White,
    secondaryContainer = HbColors.OrangeWash,
    onSecondaryContainer = HbColors.Charcoal,
    tertiary = HbColors.Charcoal,
    onTertiary = HbColors.White,
    background = HbColors.Background,
    onBackground = HbColors.Charcoal,
    surface = HbColors.White,
    onSurface = HbColors.Charcoal,
    surfaceVariant = HbColors.SurfaceSubtle,
    onSurfaceVariant = HbColors.Graphite,
    outline = HbColors.Border,
    outlineVariant = HbColors.Border,
    error = HbColors.Error,
    onError = HbColors.White,
    errorContainer = HbColors.ErrorBg,
    onErrorContainer = HbColors.Error,
)

@Suppress("unused")
private val HbDarkColorScheme = darkColorScheme(
    primary = HbColors.BrandOrange,
    onPrimary = HbColors.Charcoal,
    primaryContainer = HbColors.DarkPrimarySoft,
    onPrimaryContainer = HbColors.DarkTextPrimary,
    background = HbColors.DarkPageBg,
    onBackground = HbColors.DarkTextPrimary,
    surface = HbColors.DarkSurface,
    onSurface = HbColors.DarkTextPrimary,
    surfaceVariant = HbColors.DarkSurfaceElevated,
    onSurfaceVariant = HbColors.DarkTextSecondary,
    outline = HbColors.DarkBorder,
    error = Color(0xFFFCA5A5),
    onError = HbColors.Charcoal,
)

private val HbShapes = Shapes(
    extraSmall = RoundedCornerShape(6.dp),
    small = RoundedCornerShape(8.dp),
    medium = RoundedCornerShape(12.dp),
    large = RoundedCornerShape(16.dp),
    extraLarge = RoundedCornerShape(24.dp),
)

@Composable
fun WifiHidControlTheme(
    darkTheme: Boolean = isSystemInDarkTheme(),
    content: @Composable () -> Unit,
) {
    CompositionLocalProvider(
        LocalBreezeColors provides if (darkTheme) DarkBreezeColors else LightBreezeColors,
    ) {
        MaterialTheme(
            colorScheme = if (darkTheme) HbDarkColorScheme else HbLightColorScheme,
            typography = AppTypography,
            shapes = HbShapes,
            content = content,
        )
    }
}
