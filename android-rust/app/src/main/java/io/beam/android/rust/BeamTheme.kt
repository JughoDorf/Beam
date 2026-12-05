package io.beam.android.rust

import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.tween
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.focusGroup
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusDirection
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.focusRestorer
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

internal data class Palette(
    val background: Long, val surface: Long, val panel: Long, val outline: Long,
    val accent: Long, val onAccent: Long, val selected: Long, val preview: Long,
)

internal fun paletteFor(profile: Profile): Palette = when (profile) {
    Profile.FullCapture -> Palette(0xFF0B111E, 0xFF131C2E, 0xFF0F1729, 0xFF263652,
        0xFF3B82F6, 0xFFFFFFFF, 0xFF1C345E, 0xFF0D1422)
    Profile.Work -> Palette(0xFF171E19, 0xFF222C25, 0xFF1D261F, 0xFF384A3D,
        0xFF87B49A, 0xFF16271C, 0xFF304539, 0xFF1B241E)
}

internal val LocalBeamPreview = staticCompositionLocalOf { Color(0xFF0D1422) }
internal val LocalBeamForm = staticCompositionLocalOf { FormFactor.Phone }
internal val CardShape = RoundedCornerShape(12.dp)
internal val ActionShape = RoundedCornerShape(9.dp)

@Composable
internal fun BeamTheme(profile: Profile, form: FormFactor, content: @Composable () -> Unit) {
    val values = paletteFor(profile)
    val bg by animateColorAsState(Color(values.background), tween(180), label = "Background")
    val surface by animateColorAsState(Color(values.surface), tween(180), label = "Card")
    val panel by animateColorAsState(Color(values.panel), tween(180), label = "Header")
    val outline by animateColorAsState(Color(values.outline), tween(180), label = "Outline")
    val accent by animateColorAsState(Color(values.accent), tween(180), label = "Accent")
    val onAccent by animateColorAsState(Color(values.onAccent), tween(180), label = "Button label")
    val selected by animateColorAsState(Color(values.selected), tween(180), label = "Active chip")
    val preview by animateColorAsState(Color(values.preview), tween(180), label = "Preview")
    val type = Typography()
    val scale = if (form == FormFactor.TV) type.copy(
        bodyMedium = type.bodyMedium.copy(fontSize = 17.sp, lineHeight = 24.sp),
        bodyLarge = type.bodyLarge.copy(fontSize = 19.sp, lineHeight = 26.sp),
        labelLarge = type.labelLarge.copy(fontSize = 16.sp),
        titleMedium = type.titleMedium.copy(fontSize = 21.sp),
    ) else type
    CompositionLocalProvider(LocalBeamPreview provides preview, LocalBeamForm provides form) {
        MaterialTheme(
            colorScheme = darkColorScheme(primary = accent, onPrimary = onAccent, background = bg,
                surface = surface, surfaceContainer = panel, outline = outline, secondaryContainer = selected,
                onSecondaryContainer = Color(0xFFF1F5F9), onBackground = Color(0xFFF1F5F9),
                onSurface = Color(0xFFF1F5F9), onSurfaceVariant = Color(0xFFABB9CC),
                error = Color(0xFFFCA5A5)),
            typography = scale,
            content = {
                CompositionLocalProvider(LocalContentColor provides MaterialTheme.colorScheme.onBackground,
                    content = content)
            },
        )
    }
}

@Composable
internal fun BeamPanel(modifier: Modifier = Modifier, content: @Composable ColumnScope.() -> Unit) {
    Column(modifier.clip(CardShape).background(MaterialTheme.colorScheme.surface)
        .border(1.dp, MaterialTheme.colorScheme.outline, CardShape).padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp), content = content)
}

