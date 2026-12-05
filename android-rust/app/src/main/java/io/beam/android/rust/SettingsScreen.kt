package io.beam.android.rust

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.Switch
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
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import kotlin.math.roundToInt

private enum class Section(val title: String) {
    Video("Видео"), Sound("Звук"), Input("Управление"), Session("Сеанс"),
    Overlay("Оверлей"), Network("Сеть и интернет"), App("Приложение"),
}

@Composable
internal fun ColumnScope.SettingsScreen(
    state: LauncherState,
    profile: Profile,
    selectProfile: (Profile) -> Unit,
    back: () -> Unit,
    launcher: Launcher,
) {
    var section by rememberSaveable { mutableStateOf(Section.Video) }
    val first = remember { FocusRequester() }
    val diagnostic = state.diagnostic
    if (diagnostic != null) {
        BeamHeader("Диагностика", { launcher.closeDiagnostic() })
        LazyColumn(Modifier.weight(1f).fillMaxWidth()) {
            item {
                BeamPanel(Modifier.fillMaxWidth()) {
                    Text(diagnostic.name, style = MaterialTheme.typography.titleMedium)
                    SelectionContainer {
                        Text(diagnostic.json, fontFamily = FontFamily.Monospace, style = MaterialTheme.typography.bodySmall)
                    }
                }
            }
        }
        return
    }
    BeamHeader("Настройки", back) {
        if (state.version.isNotEmpty()) Text(state.version, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
    if (section == Section.App) LaunchedEffect(Unit) { launcher.scanDiagnostics() }
    if (LocalBeamForm.current.twoPane) {
        Row(Modifier.weight(1f).fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(16.dp)) {
            Column(Modifier.widthIn(min = 176.dp, max = 224.dp).fillMaxHeight().weight(0.33f, fill = false)
                .beamFocusGroup().verticalScroll(rememberScrollState()),
                verticalArrangement = Arrangement.spacedBy(6.dp)) {
                Text("Профиль", color = MaterialTheme.colorScheme.onSurfaceVariant)
                for (choice in Profile.entries) {
                    BeamAction(choice.title, Modifier.fillMaxWidth().then(if (choice == profile) Modifier.focusRequester(first) else Modifier),
                        active = choice == profile, onClick = { selectProfile(choice) })
                }
                Spacer(Modifier.height(6.dp))
                for (tab in Section.entries) {
                    BeamAction(tab.title, Modifier.fillMaxWidth(), active = tab == section, onClick = { section = tab })
                }
            }
            SettingsPage(section, profile, state, launcher, Modifier.weight(1f))
        }
        InitialTvFocus(first)
    } else {
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            for (choice in Profile.entries) {
                BeamAction(choice.title, Modifier.weight(1f), active = choice == profile, onClick = { selectProfile(choice) })
            }
        }
        LazyRow(Modifier.fillMaxWidth().padding(vertical = 8.dp).focusRestorer(),
            horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            items(Section.entries.size) { index ->
                val tab = Section.entries[index]
                BeamAction(tab.title, active = tab == section, onClick = { section = tab })
            }
        }
        SettingsPage(section, profile, state, launcher, Modifier.weight(1f))
    }
}

@Composable
private fun SettingsPage(section: Section, profile: Profile, state: LauncherState, launcher: Launcher, modifier: Modifier) {
    val stream = state.profiles[profile]
    val device = state.device[profile]
    key(section) {
        LazyColumn(modifier.fillMaxWidth().focusRestorer(), verticalArrangement = Arrangement.spacedBy(12.dp),
            contentPadding = PaddingValues(bottom = 16.dp)) {
            item {
                Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text(section.title, style = MaterialTheme.typography.headlineSmall)
                    if (section != Section.App && section != Section.Overlay) Text(profile.title,
                        color = MaterialTheme.colorScheme.onSurfaceVariant, style = MaterialTheme.typography.bodyMedium)
                }
            }
            when (section) {
                Section.Video -> {
                    item {
                        BeamPanel(Modifier.fillMaxWidth()) {
                            ModeControls(stream,
                                { w, h -> launcher.save(profile) { it.copy(width = w, height = h) } },
                                { fps -> launcher.save(profile) { it.copy(fps = fps) } })
                        }
                    }
                    item {
                        BeamPanel(Modifier.fillMaxWidth()) {
                            var bitrate by remember(profile, stream.bitrate) { mutableFloatStateOf(stream.bitrate / 1000f) }
                            Text("Битрейт · ${bitrate.roundToInt()} Мбит/с", style = MaterialTheme.typography.titleMedium)
                            Slider(value = bitrate, onValueChange = { bitrate = it },
                                onValueChangeFinished = { launcher.save(profile) { it.copy(bitrate = bitrate.roundToInt() * 1000) } },
                                valueRange = 1f..50f, steps = 48)
                            Text("Кодек", style = MaterialTheme.typography.titleMedium)
                            OptionRow(CodecChoice.entries, device.codec, { it.title }) { codec ->
                                launcher.device(profile) { it.copy(codec = codec) }
                            }
                            Text("Для выбранного кодека нужна поддержка на устройстве и сервере.",
                                color = MaterialTheme.colorScheme.onSurfaceVariant)
                        }
                    }
                }
                Section.Sound -> item {
                    BeamPanel(Modifier.fillMaxWidth()) {
                        PreferenceSwitch("Звук сеанса", stream.audio) { value ->
                            launcher.save(profile) { it.copy(audio = value) }
                        }
                    }
                }
                Section.Input -> item {
                    BeamPanel(Modifier.fillMaxWidth()) {
                        PreferenceSwitch("Только просмотр", stream.viewOnly) { value ->
                            launcher.save(profile) { it.copy(viewOnly = value) }
                        }
                        PreferenceSwitch("Геймпад", device.gamepad) { value ->
                            launcher.device(profile) { it.copy(gamepad = value) }
                        }
                        PreferenceSwitch("Тачпад", device.trackpad) { value ->
                            launcher.device(profile) { it.copy(trackpad = value) }
                        }
                        PreferenceSwitch("Буфер обмена", stream.clipboard) { value ->
                            launcher.save(profile) { it.copy(clipboard = value) }
                        }
                    }
                }
                Section.Session -> item {
                    BeamPanel(Modifier.fillMaxWidth()) {
                        PreferenceSwitch("Растягивать изображение", device.stretch) { value ->
                            launcher.device(profile) { it.copy(stretch = value) }
                        }
                        PreferenceSwitch("Автоматический переход в PiP", device.pip) { value ->
                            launcher.device(profile) { it.copy(pip = value) }
                        }
                    }
                }
                Section.Overlay -> item {
                    BeamPanel(Modifier.fillMaxWidth()) {
                        PreferenceSwitch("Показывать кнопку Beam", device.beamButton) { value ->
                            launcher.device(profile) { it.copy(beamButton = value) }
                        }
                        PreferenceSwitch("Показывать кнопку Beam на ТВ", device.tvButton) { value ->
                            launcher.device(profile) { it.copy(tvButton = value) }
                        }
                        Text("Размер кнопки")
                        OptionRow(listOf(48, 56, 64, 72), device.buttonSize, { "$it dp" }) { size ->
                            launcher.device(profile) { it.copy(buttonSize = size) }
                        }
                        Text("Непрозрачность кнопки")
                        OptionRow(listOf(45, 60, 80, 100), device.buttonOpacity, { "$it%" }) { opacity ->
                            launcher.device(profile) { it.copy(buttonOpacity = opacity) }
                        }
                        BeamAction("Сбросить положение") {
                            launcher.device(profile) { it.copy(buttonX = DeviceOptions().buttonX, buttonY = DeviceOptions().buttonY) }
                        }
                        PreferenceSwitch("Показывать уведомления о режимах", device.notifications) { value ->
                            launcher.device(profile) { it.copy(notifications = value) }
                        }
                        PreferenceSwitch("Статистика сеанса", device.statistics) { value ->
                            launcher.device(profile) { it.copy(statistics = value) }
                        }
                    }
                }
                Section.Network -> item {
                    BeamPanel(Modifier.fillMaxWidth()) {
                        PreferenceSwitch("Адаптация к сети", stream.adaptive) { value ->
                            launcher.save(profile) { it.copy(adaptive = value) }
                        }
                        PreferenceSwitch("Поиск компьютеров в LAN", state.lan, launcher::lan)
                        Text("Автопоиск общий для обоих профилей. Сохранённые компьютеры проверяются и при выключенном поиске.",
                            color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                }
                Section.App -> item {
                    BeamPanel(Modifier.fillMaxWidth()) {
                        Text("Beam ${state.version.ifEmpty { "2.5.0" }}", style = MaterialTheme.typography.titleMedium)
                        Text("Диагностические отчёты", style = MaterialTheme.typography.titleMedium)
                        BeamAction("Обновить список", onClick = launcher::scanDiagnostics)
                        if (state.diagnosticFiles.isEmpty()) Text("Отчётов пока нет", color = MaterialTheme.colorScheme.onSurfaceVariant)
                        for (name in state.diagnosticFiles) {
                            BeamAction(name, Modifier.fillMaxWidth(), onClick = { launcher.diagnostic(name) })
                        }
                    }
                }
            }
        }
    }
}

@Composable
internal fun ModeControls(options: StreamOptions, size: (Int, Int) -> Unit, fps: (Int) -> Unit) {
    Text("Разрешение", style = MaterialTheme.typography.titleMedium)
    OptionRow(resolutions, options.width to options.height, { (w, h) -> "${w} × $h" }) { (w, h) -> size(w, h) }
    Text("Частота кадров", style = MaterialTheme.typography.titleMedium)
    OptionRow(frameRates, options.fps, { "$it FPS" }, fps)
}

@Composable
private fun <T> OptionRow(items: List<T>, selected: T, title: (T) -> String, change: (T) -> Unit) {
    LazyRow(Modifier.fillMaxWidth().focusRestorer(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
        items(items.size) { index ->
            val option = items[index]
            BeamAction(title(option), active = selected == option, onClick = { change(option) })
        }
    }
}

@Composable
private fun PreferenceSwitch(label: String, on: Boolean, change: (Boolean) -> Unit) {
    var focused by remember { mutableStateOf(false) }
    val colors = MaterialTheme.colorScheme
    Row(Modifier.fillMaxWidth().heightIn(min = 48.dp).onFocusChanged { focused = it.isFocused }
        .clip(ActionShape).background(if (focused) colors.secondaryContainer else colors.surface)
        .border(if (focused) 2.dp else 1.dp, if (focused) colors.primary else colors.outline, ActionShape)
        .toggleable(value = on, role = Role.Switch, onValueChange = change).padding(horizontal = 12.dp, vertical = 6.dp),
        horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
        Text(label, Modifier.weight(1f))
        Switch(checked = on, onCheckedChange = null)
    }
}

