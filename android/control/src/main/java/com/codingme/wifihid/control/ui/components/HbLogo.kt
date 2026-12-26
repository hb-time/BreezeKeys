package com.codingme.wifihid.control.ui.components

import com.codingme.wifihid.control.ui.theme.BreezeTheme

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.codingme.wifihid.control.ui.theme.FredokaFamily
import com.codingme.wifihid.control.ui.theme.HbColors

/**
 * The HB brand mark: a minimal geometric charcoal sloth hanging by one arm from
 * an amber balloon printed with a rounded white "HB" wordmark. Flat vector only
 * (no 3D, no gradients, no shadows), drawn on a transparent background.
 */
@Composable
fun HbLogo(
    modifier: Modifier = Modifier,
    size: Dp = 40.dp,
) {
    Box(modifier = modifier.size(size)) {
        val charcoal = BreezeTheme.colors.onSurface
        val orange = BreezeTheme.colors.brand
        Canvas(modifier = Modifier.fillMaxSize()) {
            val w = this.size.width
            val h = this.size.height

            // Balloon + knot
            drawOval(
                color = orange,
                topLeft = Offset(w * 0.36f, h * 0.02f),
                size = Size(w * 0.50f, h * 0.56f),
            )
            val knot = Path().apply {
                moveTo(w * 0.575f, h * 0.57f)
                lineTo(w * 0.645f, h * 0.57f)
                lineTo(w * 0.61f, h * 0.645f)
                close()
            }
            drawPath(knot, orange)

            // String from knot to the sloth's gripping hand
            drawLine(
                color = charcoal,
                start = Offset(w * 0.61f, h * 0.64f),
                end = Offset(w * 0.50f, h * 0.67f),
                strokeWidth = w * 0.028f,
                cap = StrokeCap.Round,
            )

            // Raised arm + hand holding the string
            drawLine(
                color = charcoal,
                start = Offset(w * 0.365f, h * 0.715f),
                end = Offset(w * 0.495f, h * 0.655f),
                strokeWidth = w * 0.085f,
                cap = StrokeCap.Round,
            )
            drawCircle(color = charcoal, radius = w * 0.046f, center = Offset(w * 0.50f, h * 0.652f))

            // Body
            drawOval(
                color = charcoal,
                topLeft = Offset(w * 0.175f, h * 0.80f),
                size = Size(w * 0.25f, h * 0.19f),
            )
            // Second arm stub
            drawLine(
                color = charcoal,
                start = Offset(w * 0.205f, h * 0.865f),
                end = Offset(w * 0.155f, h * 0.905f),
                strokeWidth = w * 0.07f,
                cap = StrokeCap.Round,
            )
            // Feet
            drawCircle(color = charcoal, radius = w * 0.038f, center = Offset(w * 0.24f, h * 0.965f))
            drawCircle(color = charcoal, radius = w * 0.038f, center = Offset(w * 0.35f, h * 0.965f))

            // Head
            drawCircle(color = charcoal, radius = w * 0.135f, center = Offset(w * 0.30f, h * 0.725f))
            // Face mask patches
            drawOval(
                color = Color.White,
                topLeft = Offset(w * 0.213f, h * 0.683f),
                size = Size(w * 0.078f, h * 0.088f),
            )
            drawOval(
                color = Color.White,
                topLeft = Offset(w * 0.313f, h * 0.683f),
                size = Size(w * 0.078f, h * 0.088f),
            )
            // Eyes
            drawCircle(color = charcoal, radius = w * 0.016f, center = Offset(w * 0.252f, h * 0.732f))
            drawCircle(color = charcoal, radius = w * 0.016f, center = Offset(w * 0.352f, h * 0.732f))
            // Nose
            drawOval(
                color = charcoal,
                topLeft = Offset(w * 0.277f, h * 0.762f),
                size = Size(w * 0.046f, h * 0.034f),
            )
        }

        // Rounded white "HB" wordmark centered inside the balloon.
        Box(
            modifier = Modifier
                .offset(x = size * 0.375f, y = size * 0.075f)
                .size(width = size * 0.47f, height = size * 0.46f),
            contentAlignment = Alignment.Center,
        ) {
            Text(
                text = "HB",
                color = Color.White,
                fontFamily = FredokaFamily,
                fontWeight = FontWeight.Bold,
                fontSize = (size.value * 0.185f).sp,
                letterSpacing = (-0.4).sp,
                maxLines = 1,
            )
        }
    }
}

/** HB mark + "BreezeKeys / CONTROL TERMINAL" lockup used in headers. */
@Composable
fun HbWordmark(
    modifier: Modifier = Modifier,
    onDark: Boolean = false,
    compact: Boolean = false,
) {
    Row(modifier = modifier, verticalAlignment = Alignment.CenterVertically) {
        Column {
            Text(
                text = "BreezeKeys",
                fontFamily = FredokaFamily,
                fontWeight = FontWeight.Bold,
                fontSize = if (compact) 18.sp else 20.sp,
                color = if (onDark) Color.White else BreezeTheme.colors.onSurface,
                lineHeight = if (compact) 20.sp else 22.sp,
            )
            Spacer(Modifier.height(1.dp))
            Text(
                text = "CONTROL TERMINAL",
                fontFamily = com.codingme.wifihid.control.ui.theme.JakartaFamily,
                fontWeight = FontWeight.SemiBold,
                fontSize = if (compact) 8.sp else 9.sp,
                letterSpacing = 1.4.sp,
                color = if (onDark) BreezeTheme.colors.brand else BreezeTheme.colors.brand,
                lineHeight = 11.sp,
            )
        }
    }
}

/** Large empty-state lockup with generous whitespace around the HB mark. */
@Composable
fun HbEmptyLogo(modifier: Modifier = Modifier, size: Dp = 96.dp) {
    Box(modifier = modifier, contentAlignment = Alignment.Center) {
        val halo = BreezeTheme.colors.activeSurface
        Canvas(modifier = Modifier.size(size)) {
            // Soft warm halo behind the flat mark
            drawCircle(color = halo, radius = this.size.minDimension * 0.50f)
        }
        HbLogo(size = size * 0.74f)
    }
}
