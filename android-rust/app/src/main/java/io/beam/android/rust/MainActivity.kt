package io.beam.android.rust

import android.app.Application
import android.app.UiModeManager
import android.content.Intent
import android.content.res.Configuration
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.wifi.WifiManager
import android.os.Bundle
import android.os.SystemClock
import android.view.InputDevice
import android.view.KeyEvent
import androidx.activity.ComponentActivity
import androidx.activity.compose.BackHandler
import androidx.activity.compose.setContent
import androidx.activity.viewModels
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.*
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.unit.dp
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.lifecycleScope
import androidx.lifecycle.repeatOnLifecycle
import androidx.lifecycle.viewModelScope
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.channels.BufferOverflow
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext

class MainActivity : ComponentActivity() {
    private val launcher by viewModels<Launcher>()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val television = getSystemService(UiModeManager::class.java)?.currentModeType == Configuration.UI_MODE_TYPE_TELEVISION
        setContent {
            val state by launcher.state.collectAsState()
            var settings by rememberSaveable { mutableStateOf(false) }
            var editing by rememberSaveable { mutableStateOf<Profile?>(null) }
            val configuration = LocalConfiguration.current
            val form = formFactor(configuration.screenWidthDp, configuration.screenHeightDp, television)
            val palette = if (settings) editing ?: state.profile else state.profile
            val closeSettings = { settings = false; launcher.closeDiagnostic() }
            val openSettings = { editing = state.profile; settings = true }
            BackHandler(settings || state.connection != null) {
                when {
                    state.diagnostic != null -> launcher.closeDiagnostic()
                    settings -> closeSettings()
                    else -> launcher.back()
                }
            }
            BeamTheme(palette, form) {
                val tv = form == FormFactor.TV
                Box(Modifier.fillMaxSize().background(MaterialTheme.colorScheme.background)
                    .windowInsetsPadding(WindowInsets.safeDrawing).padding(
                        horizontal = if (tv) 40.dp else 16.dp, vertical = if (tv) 24.dp else 12.dp)) {
                    Column(Modifier.fillMaxSize()) {
                    when {
                        settings -> SettingsScreen(state, palette, { editing = it }, closeSettings, launcher)
                        state.connection?.needsLogin == true -> LoginScreen(checkNotNull(state.connection), launcher)
                        state.connection != null -> DisplaysScreen(checkNotNull(state.connection), state, launcher, openSettings) { display ->
                            lifecycleScope.launch {
                                val current = launcher.readyToLaunch()
                                val host = current.connection?.host ?: return@launch
                                if (current.connection.displays.none { it.id == display.id }) return@launch
                                launcher.back()
                                startStream(host, display, current)
                            }
                        }
                        else -> ComputersScreen(state, launcher, openSettings)
                    }
                    }
                    val policy = remember { ToastPolicy() }
                    var toast by remember { mutableStateOf<HudToast?>(null) }
                    LaunchedEffect(state.error, state.notice, state.noticeId) {
                        val message = state.error ?: state.notice
                        if (message == null) { toast = null; return@LaunchedEffect }
                        toast = policy.show(message, SystemClock.elapsedRealtime(), warning = state.error != null)
                        delay(2000)
                        policy.expire(SystemClock.elapsedRealtime())
                        toast = null
                    }
                    HudPill(toast, Modifier.align(Alignment.TopCenter).padding(top = 8.dp))
                }
            }
        }
        lifecycleScope.launch {
            repeatOnLifecycle(Lifecycle.State.STARTED) { launcher.reloadDevice(); launcher.poll() }
        }
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (event.isFromSource(InputDevice.SOURCE_GAMEPAD)) {
            when (event.keyCode) {
                KeyEvent.KEYCODE_BUTTON_A -> return super.dispatchKeyEvent(KeyEvent(
                    event.downTime, event.eventTime, event.action, KeyEvent.KEYCODE_DPAD_CENTER,
                    event.repeatCount, event.metaState, event.deviceId, event.scanCode, event.flags, event.source,
                ))
                KeyEvent.KEYCODE_BUTTON_B -> {
                    if (event.action == KeyEvent.ACTION_UP && !event.isCanceled) onBackPressedDispatcher.onBackPressed()
                    return true
                }
            }
        }
        return super.dispatchKeyEvent(event)
    }

    private fun startStream(host: Host, display: RemoteDisplay, state: LauncherState) {
        val options = state.profiles[state.profile]
        startActivity(Intent(this, StreamActivity::class.java).apply {
            putExtra("host", host.id)
            putExtra("display", display.id)
            putExtra("audio", options.audio)
            putExtra("viewOnly", options.viewOnly)
            putExtra("width", options.width)
            putExtra("height", options.height)
            putExtra("fps", options.fps)
            putExtra("virtual", display.virtual)
            putExtra("clipboard", options.clipboard)
            putExtra("full", state.profile == Profile.FullCapture)
        })
    }
}

