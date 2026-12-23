package com.codingme.wifihid.ui

import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.Color

/**
 * BreezeKeys palette, synced with design/tokens.json (HB brand: orange
 * #FF8000, accent #FF9F2A, charcoal #1E1E24, warm surfaces).
 */
private val LightColors = lightColorScheme(
    primary = Color(0xFFFF8000),
    onPrimary = Color(0xFFFFFFFF),
    primaryContainer = Color(0xFFFFF3E6),
    onPrimaryContainer = Color(0xFF1E1E24),
    secondary = Color(0xFFFF9F2A),
    onSecondary = Color(0xFF1E1E24),
    secondaryContainer = Color(0xFFFFF3E6),
    onSecondaryContainer = Color(0xFF1E1E24),
    tertiary = Color(0xFF1E1E24),
    onTertiary = Color(0xFFFFFFFF),
    background = Color(0xFFF7F8FA),
    onBackground = Color(0xFF1E1E24),
    surface = Color(0xFFFFFFFF),
    onSurface = Color(0xFF1E1E24),
    surfaceVariant = Color(0xFFF7F8FA),
    onSurfaceVariant = Color(0xFF5A5A66),
    surfaceContainerLowest = Color(0xFFFFFFFF),
    surfaceContainerLow = Color(0xFFFFFFFF),
    surfaceContainer = Color(0xFFF7F8FA),
    surfaceContainerHigh = Color(0xFFF7F8FA),
    surfaceContainerHighest = Color(0xFFF1F2F5),
    surfaceDim = Color(0xFFE5E6EB),
    surfaceBright = Color(0xFFFFFFFF),
    outline = Color(0xFFE5E6EB),
    outlineVariant = Color(0xFFE5E6EB),
    error = Color(0xFFEF4444),
    onError = Color(0xFFFFFFFF),
    errorContainer = Color(0xFFFEF2F2),
    onErrorContainer = Color(0xFFEF4444),
)

private val DarkColors = darkColorScheme(
    primary = Color(0xFFFF9F2A),
    onPrimary = Color(0xFF1E1E24),
    primaryContainer = Color(0xFF2E2E38),
    onPrimaryContainer = Color(0xFFFFF3E6),
    secondary = Color(0xFFFF9F2A),
    onSecondary = Color(0xFF1E1E24),
    secondaryContainer = Color(0xFF2E2E38),
    onSecondaryContainer = Color(0xFFFFF3E6),
    tertiary = Color(0xFFFFF3E6),
    onTertiary = Color(0xFF1E1E24),
    background = Color(0xFF141418),
    onBackground = Color(0xFFF7F8FA),
    surface = Color(0xFF1E1E24),
    onSurface = Color(0xFFF7F8FA),
    surfaceVariant = Color(0xFF1E1E24),
    onSurfaceVariant = Color(0xFFB8B8C2),
    surfaceContainerLowest = Color(0xFF141418),
    surfaceContainerLow = Color(0xFF1E1E24),
    surfaceContainer = Color(0xFF1E1E24),
    surfaceContainerHigh = Color(0xFF25252D),
    surfaceContainerHighest = Color(0xFF2E2E38),
    surfaceDim = Color(0xFF101014),
    surfaceBright = Color(0xFF25252D),
    outline = Color(0xFF2E2E38),
    outlineVariant = Color(0xFF2E2E38),
    error = Color(0xFFEF4444),
    onError = Color(0xFFFFFFFF),
    errorContainer = Color(0xFF2E2E38),
    onErrorContainer = Color(0xFFFF9F2A),
)

@Composable
fun WifiHidTheme(
    darkTheme: Boolean = isSystemInDarkTheme(),
    content: @Composable () -> Unit,
) {
    MaterialTheme(colorScheme = if (darkTheme) DarkColors else LightColors, content = content)
}
