package io.beam.android.rust

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.GridItemSpan
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.focusRestorer
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.unit.dp

@Composable
internal fun ColumnScope.LogInBody(
    connection: Connection,
    onPassword: (String, String) -> Unit,
    onPin: () -> Unit,
) {
    var user by rememberSaveable(connection.host.id) { mutableStateOf("") }
    var secret by remember(connection.host.id) { mutableStateOf("") }
    var visible by remember { mutableStateOf(false) }
    val first = remember { FocusRequester() }
    val passwordFocus = remember { FocusRequester() }
    val revealFocus = remember { FocusRequester() }
    val enabled = !connection.busy
    val canSend = enabled && user.isNotBlank() && secret.isNotEmpty()
    val send = { if (canSend) { onPassword(user.trim(), secret); secret = "" } }
    Text("Вход в Beam", style = MaterialTheme.typography.titleLarge)
    Text(connection.host.address, color = MaterialTheme.colorScheme.onSurfaceVariant)
    connection.error?.let { Text(it, color = MaterialTheme.colorScheme.error) }
    connection.pin?.let { pin ->
        Text(pin, style = MaterialTheme.typography.headlineMedium, color = MaterialTheme.colorScheme.primary)
        Text("Введите этот PIN на компьютере, к которому подключаетесь.")
    }
    OutlinedTextField(user, { user = it }, Modifier.fillMaxWidth().focusRequester(first).tvTextNavigation(down = passwordFocus), enabled = enabled,
        label = { Text("Пользователь") }, singleLine = true, shape = ActionShape,
        keyboardOptions = KeyboardOptions(imeAction = ImeAction.Next))
    OutlinedTextField(secret, { secret = it }, Modifier.fillMaxWidth().focusRequester(passwordFocus).tvTextNavigation(up = first, down = revealFocus), enabled = enabled,
        label = { Text("Пароль") }, singleLine = true, shape = ActionShape,
        visualTransformation = if (visible) VisualTransformation.None else PasswordVisualTransformation(),
        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Password, imeAction = ImeAction.Done),
        keyboardActions = KeyboardActions(onDone = { send() }))
    BeamAction(if (visible) "Скрыть пароль" else "Показать пароль", Modifier.focusRequester(revealFocus), enabled = enabled, onClick = { visible = !visible })
    BeamAction(if (connection.busy) "Подключение…" else "Войти", Modifier.fillMaxWidth(), primary = true,
        enabled = canSend, onClick = send)
    BeamAction("Сопряжение по PIN", Modifier.fillMaxWidth(), enabled = enabled, onClick = onPin)
    InitialTvFocus(first)
}

@Composable
internal fun ColumnScope.LoginScreen(connection: Connection, launcher: Launcher) {
    BeamHeader(connection.host.name, launcher::back)
    androidx.compose.foundation.lazy.LazyColumn(Modifier.weight(1f).fillMaxWidth().focusRestorer().imePadding(),
        horizontalAlignment = Alignment.CenterHorizontally, contentPadding = PaddingValues(bottom = 16.dp)) {
        item {
            BeamPanel(Modifier.widthIn(max = 540.dp).fillMaxWidth()) {
                LogInBody(connection, launcher::password, launcher::pin)
            }
        }
    }
}

@Composable
internal fun ColumnScope.DisplaysScreen(
    connection: Connection,
    state: LauncherState,
    launcher: Launcher,
    settings: () -> Unit,
    launch: (RemoteDisplay) -> Unit,
) {
    BeamHeader(connection.host.name, launcher::back) {
        BeamAction("Настройки", glyph = Glyph.Settings, iconOnly = true, onClick = settings)
    }
    val form = LocalBeamForm.current
    val options = state.profiles[state.profile]
    val first = remember(connection.host.id) { FocusRequester() }
    LazyVerticalGrid(GridCells.Fixed(form.columns), Modifier.weight(1f).fillMaxWidth().focusRestorer(),
        horizontalArrangement = Arrangement.spacedBy(12.dp), verticalArrangement = Arrangement.spacedBy(12.dp),
        contentPadding = PaddingValues(bottom = 16.dp)) {
        item(span = { GridItemSpan(maxLineSpan) }) { QuickModes(state, launcher) }
        item(span = { GridItemSpan(maxLineSpan) }) {
            Text("Экраны", style = MaterialTheme.typography.titleLarge)
        }
        if (connection.busy || connection.displays.isEmpty()) item(span = { GridItemSpan(maxLineSpan) }) {
            BeamPanel(Modifier.fillMaxWidth()) {
                Text(connection.error ?: "Получаем список экранов…")
                if (!connection.busy) BeamAction("Повторить", onClick = { launcher.choose(connection.host) })
            }
        }
        items(connection.displays, key = { it.id }) { display ->
            DisplayCard(display, connection.displays, options,
                if (display.id == connection.displays.first().id) Modifier.focusRequester(first) else Modifier) { launch(display) }
        }
    }
    if (connection.displays.isNotEmpty()) InitialTvFocus(first)
}

