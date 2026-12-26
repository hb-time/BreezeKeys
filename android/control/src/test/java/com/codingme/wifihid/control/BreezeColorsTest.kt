package com.codingme.wifihid.control

import androidx.compose.ui.graphics.Color
import com.codingme.wifihid.control.ui.theme.DarkBreezeColors
import com.codingme.wifihid.control.ui.theme.LightBreezeColors
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow

/** WCAG 2.1 contrast checks for the v2 light/dark semantic tokens. */
class BreezeColorsTest {
    private fun channel(c: Float): Double {
        val s = c.toDouble()
        return if (s <= 0.03928) s / 12.92 else ((s + 0.055) / 1.055).pow(2.4)
    }

    private fun luminance(color: Color): Double =
        0.2126 * channel(color.red) + 0.7152 * channel(color.green) + 0.0722 * channel(color.blue)

    private fun ratio(a: Color, b: Color): Double {
        val la = luminance(a)
        val lb = luminance(b)
        return (max(la, lb) + 0.05) / (min(la, lb) + 0.05)
    }

    private fun assertText(name: String, fg: Color, bg: Color, min: Double = 4.5) {
        val r = ratio(fg, bg)
        assertTrue("$name contrast ${r} < $min", r >= min)
    }

    @Test
    fun lightTokensMeetWcag() {
        val c = LightBreezeColors
        assertText("onSurface/surface", c.onSurface, c.surface)
        assertText("onSurfaceVariant/surface", c.onSurfaceVariant, c.surface)
        assertText("muted/surface", c.muted, c.surface)
        assertText("onSurface/background", c.onSurface, c.background)
        assertText("onAction/action", c.onAction, c.action)
        assertText("success", c.successText, c.successBg)
        assertText("warning", c.warningText, c.warningBg)
        assertText("error", c.errorText, c.errorBg)
        assertText("non-text indicator/surface", c.indicator, c.surface, 3.0)
        assertText("decorative brand accent/surface", c.brand, c.surface, 2.4)
    }

    @Test
    fun darkTokensMeetWcag() {
        val c = DarkBreezeColors
        assertText("dark onSurface/surface", c.onSurface, c.surface)
        assertText("dark onSurfaceVariant/surface", c.onSurfaceVariant, c.surface)
        assertText("dark muted/surface", c.muted, c.surface)
        assertText("dark onSurface/background", c.onSurface, c.background)
        assertText("dark onAction/action", c.onAction, c.action)
        assertText("dark success", c.successText, c.successBg)
        assertText("dark warning", c.warningText, c.warningBg)
        assertText("dark error", c.errorText, c.errorBg)
        assertText("dark indicator/surface", c.indicator, c.surface, 3.0)
    }
}
