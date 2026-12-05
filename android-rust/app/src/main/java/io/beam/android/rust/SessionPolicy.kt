package io.beam.android.rust

import java.security.MessageDigest
import kotlin.math.abs
import kotlin.math.hypot

internal const val LEFT_CTRL = 0xa2
internal const val LEFT_ALT = 0xa4

internal class CaptureChord {
    private val held = mutableSetOf<Int>()
    private var clean = true

    fun key(code: Int, down: Boolean): Boolean {
        if (down) {
            if (held.isEmpty()) clean = true
            held.add(code)
            if (code != LEFT_CTRL && code != LEFT_ALT) clean = false
            return false
        }
        val release = clean && held.size == 2 && LEFT_CTRL in held && LEFT_ALT in held && code in held
        held.remove(code)
        if (release) clean = false
        return release
    }

    fun reset() { held.clear(); clean = true }
}

internal sealed interface Gesture {
    data class Move(val x: Float, val y: Float) : Gesture
    data class Wheel(val x: Float, val y: Float) : Gesture
    data class Zoom(val factor: Float) : Gesture
    data class Button(val button: Int, val down: Boolean) : Gesture
    data class Click(val button: Int) : Gesture
}

internal class Touchpad(private val slop: Float, private val doubleTapMs: Long = 300) {
    private enum class Multi { Undecided, Scroll, Pinch }
    private var x = 0f
    private var y = 0f
    private var originX = 0f
    private var originY = 0f
    private var span = 0f
    private var originSpan = 0f
    private var moved = false
    private var dragging = false
    private var multiple = false
    private var multi = Multi.Undecided
    private var lastTap = -1000L
    private var tapX = 0f
    private var tapY = 0f
    private var downAt = 0L

    fun down(x: Float, y: Float, time: Long): Gesture? {
        originX = x
        originY = y
        this.x = x
        this.y = y
        downAt = time
        moved = false
        multiple = false
        multi = Multi.Undecided
        dragging = time - lastTap in 0..doubleTapMs && hypot(x - tapX, y - tapY) <= maxOf(24f, slop * 5)
        lastTap = -1000L
        return if (dragging) Gesture.Button(1, true) else null
    }

    fun second(x: Float, y: Float, span: Float): Gesture? {
        multiple = true
        originX = x
        originY = y
        this.x = x
        this.y = y
        this.span = span
        originSpan = span
        if (!dragging) return null
        dragging = false
        moved = true
        return Gesture.Button(1, false)
    }

    fun move(x: Float, y: Float, span: Float? = null): Gesture? {
        var dx = x - this.x
        var dy = y - this.y
        val distance = hypot(x - originX, y - originY)
        val change = if (span != null) abs(span - originSpan) else 0f
        val wasMoved = moved
        if (distance > slop || change > slop) moved = true
        val result = when {
            multiple && span == null -> null
            multiple && span != null -> {
                if (multi == Multi.Undecided && moved) multi = if (change > distance) Multi.Pinch else Multi.Scroll
                when (multi) {
                    Multi.Pinch -> Gesture.Zoom(span / this.span.coerceAtLeast(1f))
                    Multi.Scroll -> Gesture.Wheel(dx, dy)
                    Multi.Undecided -> null
                }
            }
            moved || dragging -> {
                if (!wasMoved && !dragging) { dx = x - originX; dy = y - originY }
                Gesture.Move(dx, dy)
            }
            else -> null
        }
        this.x = x
        this.y = y
        if (span != null) this.span = span
        return result
    }

    fun up(time: Long, cancelled: Boolean = false): Gesture? {
        val result = when {
            dragging -> Gesture.Button(1, false)
            cancelled || moved || time - downAt > 350 -> null
            multiple -> Gesture.Click(3)
            else -> { lastTap = time; tapX = x; tapY = y; Gesture.Click(1) }
        }
        dragging = false
        if (cancelled) lastTap = -1000L
        return result
    }
}

internal data class HudToast(val text: String, val until: Long?, val warning: Boolean)

internal class ToastPolicy {
    var current: HudToast? = null
        private set
    private var lastWarning: Long? = null

    fun show(text: String, now: Long, persistent: Boolean = false, warning: Boolean = false): HudToast {
        return HudToast(text, if (persistent) null else now + 2000, warning).also { current = it }
    }

    fun poor(now: Long): HudToast? {
        if (current?.until == null && current != null) return null
        if (lastWarning?.let { now - it < 30_000 } == true) return null
        lastWarning = now
        return show("Качество сети снизилось", now, warning = true)
    }

    fun expire(now: Long) {
        if (current?.until?.let { now >= it } == true) current = null
    }
}

internal class ClipboardEcho {
    private var written: ByteArray? = null
    private var sent: ByteArray? = null

    fun valid(text: String?): String? = text?.replace("\r\n", "\n")?.takeIf {
        it.isNotEmpty() && it.length <= 4 * 1024 * 1024 && '\u0000' !in it && it.toByteArray(Charsets.UTF_8).size <= 4 * 1024 * 1024
    }

    private fun hash(text: String): ByteArray = MessageDigest.getInstance("SHA-256").digest(text.toByteArray(Charsets.UTF_8))
    private fun matches(a: ByteArray?, b: ByteArray) = a != null && a.contentEquals(b)

    fun shouldSend(text: String): Boolean {
        val signature = hash(text)
        if (matches(written, signature) || matches(sent, signature)) return false
        // A genuine local edit permits recopying an earlier remote value later.
        written = null
        return true
    }

    fun didSend(text: String) { sent = hash(text) }
    fun shouldApply(text: String, local: String?): Boolean = local != text && !matches(written, hash(text))
    fun didApply(text: String) { written = hash(text) }
}

internal data class PipPolicy(val supported: Boolean, val automatic: Boolean) {
    fun autoEnter(running: Boolean, sdk: Int) = supported && automatic && running && sdk >= 31
    fun legacyEnter(running: Boolean, sdk: Int) = supported && automatic && running && sdk in 26..30
    fun keepAudio(stopped: Boolean, inPip: Boolean) = !stopped || inPip
    fun hideControls(inPip: Boolean, entering: Boolean = false) = inPip || entering
    fun ratio(width: Int, height: Int): Pair<Int, Int> {
        val w = width.coerceAtLeast(1)
        val h = height.coerceAtLeast(1)
        return when {
            w.toLong() * 100 > h.toLong() * 239 -> 239 to 100
            h.toLong() * 100 > w.toLong() * 239 -> 100 to 239
            else -> w to h
        }
    }
}

