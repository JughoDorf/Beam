package io.beam.android.rust

import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.GridItemSpan
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.shape.CircleShape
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
import androidx.compose.ui.focus.focusProperties
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.focusRestorer
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp

@Composable
internal fun ColumnScope.ComputersScreen(state: LauncherState, launcher: Launcher, settings: () -> Unit) {
    var search by rememberSaveable { mutableStateOf("") }
    var offlineOpened by rememberSaveable { mutableStateOf(false) }
    var add by rememberSaveable { mutableStateOf(false) }
    var tvSearch by rememberSaveable { mutableStateOf(false) }
    var menu by rememberSaveable { mutableStateOf<String?>(null) }
    var remove by rememberSaveable { mutableStateOf<String?>(null) }
    val first = remember { FocusRequester() }
    val searchFocus = remember { FocusRequester() }
    val quickFocus = remember { FocusRequester() }
    val form = LocalBeamForm.current
    val hosts = remember(state.hosts, search) { matchingHosts(state.hosts.values.map { it.host }, search) }
    val (available, offline) = hosts.partition { it.status != HostStatus.Offline }
    BeamHeader(null, null) {
        val below = if (form == FormFactor.TV) Modifier.focusProperties { down = searchFocus } else Modifier
        BeamAction("Обновить", below.focusRequester(first), glyph = Glyph.Refresh, iconOnly = true,
            onClick = launcher::refresh)
        BeamAction("Добавить ПК", below, glyph = Glyph.Add, iconOnly = true, onClick = { add = true })
        BeamAction("Настройки", below, glyph = Glyph.Settings, iconOnly = true, onClick = settings)
    }
    InitialTvFocus(first)
    if (form == FormFactor.TV) {
        val label = if (search.isBlank()) "Поиск по имени или адресу" else "Поиск · $search"
        BeamAction(label, Modifier.fillMaxWidth().padding(bottom = 12.dp).focusRequester(searchFocus)
            .focusProperties { up = first; down = quickFocus }, glyph = Glyph.Search, onClick = { tvSearch = true })
        QuickModes(state, launcher, quickFocus)
        Spacer(Modifier.height(12.dp))
    }
    LazyVerticalGrid(GridCells.Fixed(form.columns), Modifier.weight(1f).fillMaxWidth().focusRestorer(),
        horizontalArrangement = Arrangement.spacedBy(12.dp), verticalArrangement = Arrangement.spacedBy(12.dp),
        contentPadding = PaddingValues(bottom = 16.dp)) {
        if (form != FormFactor.TV) {
            item(span = { GridItemSpan(maxLineSpan) }) {
                OutlinedTextField(search, { search = it }, Modifier.fillMaxWidth(),
                    label = { Text("Поиск по имени или адресу") },
                    leadingIcon = { BeamGlyph(Glyph.Search, MaterialTheme.colorScheme.onSurfaceVariant) },
                    singleLine = true,
                    keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search),
                    keyboardActions = KeyboardActions(onSearch = { if (search.isNotBlank() && available.isEmpty()) add = true }),
                    shape = ActionShape)
            }
            item(span = { GridItemSpan(maxLineSpan) }) { QuickModes(state, launcher) }
        }
        item(span = { GridItemSpan(maxLineSpan) }) {
            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Text("Компьютеры / ${available.size}", Modifier.weight(1f), style = MaterialTheme.typography.titleLarge)
                if (offline.isNotEmpty()) BeamAction("Не в сети (${offline.size})", active = offlineOpened,
                    onClick = { offlineOpened = !offlineOpened })
            }
        }
        if (available.isEmpty()) item(span = { GridItemSpan(maxLineSpan) }) {
            BeamPanel(Modifier.fillMaxWidth()) {
                BeamGlyph(Glyph.Monitor, MaterialTheme.colorScheme.primary)
                Text(when {
                    search.isNotBlank() -> "Совпадений нет"
                    state.scanning -> "Поиск доступных компьютеров…"
                    else -> "Нет доступных компьютеров"
                }, style = MaterialTheme.typography.titleMedium)
                BeamAction("Добавить по IP", glyph = Glyph.Add, onClick = { add = true })
            }
        }
        items(available, key = { it.id }) { host ->
            HostCard(state.hosts.getValue(host.id), { launcher.choose(host) }, { menu = host.id })
        }
        if (offlineOpened) {
            items(offline, key = { it.id }) { host ->
                HostCard(state.hosts.getValue(host.id), { launcher.wakeHost(host) }, { menu = host.id })
            }
        }
    }

    if (tvSearch) LookupSheet("Поиск", "Имя или адрес", search, "Показать компьютеры",
        allowEmpty = true, dismiss = { tvSearch = false }) {
        search = it
        tvSearch = false
    }
    if (add) LookupSheet("Добавить компьютер", "IP-адрес или имя сервера",
        search.takeIf { it.contains('.') || it.contains(':') }.orEmpty(), "Найти компьютер",
        allowEmpty = false, dismiss = { add = false }) {
        add = false
        launcher.addAddress(it)
    }
    val selected = state.hosts[menu]?.host
    if (selected != null) BeamChoiceSurface(selected.name, { menu = null }) {
        if (selected.canWake) BeamAction("Разбудить", Modifier.fillMaxWidth()) {
            menu = null
            launcher.wakeHost(selected)
        }
        if (selected.paired) {
            BeamAction("Сменить пользователя", Modifier.fillMaxWidth()) {
                menu = null
                launcher.account(selected, change = true)
            }
            BeamAction("Выйти из учётной записи", Modifier.fillMaxWidth()) {
                menu = null
                launcher.account(selected, change = false)
            }
        }
        BeamAction("Удалить компьютер", Modifier.fillMaxWidth()) { menu = null; remove = selected.id }
    }
    val deleting = state.hosts[remove]?.host
    if (deleting != null) BeamChoiceSurface("Удалить ${deleting.name}?", { remove = null }) {
        BeamAction("Удалить", Modifier.fillMaxWidth()) {
            remove = null
            launcher.delete(deleting)
        }
    }
}