@Composable
private fun DisplayCard(
    display: RemoteDisplay,
    displays: List<RemoteDisplay>,
    options: StreamOptions,
    modifier: Modifier,
    launch: () -> Unit,
) {
    var focused by remember { mutableStateOf(false) }
    val colors = MaterialTheme.colorScheme
    Column(modifier.fillMaxWidth().onFocusChanged { focused = it.isFocused }
        .clip(CardShape).background(if (focused) colors.secondaryContainer else colors.surface)
        .border(if (focused) 2.dp else 1.dp, if (focused) colors.primary else colors.outline, CardShape)
        .clickable(role = Role.Button, onClickLabel = "Запустить сеанс", onClick = launch).padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp)) {
        if (display.virtual) {
            Box(Modifier.fillMaxWidth().height(100.dp).clip(ActionShape).background(LocalBeamPreview.current), Alignment.Center) {
                Text("${options.width} × ${options.height} · ${options.fps} Гц", color = colors.primary,
                    style = MaterialTheme.typography.titleMedium)
            }
        } else DisplayMap(displays, display)
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalAlignment = Alignment.CenterVertically) {
            Text(if (display.virtual) "Виртуальный экран" else display.title, Modifier.weight(1f),
                style = MaterialTheme.typography.titleMedium)
            if (display.primary && !display.virtual) Text("Основной",
                Modifier.clip(ActionShape).background(colors.secondaryContainer).padding(horizontal = 8.dp, vertical = 4.dp),
                color = colors.primary, style = MaterialTheme.typography.labelMedium)
        }
        Text(if (display.virtual) "Создаётся для сеанса" else buildString {
            append("${display.width} × ${display.height}")
            if (display.refresh > 0) append(" · ${display.refresh} Гц")
        }, color = colors.onSurfaceVariant)
    }
}

@Composable
private fun DisplayMap(displays: List<RemoteDisplay>, active: RemoteDisplay) {
    val physical = displays.filter { !it.virtual && it.width > 0 && it.height > 0 }
    val colors = MaterialTheme.colorScheme
    BoxWithConstraints(Modifier.fillMaxWidth().height(100.dp).clip(ActionShape).background(LocalBeamPreview.current),
        contentAlignment = Alignment.Center) {
        if (physical.isEmpty()) {
            BeamGlyph(Glyph.Monitor, colors.primary)
        } else {
            // Use one scale for both axes so portrait screens and offsets remain recognizable.
            val left = physical.minOf { it.x.toDouble() }
            val top = physical.minOf { it.y.toDouble() }
            val width = physical.maxOf { it.x.toDouble() + it.width } - left
            val height = physical.maxOf { it.y.toDouble() + it.height } - top
            val scale = minOf((maxWidth.value - 16).coerceAtLeast(1f) / width, 84.0 / height)
            val padX = (maxWidth.value - width * scale) / 2
            val padY = (maxHeight.value - height * scale) / 2
            Box(Modifier.fillMaxSize()) {
                for (display in physical.sortedBy { it.id == active.id }) {
                    val selected = display.id == active.id
                    val w = display.width * scale
                    val h = display.height * scale
                    Box(Modifier.offset(
                        (padX + (display.x - left) * scale).dp, (padY + (display.y - top) * scale).dp)
                        .size((w - 2).coerceAtLeast(1.0).dp, (h - 2).coerceAtLeast(1.0).dp)
                        .clip(ActionShape).background(if (selected) colors.primary else colors.secondaryContainer)
                        .border(1.dp, if (selected) colors.primary else colors.outline, ActionShape),
                        Alignment.Center) {
                        if (w >= 24 && h >= 22) Text(display.number.toString(),
                            color = if (selected) colors.onPrimary else colors.onSurfaceVariant,
                            style = MaterialTheme.typography.labelLarge)
                    }
                }
            }
        }
    }
}