internal class Launcher(app: Application) : AndroidViewModel(app) {
    private val operations = Mutex()
    private val prefs = app.getSharedPreferences("beam-ui", Application.MODE_PRIVATE)
    private val root = app.filesDir.resolve("rust-client")
    private val diagnostics = app.filesDir.resolve("diagnostics")
    private var client: BeamClient? = null
    val state = MutableStateFlow(LauncherState(lan = prefs.getBoolean("lan", true),
        device = ProfileValues(readDeviceOptions(prefs, Profile.FullCapture), readDeviceOptions(prefs, Profile.Work))))

    private data class Preview(val id: String, val jpeg: ByteArray)

    private val previews = Channel<Preview>(12, BufferOverflow.DROP_OLDEST)
    init {
        viewModelScope.launch(Dispatchers.Default) {
            for ((id, jpeg) in previews) {
                val preview = decodePreview(jpeg) ?: continue
                state.update { current ->
                    val old = current.hosts[id]
                    if (old?.host?.status != HostStatus.Online) current
                    else current.copy(hosts = current.hosts + (id to old.copy(preview = preview)))
                }
            }
        }
    }

    suspend fun poll() {
        var due = 0L
        while (true) {
            val now = SystemClock.elapsedRealtime()
            val detailed = now >= due
            if (detailed) due = now + 15_000
            try {
                withClient { refreshHosts(this, detailed && state.value.lan, detailed) }
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (problem: Exception) {
                report(problem)
            } catch (problem: LinkageError) {
                report(problem)
            }
            delay(1_750)
        }
    }

    private suspend fun <T> withClient(action: BeamClient.() -> T): T = operations.withLock {
        withContext(Dispatchers.IO) {
            val opened = client ?: BeamClient(root).also { initialized ->
                try {
                    val version = initialized.version
                    val profile = initialized.activeProfile
                    val hosts = initialized.hosts().associate { it.id to Computer(it) }
                    val profiles = initialized.profileOptions()
                    client = initialized
                    state.update { it.copy(version = version, profile = profile, profiles = profiles, hosts = hosts) }
                } catch (failure: Throwable) {
                    initialized.close()
                    throw failure
                }
            }
            opened.action()
        }
    }

    private fun task(action: BeamClient.() -> Unit) {
        viewModelScope.launch {
            try {
                withClient(action)
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (problem: Exception) {
                report(problem)
            } catch (problem: LinkageError) {
                report(problem)
            }
        }
    }

    suspend fun readyToLaunch(): LauncherState = operations.withLock { state.value }

    fun refresh() = task { refreshHosts(this, state.value.lan, true) }

    private fun refreshHosts(opened: BeamClient, browse: Boolean, images: Boolean) {
        val wifi = getApplication<Application>().getSystemService(WifiManager::class.java)
        val multicast = if (browse) wifi?.createMulticastLock("Beam mDNS") else null
        if (images) state.update { it.copy(scanning = true) }
        try {
            multicast?.acquire()
            opened.refresh(browse, images) { host, jpeg ->
                putHost(host)
                if (jpeg != null) previews.trySend(Preview(host.id, jpeg))
            }
        } finally {
            if (multicast?.isHeld == true) multicast.release()
            if (images) state.update { it.copy(scanning = false) }
        }
    }

    private fun putHost(host: Host) = state.update { previous ->
        val old = previous.hosts[host.id]
        val preview = old?.preview?.takeIf { host.status == HostStatus.Online }
        val computer = Computer(host, preview)
        if (old == computer) previous else previous.copy(hosts = previous.hosts + (host.id to computer))
    }

    fun select(profile: Profile) = task {
        setProfile(profile)
        state.update { it.copy(profile = profile, error = null,
            notice = if (it.device[profile].notifications) "Профиль · " + profile.title else null,
            noticeId = it.noticeId + 1) }
    }

    fun save(profile: Profile, update: (StreamOptions) -> StreamOptions) = task {
        val replacement = update(state.value.profiles[profile])
        save(profile, replacement)
        state.update { it.copy(profiles = it.profiles.with(profile, replacement), error = null) }
    }

    fun device(profile: Profile, update: (DeviceOptions) -> DeviceOptions) {
        val next = update(state.value.device[profile])
        writeDeviceOptions(prefs, profile, next)
        state.update { it.copy(device = it.device.with(profile, next)) }
    }

    fun reloadDevice() = state.update { it.copy(device =
        ProfileValues(readDeviceOptions(prefs, Profile.FullCapture), readDeviceOptions(prefs, Profile.Work))) }

    fun lan(value: Boolean) {
        prefs.edit().putBoolean("lan", value).apply()
        state.update { it.copy(lan = value) }
        if (value) refresh()
    }

    fun addAddress(address: String) = task {
        val host = add(address)
        putHost(host)
        if (!host.paired) state.update { it.copy(connection = Connection(host), error = null) }
        else refreshHosts(this, false, false)
    }

    fun choose(host: Host) {
        state.update { it.copy(connection = Connection(host), error = null, notice = null) }
        if (host.status == HostStatus.Online) authenticate { _, target -> target }
    }

    fun password(user: String, password: String) = authenticate { opened, host ->
        opened.pairPassword(host.address, user, password)
    }

    fun pin() {
        val connection = state.value.connection ?: return
        val code = try { BeamNative.newPin() } catch (problem: Exception) {
            report(problem)
            return
        }
        state.update { it.copy(connection = connection.copy(pin = code)) }
        authenticate { opened, host -> opened.pairPin(host.address, code) }
    }

    private fun authenticate(signIn: (BeamClient, Host) -> Host) {
        val current = state.value.connection ?: return
        if (current.busy) return
        val pending = current.copy(busy = true, error = null)
        state.update { it.copy(connection = pending) }
        viewModelScope.launch {
            var host = current.host
            val result = try {
                withClient {
                    host = signIn(this, current.host)
                    putHost(host)
                    val screens = displays(host).sortedWith(compareBy({ it.virtual }, { it.number }, { it.id }))
                    Connection(host, needsLogin = false, displays = screens,
                        error = if (screens.isEmpty()) "Сервер не предоставил список экранов" else null)
                }
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (problem: Exception) {
                Connection(host, needsLogin = host.status != HostStatus.Online,
                    error = problem.message ?: "Не удалось подключиться")
            }
            state.update { if (it.connection == pending) it.copy(connection = result) else it }
        }
    }

    fun back() {
        state.update { it.copy(connection = null, error = null) }
    }

    fun account(host: Host, change: Boolean) = task {
        val unpaired = signOut(host.id)
        putHost(unpaired)
        state.update { it.copy(connection = if (change) Connection(unpaired) else null,
            notice = if (change) null else "Вы вышли из учётной записи") }
    }

    fun wakeHost(host: Host) = task {
        wake(host.id)
        state.update { it.copy(notice = "Сигнал Wake-on-LAN отправлен", error = null, noticeId = it.noticeId + 1) }
    }

    fun delete(host: Host) = task {
        remove(host.id)
        state.update { it.copy(hosts = it.hosts - host.id, notice = "Компьютер удалён", error = null) }
    }

    fun scanDiagnostics() {
        viewModelScope.launch(Dispatchers.IO) {
            val files = diagnostics.listFiles().orEmpty().filter { it.isFile && it.extension == "json" }
                .sortedByDescending { it.lastModified() }.take(12).map { it.name }
            state.update { it.copy(diagnosticFiles = files) }
        }
    }

    fun diagnostic(name: String) {
        if (name !in state.value.diagnosticFiles) return
        viewModelScope.launch(Dispatchers.IO) {
            val report = runCatching { diagnostics.resolve(name).reader().use { reader ->
                val buffer = CharArray(32_768)
                val size = reader.read(buffer).coerceAtLeast(0)
                String(buffer, 0, size)
            } }.getOrElse { "Не удалось открыть отчёт" }
            state.update { it.copy(diagnostic = Diagnostics(name, report)) }
        }
    }

    fun closeDiagnostic() = state.update { it.copy(diagnostic = null) }

    private fun report(problem: Throwable) = state.update {
        it.copy(scanning = false, error = problem.message ?: "Не удалось выполнить операцию", noticeId = it.noticeId + 1)
    }

    override fun onCleared() {
        previews.close()
        // Native work may finish after cancellation. Serialize disposal with existing operations.
        kotlinx.coroutines.CoroutineScope(Dispatchers.IO).launch {
            operations.withLock {
                client?.close()
                client = null
            }
        }
    }
}

private fun decodePreview(bytes: ByteArray): Bitmap? {
    val size = BitmapFactory.Options().apply { inJustDecodeBounds = true }
    BitmapFactory.decodeByteArray(bytes, 0, bytes.size, size)
    if (size.outWidth !in 1..960 || size.outHeight !in 1..540) return null
    val sample = if (size.outWidth > 640) 2 else 1
    val scaled = BitmapFactory.Options().apply { inSampleSize = sample }
    return BitmapFactory.decodeByteArray(bytes, 0, bytes.size, scaled)
}