@Composable
internal fun BeamAction(
    label: String,
    modifier: Modifier = Modifier,
    primary: Boolean = false,
    active: Boolean = false,
    enabled: Boolean = true,
    glyph: Glyph? = null,
    iconOnly: Boolean = false,
    onClick: () -> Unit,
) {
    var focused by remember { mutableStateOf(false) }
    val colors = MaterialTheme.colorScheme
    val focusedColor = if (primary) colors.onPrimary else colors.primary
    val fill by animateColorAsState(when {
        primary && enabled -> colors.primary
        active || focused -> colors.secondaryContainer
        else -> colors.surface
    }, tween(120), label = "Action")
    val labelColor = when {
        !enabled -> colors.onSurfaceVariant.copy(alpha = 0.62f)
        primary -> colors.onPrimary
        else -> colors.onSurface
    }
    Row(
        modifier.heightIn(min = 48.dp).widthIn(min = 48.dp).onFocusChanged { focused = it.isFocused }
            .clip(ActionShape).background(fill)
            .border(if (focused) 2.dp else 1.dp, when {
                focused -> focusedColor
                active -> colors.primary
                primary && enabled -> colors.primary
                else -> colors.outline
            }, ActionShape)
            .then(if (iconOnly) Modifier.semantics { contentDescription = label } else Modifier)
            .clickable(enabled = enabled, role = Role.Button, onClick = onClick)
            .padding(horizontal = if (iconOnly) 9.dp else 12.dp, vertical = 7.dp),
        horizontalArrangement = Arrangement.spacedBy(8.dp, Alignment.CenterHorizontally),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        if (glyph != null) BeamGlyph(glyph, labelColor)
        if (!iconOnly) Text(label, color = labelColor, style = MaterialTheme.typography.labelLarge,
            maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
}

@Composable
internal fun BeamHeader(title: String?, back: (() -> Unit)?, actions: @Composable RowScope.() -> Unit = {}) {
    Row(Modifier.fillMaxWidth().padding(bottom = 12.dp), horizontalArrangement = Arrangement.spacedBy(8.dp),
        verticalAlignment = Alignment.CenterVertically) {
        if (back == null) {
            Image(painterResource(R.mipmap.ic_launcher_foreground), null, Modifier.size(44.dp))
        } else {
            BeamAction("Назад", glyph = Glyph.Back, iconOnly = true, onClick = back)
        }
        Text(title ?: "Beam", Modifier.weight(1f), fontSize = 24.sp, fontWeight = FontWeight.SemiBold,
            maxLines = 1, overflow = TextOverflow.Ellipsis)
        actions()
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
internal fun BeamChoiceSurface(title: String, dismiss: () -> Unit, focusBack: Boolean = true,
    content: @Composable ColumnScope.() -> Unit) {
    val form = LocalBeamForm.current
    val body: @Composable () -> Unit = {
        Column(Modifier.fillMaxWidth().heightIn(max = 440.dp).verticalScroll(rememberScrollState())
            .padding(horizontal = 16.dp, vertical = 12.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Text(title, style = MaterialTheme.typography.titleLarge)
            content()
            val first = remember { FocusRequester() }
            BeamAction("Назад", Modifier.align(Alignment.End).focusRequester(first), onClick = dismiss)
            if (focusBack) InitialTvFocus(first)
        }
    }
    if (form == FormFactor.Phone) {
        ModalBottomSheet(onDismissRequest = dismiss, containerColor = MaterialTheme.colorScheme.surface,
            contentWindowInsets = { WindowInsets.safeDrawing }) { body() }
    } else {
        androidx.compose.ui.window.Dialog(onDismissRequest = dismiss) {
            Surface(shape = CardShape, color = MaterialTheme.colorScheme.surface,
                border = BorderStroke(1.dp, MaterialTheme.colorScheme.outline)) { body() }
        }
    }
}

@Composable
internal fun InitialTvFocus(requester: FocusRequester) {
    if (LocalBeamForm.current == FormFactor.TV) LaunchedEffect(requester) {
        withFrameNanos { }
        // A lazy item can be outside the viewport after a window resize.
        runCatching { requester.requestFocus() }
    }
}

@Composable
internal fun Modifier.tvTextNavigation(
    up: FocusRequester? = null, down: FocusRequester? = null,
): Modifier {
    if (LocalBeamForm.current != FormFactor.TV) return this
    val focus = LocalFocusManager.current
    return onPreviewKeyEvent { event ->
        val key = event.nativeKeyEvent
        val direction = when (key.keyCode) {
            android.view.KeyEvent.KEYCODE_DPAD_UP -> FocusDirection.Up
            android.view.KeyEvent.KEYCODE_DPAD_DOWN -> FocusDirection.Down
            else -> null
        }
        if (direction == null) return@onPreviewKeyEvent false
        if (key.action == android.view.KeyEvent.ACTION_DOWN) {
            val target = if (direction == FocusDirection.Up) up else down
            if (target == null) focus.moveFocus(direction) else target.requestFocus()
        }
        true
    }
}

internal fun Modifier.beamFocusGroup() = focusRestorer().focusGroup()

internal enum class Glyph { Back, Add, Refresh, Settings, More, Monitor, Lock, Search }

@Composable
internal fun BeamGlyph(glyph: Glyph, color: Color, modifier: Modifier = Modifier) {
    Canvas(modifier.size(20.dp)) {
        fun point(x: Float, y: Float) = Offset(size.width * x / 24f, size.height * y / 24f)
        val stroke = 1.8.dp.toPx()
        fun line(x: Float, y: Float, a: Float, b: Float) {
            drawLine(color, point(x, y), point(a, b), stroke, StrokeCap.Round)
        }
        fun box(x: Float, y: Float, w: Float, h: Float) {
            drawRect(color, point(x, y), Size(size.width * w / 24, size.height * h / 24), style = Stroke(stroke))
        }
        when (glyph) {
            Glyph.Back -> { line(5f, 12f, 20f, 12f); line(5f, 12f, 11f, 6f); line(5f, 12f, 11f, 18f) }
            Glyph.Add -> { line(4f, 12f, 20f, 12f); line(12f, 4f, 12f, 20f) }
            Glyph.More -> for (y in listOf(5f, 12f, 19f)) drawCircle(color, stroke, point(12f, y))
            Glyph.Monitor -> { box(3f, 4f, 18f, 12f); line(12f, 16f, 12f, 20f); line(7f, 20f, 17f, 20f) }
            Glyph.Lock -> {
                box(5f, 10f, 14f, 11f)
                drawArc(color, 180f, 180f, false, point(8f, 3f),
                    Size(size.width / 3, size.height / 2.4f), style = Stroke(stroke))
                line(12f, 14f, 12f, 17f)
            }
            Glyph.Search -> {
                drawCircle(color, size.width * .25f, point(10f, 10f), style = Stroke(stroke))
                line(15f, 15f, 21f, 21f)
            }
            Glyph.Refresh -> {
                drawArc(color, 35f, 280f, false, point(4f, 4f),
                    Size(size.width * 2 / 3, size.height * 2 / 3), style = Stroke(stroke))
                line(20f, 4f, 20f, 10f); line(20f, 10f, 14f, 10f)
            }
            Glyph.Settings -> for (y in listOf(5f, 12f, 19f)) {
                line(3f, y, 21f, y)
                drawCircle(color, stroke * 1.4f, point(if (y == 12f) 15f else 8f, y))
            }
        }
    }
}

