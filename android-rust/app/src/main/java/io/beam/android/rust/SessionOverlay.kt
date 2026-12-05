package io.beam.android.rust

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.slideOutVertically
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.focusRestorer
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.flow.StateFlow
import java.util.Locale
import kotlin.math.roundToInt

internal data class SessionUi(
    val running: Boolean = false,
    val message: String = "Подключение…",
    val menu: Boolean = false,
    val keyboard: Boolean = false,
    val inPip: Boolean = false,
    val viewOnly: Boolean = true,
    val audible: Boolean = false,
    val stretch: Boolean = false,
    val touch: TouchMode = TouchMode.Direct,
    val captured: Boolean = false,
    val stats: Boolean = false,
    val screens: List<RemoteDisplay> = emptyList(),
)

internal data class LiveStats(
    val decoder: String = "", val fps: Double? = null, val bitrate: Double? = null,
    val rtt: Int? = null, val decode: Double? = null, val jitter: Double? = null,
    val before: Double? = null, val after: Double? = null, val abr: Boolean = false,
)

internal enum class SessionAction { Mode, Sound, Stretch, Pip, Direct, Trackpad, Capture, Release,
    Keyboard, Stats, Screens, SecureAttention, ClipboardSend, ClipboardReceive, Disconnect }

@Composable
internal fun HudPill(toast: HudToast?, modifier: Modifier = Modifier) {
    AnimatedVisibility(toast != null, modifier, enter = fadeIn() + slideInVertically { -it / 4 },
        exit = fadeOut() + slideOutVertically { -it / 4 }) {
        toast?.let {
            val colors = MaterialTheme.colorScheme
            val accent = if (it.warning) colors.error else colors.primary
            Row(Modifier.widthIn(max = 530.dp).padding(horizontal = 8.dp)
                .background(colors.surfaceContainer.copy(alpha = .94f), CircleShape)
                .border(1.dp, accent.copy(alpha = .72f), CircleShape)
                .padding(horizontal = 14.dp, vertical = 9.dp), verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Box(Modifier.size(7.dp).background(accent, CircleShape))
                Text(it.text, style = MaterialTheme.typography.bodyMedium, color = colors.onSurface)
            }
        }
    }
}

