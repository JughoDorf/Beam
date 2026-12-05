package io.beam.android.rust

import android.app.PictureInPictureParams
import android.app.PictureInPictureUiState
import android.app.UiModeManager
import android.content.pm.PackageManager
import android.content.res.Configuration
import android.graphics.Color
import android.graphics.Rect
import android.os.Build
import android.os.Bundle
import android.os.SystemClock
import android.util.Rational
import android.view.Gravity
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.ViewConfiguration
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.view.inputmethod.InputMethodManager
import android.widget.FrameLayout
import androidx.activity.ComponentActivity
import androidx.activity.addCallback
import androidx.annotation.RequiresApi
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.ui.platform.ComposeView
import androidx.compose.ui.platform.ViewCompositionStrategy
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject
import java.nio.ByteBuffer
import kotlin.math.roundToInt

internal class StreamActivity : ComponentActivity() {
    @Volatile private var handle = 0L
    @Volatile private var closing = false
    @Volatile private var generation = 0
    private val sessionLock = Any()
    private var currentDisplay = 0
    private var virtualDisplay = false
    private var host = ""
    private var switching = false
    private var changingMode = false
    private var restoring = false
    private var ended = false
    private var television = false
    private var profile = Profile.Work
    private var config = DeviceOptions()
    private var clipboardEnabled = false
    private var pictureWidth = 1280
    private var pictureHeight = 720
    private var zoom = 1f
    private var lastFrames = 0L
    private var lastBytes = 0L
    private var lastSample = 0L
    private var lastExpected = 0L
    private var lastMissing = 0L
    private var lastRecovered = 0L
    private lateinit var pipPolicy: PipPolicy
    private lateinit var container: FrameLayout
    private lateinit var surface: SurfaceView
    private lateinit var ime: SessionIme
    private lateinit var overlay: ComposeView
    private lateinit var video: VideoDecoder
    private lateinit var audio: SessionAudio
    private lateinit var input: SessionInput
    private var clipboard: SessionClipboard? = null
    private val ui = MutableStateFlow(SessionUi())
    private val stats = MutableStateFlow(LiveStats())
    private val toasts = MutableStateFlow<HudToast?>(null)
    private val toastPolicy = ToastPolicy()
    private var toastTimer: Job? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        host = intent.getStringExtra("host").orEmpty()
        currentDisplay = intent.getIntExtra("display", 0)
        virtualDisplay = intent.getBooleanExtra("virtual", false)
        if (host.isEmpty() || currentDisplay == 0) { finish(); return }
        television = getSystemService(UiModeManager::class.java)?.currentModeType == Configuration.UI_MODE_TYPE_TELEVISION
        profile = if (intent.getBooleanExtra("full", false)) Profile.FullCapture else Profile.Work
        config = readDeviceOptions(getSharedPreferences("beam-ui", MODE_PRIVATE), profile)
        clipboardEnabled = intent.getBooleanExtra("clipboard", false)
        pipPolicy = PipPolicy(packageManager.hasSystemFeature(PackageManager.FEATURE_PICTURE_IN_PICTURE), config.pip)
        pictureWidth = intent.getIntExtra("width", 1280)
        pictureHeight = intent.getIntExtra("height", 720)
        val touch = when {
            profile == Profile.FullCapture -> TouchMode.Capture
            config.trackpad -> TouchMode.Trackpad
            else -> TouchMode.Direct
        }
        ui.value = SessionUi(viewOnly = intent.getBooleanExtra("viewOnly", true),
            audible = intent.getBooleanExtra("audio", false), stretch = config.stretch, stats = config.statistics, touch = touch)
        audio = SessionAudio(this) { text -> runOnUiThread { if (!closing) notice(text, warning = true) } }
        video = VideoDecoder(
            requestIdr = { if (handle != 0L) runCatching { BeamNative.requestIdr(handle) } },
            onMessage = { text -> runOnUiThread {
                if (!closing && !ended && !restoring) ui.update { it.copy(message = text) }
            } },
            report = { decoder, hardware, width, height, count, latency ->
                if (handle != 0L) runCatching { BeamNative.videoMetrics(handle, decoder, hardware, width, height, count, latency) }
            },
            onPicture = { w, h -> runOnUiThread {
                if (!closing) { pictureWidth = w; pictureHeight = h; layoutPicture() }
            } },
        )
        audio.enabled(ui.value.audible)
        createWindow(touch)
        if (clipboardEnabled) clipboard = SessionClipboard(this, lifecycleScope, ::command,
            { ui.value.running && !ui.value.viewOnly }, { text, error -> notice(text, warning = error) })
        onBackPressedDispatcher.addCallback(this) {
            when {
                ui.value.keyboard -> hideKeyboard()
                ui.value.menu -> toggleMenu()
                else -> toggleMenu()
            }
        }
        start(currentDisplay)
        lifecycleScope.launch { observeStats() }
    }

    private fun start(display: Int, restart: Boolean = false) {
        val token = generation + 1
        generation = token
        val options = StreamOptions(intent.getIntExtra("width", 1280), intent.getIntExtra("height", 720),
            intent.getIntExtra("fps", 60), ui.value.audible, ui.value.viewOnly)
        lifecycleScope.launch {
            try {
                withContext(Dispatchers.IO) {
                    val choice = config.codec.mask
                    val mask = if (choice == 0) AndroidDecoders.supported(options) else {
                        val format = VideoFormat.entries.firstOrNull { it.wire == choice }
                        if (format != null && AndroidDecoders.candidates(VideoSpec(format, options.width, options.height, options.fps)).isNotEmpty())
                            choice else 0
                    }
                    check(mask != 0) { "Декодер для выбранного разрешения недоступен" }
                    synchronized(sessionLock) {
                        if (closing || generation != token) return@withContext
                        if (handle == 0L) handle = BeamNative.open(filesDir.resolve("rust-client").absolutePath)
                        if (restart) BeamNative.stopSession(handle)
                        BeamNative.startSession(handle, host, display, mask, options.viewOnly, Packets(token))
                    }
                }
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (problem: Exception) {
                sessionState(token, "ended", problem.message ?: "Не удалось открыть сеанс")
            }
        }
    }

    private fun createWindow(mode: TouchMode) {
        container = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }
        surface = object : SurfaceView(this) {
            override fun onPointerCaptureChange(hasCapture: Boolean) {
                super.onPointerCaptureChange(hasCapture)
                if (::input.isInitialized) input.captureChanged(hasCapture)
            }
        }.apply {
            isFocusable = true
            isFocusableInTouchMode = true
            holder.addCallback(object : SurfaceHolder.Callback {
                override fun surfaceCreated(holder: SurfaceHolder) { video.attach(holder.surface) }
                override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) { video.resize(width, height) }
                override fun surfaceDestroyed(holder: SurfaceHolder) { video.detach() }
            })
            setOnTouchListener { _, event -> !ui.value.menu && !ui.value.keyboard && input.touch(event) }
            setOnGenericMotionListener { _, event ->
                !ui.value.menu && !ui.value.keyboard && event.isFromSource(InputDevice.SOURCE_MOUSE) && input.mouse(event, false)
            }
            setOnCapturedPointerListener { _, event -> input.mouse(event, true) }
        }
        input = SessionInput(surface, ViewConfiguration.get(this).scaledTouchSlop.toFloat(),
            mode, { ui.value.running && !ui.value.viewOnly && !ui.value.inPip && !changingMode },
            ::nativeInput, { factor -> zoom = (zoom * factor).coerceIn(1f, 4f); layoutPicture() },
            { enabled ->
                ui.update { it.copy(captured = enabled) }
                if (!closing && !ui.value.inPip && !ui.value.menu)
                    modeNotice(if (enabled) "Мышь захвачена · Ctrl+Alt — освободить" else "Мышь освобождена")
            }, ::toggleMenu, ::sendPad, config.gamepad, television)
        ime = SessionIme(this, { text ->
            ui.value.running && !ui.value.viewOnly && handle != 0L &&
                runCatching { BeamNative.sendText(handle, text) }.getOrDefault(false)
        }, input::special)
        val composable = ComposeView(this).apply {
            setViewCompositionStrategy(ViewCompositionStrategy.DisposeOnViewTreeLifecycleDestroyed)
            setContent {
                val state by ui.collectAsState()
                BeamTheme(profile, if (television) FormFactor.TV else FormFactor.Phone) {
                    SessionOverlay(state, config, television, stats, toasts, clipboardEnabled, pipPolicy.supported,
                        ::toggleMenu, ::action, { input.special(it) }, ::switchDisplay, ::savePosition)
                }
            }
        }
        overlay = composable
        container.addView(surface, FrameLayout.LayoutParams(-1, -1, Gravity.CENTER))
        container.addView(ime, FrameLayout.LayoutParams(1, 1, Gravity.BOTTOM or Gravity.START))
        container.addView(overlay, FrameLayout.LayoutParams(-1, -1))
        container.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> layoutPicture() }
        setContentView(container)
        surface.requestFocus()
        hideBars()
    }

    private fun nativeInput(kind: Int, a: Int, b: Int, c: Int): Boolean =
        handle != 0L && !ended && runCatching { BeamNative.input(handle, kind, a, b, c) }.getOrDefault(false)

    private fun sendPad(pad: PadState): Boolean = handle != 0L && !ended && config.gamepad &&
        runCatching { BeamNative.gamepad(handle, pad.buttons, pad.lx, pad.ly, pad.rx, pad.ry, pad.lt, pad.rt, pad.kind) }
            .getOrDefault(false)

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (!::input.isInitialized) return super.dispatchKeyEvent(event)
        val mode = ui.value
        val remote = !mode.menu && !mode.keyboard && !mode.inPip && surface.hasFocus()
        if (input.keyboard(event, remote)) return true
        if (mode.menu && event.isFromSource(InputDevice.SOURCE_GAMEPAD)) {
            if (event.keyCode == KeyEvent.KEYCODE_BUTTON_A) return super.dispatchKeyEvent(KeyEvent(
                event.downTime, event.eventTime, event.action, KeyEvent.KEYCODE_DPAD_CENTER,
                event.repeatCount, event.metaState, event.deviceId, event.scanCode, event.flags, event.source,
            ))
            if (event.keyCode == KeyEvent.KEYCODE_BUTTON_B) {
                if (event.action == KeyEvent.ACTION_UP) toggleMenu()
                return true
            }
        }
        return super.dispatchKeyEvent(event)
    }

    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean {
        if (::input.isInitialized && surface.hasFocus() && !ui.value.menu && !ui.value.inPip && input.controller(event)) return true
        return super.dispatchGenericMotionEvent(event)
    }

    private fun toggleMenu() = setMenu(!ui.value.menu)
    private fun setMenu(open: Boolean) {
        if (ui.value.inPip) return
        if (open) hideKeyboard()
        input.release()
        ui.update { it.copy(menu = open, screens = emptyList()) }
        if (!open) surface.requestFocus()
    }

    private fun action(action: SessionAction) {
        when (action) {
            SessionAction.Mode -> changeMode()
            SessionAction.Sound -> {
                val value = !ui.value.audible
                audio.enabled(value)
                ui.update { it.copy(audible = value) }
                modeNotice(if (value) "Звук включён" else "Звук выключен")
            }
            SessionAction.Stretch -> {
                ui.update { it.copy(stretch = !it.stretch) }
                zoom = 1f
                layoutPicture()
                modeNotice(if (ui.value.stretch) "Растяжение включено" else "Пропорции сохранены")
            }
            SessionAction.Pip -> enterPip()
            SessionAction.Direct -> touchMode(TouchMode.Direct, "Прямой тач")
            SessionAction.Trackpad -> touchMode(TouchMode.Trackpad, "Тачпад")
            SessionAction.Capture -> {
                touchMode(TouchMode.Capture, "Захват мыши · щёлкните по видео")
                input.capture()
            }
            SessionAction.Release -> { input.release(); setMenu(false); modeNotice("Мышь освобождена") }
            SessionAction.Keyboard -> if (ui.value.keyboard) hideKeyboard() else showKeyboard()
            SessionAction.Stats -> { ui.update { it.copy(stats = !it.stats) }; setMenu(false) }
            SessionAction.Screens -> listScreens()
            SessionAction.SecureAttention -> if (input.secureAttention()) modeNotice("Ctrl+Alt+Del отправлено")
                else notice("Сервер не принял Ctrl+Alt+Del", warning = true)
            SessionAction.ClipboardSend -> clipboard?.copy(true)
            SessionAction.ClipboardReceive -> clipboard?.receive(true)
            SessionAction.Disconnect -> finish()
        }
    }

    private fun touchMode(mode: TouchMode, label: String) {
        input.release()
        input.mode = mode
        ui.update { it.copy(touch = mode) }
        setMenu(false)
        modeNotice(label)
    }

    private fun command(kind: String, value: String): String? {
        check(handle != 0L) { "Нет активного сеанса" }
        return BeamNative.sessionCommand(handle, kind, value)
    }

    private fun changeMode() {
        if (!ui.value.running || changingMode) return
        input.release()
        val view = !ui.value.viewOnly
        changingMode = true
        lifecycleScope.launch {
            try {
                withContext(Dispatchers.IO) { command("mode", if (view) "1" else "0") }
                ui.update { it.copy(viewOnly = view) }
                if (!view && hasWindowFocus()) clipboard?.copy(false)
                modeNotice(if (view) "Режим · только просмотр" else "Режим · управление")
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (problem: Exception) {
                notice(problem.message ?: "Не удалось изменить режим", warning = true)
            } finally { changingMode = false }
        }
    }

    private fun listScreens() {
        if (ui.value.screens.isNotEmpty()) { ui.update { it.copy(screens = emptyList()) }; return }
        lifecycleScope.launch {
            try {
                val rows = withContext(Dispatchers.IO) { JSONArray(BeamNative.displays(handle, host)) }
                val screens = List(rows.length()) { decodeDisplay(rows.getJSONObject(it), it) }
                if (ui.value.menu) ui.update { it.copy(screens = screens) }
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (problem: Exception) {
                notice(problem.message ?: "Список экранов недоступен", warning = true)
            }
        }
    }

    private fun switchDisplay(display: RemoteDisplay) {
        if (display.id == currentDisplay || switching) return
        switching = true
        setMenu(false)
        if (display.virtual || virtualDisplay) {
            currentDisplay = display.id
            virtualDisplay = display.virtual
            ui.update { it.copy(running = false, message = "Подключение к экрану…") }
            updatePip()
            start(display.id, restart = true)
            modeNotice("Смена экрана · ${display.title}")
            return
        }
        lifecycleScope.launch {
            try {
                withContext(Dispatchers.IO) { command("display", display.id.toString()) }
                currentDisplay = display.id
                modeNotice("${display.title} · ${display.width} × ${display.height}")
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (problem: Exception) {
                notice(problem.message ?: "Не удалось переключить экран", warning = true)
            } finally { switching = false }
        }
    }

    private fun showKeyboard() {
        if (ui.value.viewOnly || ui.value.inPip) return
        setMenu(false)
        ui.update { it.copy(keyboard = true) }
        ime.requestFocus()
        ime.post { getSystemService(InputMethodManager::class.java)?.showSoftInput(ime, InputMethodManager.SHOW_IMPLICIT) }
    }

    private fun hideKeyboard() {
        if (!ui.value.keyboard) return
        input.release()
        getSystemService(InputMethodManager::class.java)?.hideSoftInputFromWindow(ime.windowToken, 0)
        ui.update { it.copy(keyboard = false) }
        surface.requestFocus()
    }

    private fun hideBars() {
        if (Build.VERSION.SDK_INT >= 30) {
            window.insetsController?.apply {
                hide(WindowInsets.Type.systemBars())
                systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        } else {
            @Suppress("DEPRECATION")
            window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
                View.SYSTEM_UI_FLAG_FULLSCREEN or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
        }
    }

    private fun layoutPicture() {
        val width = container.width
        val height = container.height
        if (width <= 0 || height <= 0 || pictureWidth <= 0 || pictureHeight <= 0) return
        val scale = minOf(width.toDouble() / pictureWidth, height.toDouble() / pictureHeight)
        val stretch = ui.value.stretch && !ui.value.inPip
        val w = if (stretch) width else (pictureWidth * scale).roundToInt()
        val h = if (stretch) height else (pictureHeight * scale).roundToInt()
        val lp = surface.layoutParams
        if (lp.width != w || lp.height != h) { lp.width = w; lp.height = h; surface.layoutParams = lp }
        val scaleZoom = if (ui.value.inPip) 1f else zoom
        surface.scaleX = scaleZoom
        surface.scaleY = scaleZoom
        updatePip()
    }

    private fun pipParams(): PictureInPictureParams {
        val (w, h) = pipPolicy.ratio(pictureWidth, pictureHeight)
        val rect = Rect()
        val visible = surface.getGlobalVisibleRect(rect)
        return PictureInPictureParams.Builder().setAspectRatio(Rational(w, h)).apply {
            if (visible) setSourceRectHint(rect)
            if (Build.VERSION.SDK_INT >= 31) {
                setAutoEnterEnabled(pipPolicy.autoEnter(ui.value.running, Build.VERSION.SDK_INT))
                setSeamlessResizeEnabled(true)
            }
        }.build()
    }

    private fun updatePip() {
        if (pipPolicy.supported && !isInPictureInPictureMode) runCatching { setPictureInPictureParams(pipParams()) }
    }

    private fun enterPip() {
        if (!pipPolicy.supported || !ui.value.running) return
        overlay.visibility = View.GONE
        val accepted = runCatching { enterPictureInPictureMode(pipParams()) }.getOrDefault(false)
        if (accepted) setPip(true)
        else {
            overlay.visibility = View.VISIBLE
            notice("Устройство не смогло открыть картинку в картинке", warning = true)
        }
    }

    override fun onUserLeaveHint() {
        super.onUserLeaveHint()
        if (::pipPolicy.isInitialized && pipPolicy.legacyEnter(ui.value.running, Build.VERSION.SDK_INT)) enterPip()
    }

    @RequiresApi(35)
    override fun onPictureInPictureUiStateChanged(pipState: PictureInPictureUiState) {
        super.onPictureInPictureUiStateChanged(pipState)
        if (::overlay.isInitialized && pipState.isTransitioningToPip) overlay.visibility = View.GONE
    }

    override fun onPictureInPictureModeChanged(isInPictureInPictureMode: Boolean, newConfig: Configuration) {
        super.onPictureInPictureModeChanged(isInPictureInPictureMode, newConfig)
        if (::input.isInitialized) setPip(isInPictureInPictureMode)
    }

    private fun setPip(pip: Boolean) {
        if (pip) {
            hideKeyboard()
            input.release()
        }
        ui.update { it.copy(inPip = pip, menu = false, keyboard = false, screens = emptyList()) }
        val hide = pipPolicy.hideControls(pip)
        overlay.visibility = if (hide) View.GONE else View.VISIBLE
        if (!pip) surface.requestFocus()
        layoutPicture()
    }

    override fun onStart() {
        super.onStart()
        if (::audio.isInitialized) audio.foreground(true)
    }

    override fun onResume() {
        super.onResume()
        if (::audio.isInitialized) audio.foreground(true)
    }

    override fun onPause() {
        if (::input.isInitialized) input.release()
        super.onPause()
    }

    override fun onStop() {
        if (::audio.isInitialized && !pipPolicy.keepAudio(stopped = true, inPip = isInPictureInPictureMode)) {
            audio.foreground(false)
        }
        super.onStop()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (!::input.isInitialized) return
        if (hasFocus && !ui.value.inPip) hideBars()
        else if (!hasFocus) input.release()
        clipboard?.focus(hasFocus && !ui.value.inPip)
    }

    override fun onDestroy() {
        closing = true
        clipboard?.close()
        if (::input.isInitialized) input.release()
        window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        if (::video.isInitialized) video.close()
        if (::audio.isInitialized) audio.close()
        CoroutineScope(Dispatchers.IO).launch {
            synchronized(sessionLock) {
                val old = handle
                handle = 0L
                if (old != 0L) runCatching { BeamNative.close(old) }
            }
        }
        super.onDestroy()
    }

    private fun savePosition(x: Float, y: Float) {
        config = config.copy(buttonX = x, buttonY = y)
        writeDeviceOptions(getSharedPreferences("beam-ui", MODE_PRIVATE), profile, config)
    }

    private fun modeNotice(text: String) { if (config.notifications) notice(text) }
    private fun notice(text: String, warning: Boolean = false, sticky: Boolean = false) {
        if (restoring && !sticky) return
        publishToast(toastPolicy.show(text, SystemClock.elapsedRealtime(), sticky, warning))
    }

    private fun publishToast(toast: HudToast) {
        toasts.value = toast
        toastTimer?.cancel()
        if (toast.until != null) toastTimer = lifecycleScope.launch {
            delay((toast.until - SystemClock.elapsedRealtime()).coerceAtLeast(0))
            toastPolicy.expire(SystemClock.elapsedRealtime())
            toasts.value = toastPolicy.current
        }
    }

    private suspend fun observeStats() {
        while (!closing) {
            delay(500)
            if (!ui.value.running || (ui.value.inPip && !ui.value.stats)) continue
            val h = handle
            if (h == 0L) continue
            val row = withContext(Dispatchers.IO) {
                runCatching { BeamNative.sessionStats(h)?.let(::JSONObject) }.getOrNull()
            } ?: continue
            if (config.notifications && row.optBoolean("poor")) {
                toastPolicy.poor(SystemClock.elapsedRealtime())?.let(::publishToast)
            }
            val now = SystemClock.elapsedRealtime()
            val frames = row.optLong("frames")
            val bytes = row.optLong("bytes")
            val dt = (now - lastSample).coerceAtLeast(1)
            val fps = if (lastSample == 0L || frames < lastFrames) null else (frames - lastFrames) * 1000.0 / dt
            val bitrate = if (lastSample == 0L || bytes < lastBytes) null else (bytes - lastBytes) * .008 / dt
            val expected = row.optLong("expected")
            val missing = row.optLong("missing")
            val repaired = row.optLong("recovered")
            val total = expected - lastExpected
            val loss = (missing - lastMissing).coerceAtLeast(0)
            val recovered = (repaired - lastRecovered).coerceAtLeast(0)
            fun percent(value: Long) = if (total <= 0) null else value.coerceIn(0, total) * 100.0 / total
            if (ui.value.stats) stats.value = LiveStats(row.optString("decoder"), fps, bitrate,
                row.optInt("rtt").takeIf { it > 0 }, row.optLong("decode_us").takeIf { it > 0 }?.div(1000.0),
                row.optLong("jitter_us") / 1000.0, percent(loss), percent((loss - recovered).coerceAtLeast(0)),
                row.optBoolean("abr"))
            lastSample = now
            lastFrames = frames
            lastBytes = bytes
            lastExpected = expected
            lastMissing = missing
            lastRecovered = repaired
        }
    }

    private fun sessionState(token: Int, state: String, detail: String) {
        runOnUiThread {
            if (closing || token != generation) return@runOnUiThread
            when (state) {
                "permission_view" -> ui.update { it.copy(viewOnly = true) }
                "recovering" -> {
                    restoring = true
                    input.release()
                    ui.update { it.copy(running = false, message = "") }
                    notice("Восстановление соединения…", sticky = true)
                    updatePip()
                }
                "running" -> {
                    val wasRestoring = restoring
                    restoring = false
                    switching = false
                    ui.update { it.copy(running = true, message = "") }
                    window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
                    if (wasRestoring) notice("Соединение восстановлено")
                    if (hasWindowFocus()) clipboard?.copy(false)
                    updatePip()
                }
                "ended" -> {
                    input.release()
                    ended = true
                    restoring = false
                    switching = false
                    audio.enabled(false)
                    window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
                    ui.update { it.copy(running = false, message = detail, menu = !it.inPip) }
                    notice(detail.ifEmpty { "Соединение завершено" }, warning = true)
                    updatePip()
                    if (isInPictureInPictureMode) finish()
                }
                else -> if (detail.isNotEmpty()) ui.update { it.copy(message = detail) }
            }
        }
    }

    private inner class Packets(private val token: Int) : PacketCallback {
        override fun onPacket(track: Int, bytes: ByteBuffer, size: Int, ptsUs: Long, keyFrame: Boolean): Boolean {
            if (closing || generation != token) return true
            return if (track == 0) video.packet(bytes, size, ptsUs, keyFrame)
            else { audio.packet(bytes, size, ptsUs); true }
        }
        override fun onVideoFormat(codec: Int, width: Int, height: Int, fps: Int) {
            if (generation != token || closing) return
            val format = VideoFormat.entries.firstOrNull { it.wire == codec } ?: return
            video.format(VideoSpec(format, width, height, fps))
        }
        override fun onAudioFormat(rate: Int, channels: Int, samplesPerPacket: Int) {
            if (generation == token && !closing) audio.configure(rate, channels, samplesPerPacket)
        }
        override fun onState(state: String, detail: String) = sessionState(token, state, detail)
    }
}

