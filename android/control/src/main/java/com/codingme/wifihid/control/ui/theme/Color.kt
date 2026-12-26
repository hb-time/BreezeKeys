package com.codingme.wifihid.control.ui.theme

import androidx.compose.ui.graphics.Color

/**
 * BreezeKeys design tokens v2 — synced with design/tokens.json.
 *
 * Brand orange (0xFFFF8000) is an accent only: pair it with graphite text
 * (6.59:1); white text on the orange must use ActionOrange (#B84B00, 5.19:1).
 */
object HbColors {
    val BrandOrange = Color(0xFFFF8000)
    val OrangeLight = Color(0xFFFF9F2A)
    val Charcoal = Color(0xFF1E1E24)
    val White = Color(0xFFFFFFFF)

    /** White-text primary action (WCAG AA 5.19:1 on #FFFFFF). */
    val ActionOrange = Color(0xFFB84B00)
    val ActionOrangePressed = Color(0xFF8F3A00)
    /** Non-text borders/icons on light surfaces (4.64:1 on white). */
    val IndicatorOrange = Color(0xFFC45100)
    val OrangeSoftBorder = Color(0xFFF29D52)

    /** Legacy alias kept for existing call sites; points at the action tone. */
    val DeepOrange = ActionOrange
    val OrangeWash = Color(0xFFFFF4EB)
    val Graphite = Color(0xFF525560)
    val Muted = Color(0xFF646875)
    val Border = Color(0xFFE2E4EA)
    val Background = Color(0xFFF4F5F7)
    val SurfaceSubtle = Color(0xFFF9FAFB)
    val BorderStrong = Color(0xFFC8CCD6)

    val DarkPageBg = Color(0xFF121317)
    val DarkSurface = Color(0xFF1E1E24)
    val DarkSurfaceElevated = Color(0xFF272830)
    val DarkBorder = Color(0xFF343642)
    val DarkPrimarySoft = Color(0x24FF8000)
    val DarkTextPrimary = Color(0xFFF3F4F6)
    val DarkTextSecondary = Color(0xFFA1A5B2)

    // Semantic text tones are >=4.5:1 on their soft backgrounds.
    val Success = Color(0xFF166534)
    val SuccessBg = Color(0xFFECFDF5)
    val Warning = Color(0xFF92400E)
    val WarningBg = Color(0xFFFEF3C7)
    val Error = Color(0xFFB91C1C)
    val ErrorBg = Color(0xFFFEF2F2)
    val MutedSurface = Color(0xFFF3F4F6)
}