@Composable
internal fun SessionOverlay(
    ui: SessionUi, config: DeviceOptions, television: Boolean,
    stats: StateFlow<LiveStats>, toasts: StateFlow<HudToast?>, clipboard: Boolean,
    pip: Boolean, menu: () -> Unit, action: (SessionAction) -> Unit, special: (Int) -> Unit,
    screen: (RemoteDisplay) -> Unit, position: (Float, Float) -> Unit,
) {
    if (ui.inPip) return
    BoxWithConstraints(Modifier.fillMaxSize().windowInsetsPadding(WindowInsets.safeDrawing).padding(10.dp)) {
        val toast by toasts.collectAsState()
        if (ui.message.isNotEmpty() && toast == null) {
            HudPill(HudToast(ui.message, null, false), Modifier.align(Alignment.TopCenter))
        }
        if (ui.stats && ui.running && !ui.menu) StatsHud(stats, Modifier.align(Alignment.TopEnd).padding(top = 42.dp))
        if (config.beamButton && (!television || config.tvButton) && !ui.menu && !ui.captured && !ui.keyboard) {
            val density = LocalDensity.current
            val size = config.buttonSize.dp
            val width = with(density) { (maxWidth - size).toPx() }.coerceAtLeast(1f)
            val height = with(density) { (maxHeight - size).toPx() }.coerceAtLeast(1f)
            var x by remember { mutableFloatStateOf(config.buttonX) }
            var y by remember { mutableFloatStateOf(config.buttonY) }
            Box(Modifier.offset { IntOffset((width * x).roundToInt(), (height * y).roundToInt()) }
                .size(size).alpha(config.buttonOpacity / 100f)
                .pointerInput(width, height) {
                    detectDragGestures(onDragEnd = { position(x, y) }) { change, delta ->
                        change.consume()
                        x = (x + delta.x / width).coerceIn(0f, 1f)
                        y = (y + delta.y / height).coerceIn(0f, 1f)
                    }
                }, Alignment.Center) {
                BeamAction("Открыть меню Beam", Modifier.fillMaxSize(), glyph = Glyph.More, iconOnly = true,
                    onClick = menu)
                Image(painterResource(R.mipmap.ic_launcher_foreground), null, Modifier.size((size.value * .62f).dp)
                    .background(MaterialTheme.colorScheme.surface, CircleShape))
            }
        }
        if (ui.menu) {
            val menuHeight = maxHeight
            val first = remember { FocusRequester() }
            Box(Modifier.fillMaxSize().background(MaterialTheme.colorScheme.background.copy(alpha = .66f)),
                Alignment.Center) {
                LazyColumn(Modifier.widthIn(max = 580.dp).fillMaxWidth().heightIn(max = menuHeight)
                    .background(MaterialTheme.colorScheme.surface.copy(alpha = .98f), CardShape)
                    .border(1.dp, MaterialTheme.colorScheme.outline, CardShape).focusRestorer(),
                    verticalArrangement = Arrangement.spacedBy(6.dp), contentPadding = PaddingValues(14.dp)) {
                    item {
                        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                            Text("Beam", Modifier.weight(1f), style = MaterialTheme.typography.titleLarge)
                            BeamAction("Продолжить", Modifier.focusRequester(first), onClick = menu)
                        }
                    }
                    item {
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            BeamAction(if (ui.viewOnly) "Управление" else "Только просмотр", Modifier.weight(1f),
                                enabled = ui.running, onClick = { action(SessionAction.Mode) })
                            BeamAction(if (ui.audible) "Выключить звук" else "Включить звук", Modifier.weight(1f),
                                onClick = { action(SessionAction.Sound) })
                        }
                    }
                    item {
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            BeamAction(if (ui.stretch) "Пропорции" else "Растянуть", Modifier.weight(1f),
                                onClick = { action(SessionAction.Stretch) })
                            if (pip) BeamAction("Картинка в картинке", Modifier.weight(1f), enabled = ui.running,
                                onClick = { action(SessionAction.Pip) })
                        }
                    }
                    item {
                        LazyRow(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                            item { BeamAction("Тачпад", active = ui.touch == TouchMode.Trackpad) { action(SessionAction.Trackpad) } }
                            item { BeamAction("Прямой тач", active = ui.touch == TouchMode.Direct) { action(SessionAction.Direct) } }
                            item { BeamAction("Захват мыши", active = ui.touch == TouchMode.Capture) { action(SessionAction.Capture) } }
                            if (ui.captured || ui.touch == TouchMode.Capture) item {
                                BeamAction("Освободить мышь") { action(SessionAction.Release) }
                            }
                        }
                    }
                    item {
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            BeamAction("Клавиатура", Modifier.weight(1f), enabled = !ui.viewOnly,
                                onClick = { action(SessionAction.Keyboard) })
                            BeamAction("Статистика", Modifier.weight(1f), active = ui.stats,
                                onClick = { action(SessionAction.Stats) })
                        }
                    }
                    item { BeamAction("Сменить монитор", Modifier.fillMaxWidth(), enabled = ui.running,
                        onClick = { action(SessionAction.Screens) }) }
                    items(ui.screens.size) { i ->
                        val display = ui.screens[i]
                        BeamAction(display.title + if (display.width > 0) " · ${display.width} × ${display.height}" else "",
                            Modifier.fillMaxWidth(), onClick = { screen(display) })
                    }
                    item { BeamAction("Отправить Ctrl+Alt+Del", Modifier.fillMaxWidth(), enabled = !ui.viewOnly,
                        onClick = { action(SessionAction.SecureAttention) }) }
                    if (clipboard && !ui.viewOnly) item {
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            BeamAction("Буфер → ПК", Modifier.weight(1f), onClick = { action(SessionAction.ClipboardSend) })
                            BeamAction("Буфер ← ПК", Modifier.weight(1f), onClick = { action(SessionAction.ClipboardReceive) })
                        }
                    }
                    item { BeamAction("Отключиться", Modifier.fillMaxWidth(), primary = true,
                        onClick = { action(SessionAction.Disconnect) }) }
                }
            }
            InitialTvFocus(first)
        }
        if (ui.keyboard) {
            LazyRow(Modifier.align(Alignment.BottomCenter).imePadding().fillMaxWidth()
                .background(MaterialTheme.colorScheme.surface.copy(alpha = .95f), CardShape).padding(6.dp),
                horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                item { BeamAction("Скрыть") { action(SessionAction.Keyboard) } }
                items(keyBar.size) { index ->
                    val (label, code) = keyBar[index]
                    BeamAction(label) { special(code) }
                }
                item { BeamAction("Ctrl+Alt+Del") { action(SessionAction.SecureAttention) } }
            }
        }
        HudPill(toast, Modifier.align(Alignment.TopCenter))
    }
}

private val keyBar = listOf("Esc" to 0x1b, "Tab" to 9, "Win" to 0x5b, "Ctrl" to LEFT_CTRL,
    "Alt" to LEFT_ALT) + (1..12).map { "F$it" to (0x6f + it) }

@Composable
private fun StatsHud(flow: StateFlow<LiveStats>, modifier: Modifier) {
    val sample by flow.collectAsState()
    fun Number?.units(unit: String): String = when (this) {
        null -> "—"
        is Int -> "$this $unit"
        else -> String.format(Locale.ROOT, "%.1f %s", toDouble(), unit)
    }
    Column(modifier.background(MaterialTheme.colorScheme.surfaceContainer.copy(alpha = .90f), CardShape)
        .padding(12.dp), verticalArrangement = Arrangement.spacedBy(2.dp)) {
        Text("${sample.fps.units("FPS")}   ${sample.bitrate.units("Мбит/с")}", style = MaterialTheme.typography.titleSmall)
        Text("RTT ${sample.rtt.units("мс")}   Декодер ${sample.decode.units("мс")}")
        Text("Джиттер ${sample.jitter.units("мс")}   ABR ${if (sample.abr) "активен" else "—"}")
        Text("Потери до FEC ${sample.before.units("%")} · после ${sample.after.units("%")}")
        if (sample.decoder.isNotEmpty()) Text(sample.decoder, style = MaterialTheme.typography.bodySmall)
    }
}