@Composable
private fun LookupSheet(
    title: String, fieldLabel: String, initial: String, action: String,
    allowEmpty: Boolean, dismiss: () -> Unit, connect: (String) -> Unit,
) {
    var address by rememberSaveable { mutableStateOf(initial) }
    val send = { if (allowEmpty || address.isNotBlank()) connect(address.trim()) }
    BeamChoiceSurface(title, dismiss, focusBack = false) {
        val requester = remember { FocusRequester() }
        val confirm = remember { FocusRequester() }
        OutlinedTextField(address, { address = it }, Modifier.fillMaxWidth()
            .focusRequester(requester).tvTextNavigation(down = confirm),
            singleLine = true, label = { Text(fieldLabel) },
            placeholder = { if (!allowEmpty) Text("192.168.1.10:47989") },
            keyboardOptions = KeyboardOptions(imeAction = ImeAction.Go),
            keyboardActions = KeyboardActions(onGo = { send() }), shape = ActionShape)
        InitialTvFocus(requester)
        BeamAction(action, Modifier.fillMaxWidth().focusRequester(confirm), primary = true,
            enabled = allowEmpty || address.isNotBlank(), onClick = send)
    }
}

@Composable
private fun HostCard(computer: Computer, connect: () -> Unit, actions: () -> Unit) {
    val host = computer.host
    val colors = MaterialTheme.colorScheme
    val statusText: String
    val statusColor: Color
    when (host.status) {
        HostStatus.Online -> { statusText = "В сети"; statusColor = Color(0xFF53D88B) }
        HostStatus.NeedsSignIn -> { statusText = "Нужен вход"; statusColor = Color(0xFFF4BB61) }
        HostStatus.Offline -> { statusText = "Не в сети"; statusColor = colors.onSurfaceVariant }
    }
    BeamPanel(Modifier.fillMaxWidth()) {
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(12.dp),
            verticalAlignment = Alignment.CenterVertically) {
            Box(Modifier.width(90.dp).aspectRatio(16f / 10f).clip(ActionShape)
                .background(LocalBeamPreview.current), Alignment.Center) {
                val preview = remember(computer.preview) { computer.preview?.asImageBitmap() }
                if (preview != null) Image(preview, "Превью ${host.name}", Modifier.fillMaxSize(), contentScale = ContentScale.Crop)
                else BeamGlyph(if (host.status == HostStatus.NeedsSignIn) Glyph.Lock else Glyph.Monitor, statusColor)
            }
            Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                Text(host.name, style = MaterialTheme.typography.titleMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalAlignment = Alignment.CenterVertically) {
                    Box(Modifier.size(6.dp).clip(CircleShape).background(statusColor))
                    Text(statusText + (host.pingMs?.let { " · $it мс" } ?: ""), color = statusColor,
                        style = MaterialTheme.typography.bodyMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
                }
                Text(host.address, color = colors.onSurfaceVariant, style = MaterialTheme.typography.bodySmall,
                    maxLines = 1, overflow = TextOverflow.Ellipsis)
            }
        }
        Row(Modifier.fillMaxWidth().beamFocusGroup(), horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalAlignment = Alignment.CenterVertically) {
            if (host.status != HostStatus.Offline || host.canWake) {
                val label = when (host.status) {
                    HostStatus.Online -> "Подключиться"
                    HostStatus.NeedsSignIn -> "Войти"
                    HostStatus.Offline -> "Разбудить"
                }
                BeamAction(label, Modifier.weight(1f), primary = host.status != HostStatus.Offline, onClick = connect)
            } else Spacer(Modifier.weight(1f))
            BeamAction("Действия · ${host.name}", glyph = Glyph.More, iconOnly = true, onClick = actions)
        }
    }
}

@Composable
internal fun QuickModes(state: LauncherState, launcher: Launcher, firstFocus: FocusRequester? = null) {
    val profile = state.profile
    val options = state.profiles[profile]
    val device = state.device[profile]
    var modes by rememberSaveable { mutableStateOf(false) }
    LazyRow(Modifier.fillMaxWidth().focusRestorer(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
        items(Profile.entries.size) { index ->
            val choice = Profile.entries[index]
            val modifier = if (index == 0 && firstFocus != null) Modifier.focusRequester(firstFocus) else Modifier
            BeamAction(choice.title, modifier, active = profile == choice, enabled = state.version.isNotEmpty()) {
                launcher.select(choice)
            }
        }
        item {
            BeamAction("Только просмотр", active = options.viewOnly) { launcher.save(profile) { it.copy(viewOnly = !it.viewOnly) } }
        }
        item {
            BeamAction("Растянуть", active = device.stretch) { launcher.device(profile) { it.copy(stretch = !it.stretch) } }
        }
        item {
            BeamAction("Звук", active = options.audio) { launcher.save(profile) { it.copy(audio = !it.audio) } }
        }
        item { BeamAction(modeTitle(options)) { modes = true } }
    }
    if (modes) BeamChoiceSurface("Разрешение и частота кадров", { modes = false }) {
        ModeControls(options, { w, h -> launcher.save(profile) { it.copy(width = w, height = h) } },
            { fps -> launcher.save(profile) { it.copy(fps = fps) } })
    }
}

