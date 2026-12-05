package io.beam.android.rust

import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.roundToInt

internal enum class TouchMode { Direct, Trackpad, Capture }

internal class SessionInput(
    private val view: View,
    slop: Float,
    var mode: TouchMode,
    private val desktop: () -> Boolean,
    private val send: (Int, Int, Int, Int) -> Boolean,
    private val zoom: (Float) -> Unit,
    private val onCapture: (Boolean) -> Unit,
    private val onMenu: () -> Unit,
    private val pad: (PadState) -> Boolean,
    private val allowGamepad: Boolean,
    private val television: Boolean,
) {
    private val touchpad = Touchpad(slop)
    private val chord = CaptureChord()
    private val keys = mutableSetOf<Int>()
    private val buttons = mutableSetOf<Int>()
    private var pointer = -1
    private var dxRest = 0f
    private var dyRest = 0f
    private var vRest = 0f
    private var hRest = 0f
    private var padState = PadState()
    private var lastPadSent = PadState()
    private var padKeys = 0
    private var hat = 0
    private var combo = false
    private var backOpened = false
    private var l2Key = 0
    private var r2Key = 0

    fun capture() {
        if (mode == TouchMode.Capture && desktop() && view.hasWindowFocus()) {
            view.requestFocus()
            view.requestPointerCapture()
        }
    }

    fun captureChanged(captured: Boolean) {
        if (!captured) release(releaseCapture = false)
        onCapture(captured)
    }

    fun release(releaseCapture: Boolean = true) {
        keys.toList().forEach { key(it, false) }
        buttons.toList().forEach { button(it, false) }
        keys.clear()
        buttons.clear()
        pointer = -1
        touchpad.up(0, cancelled = true)
        chord.reset()
        dxRest = 0f
        dyRest = 0f
        vRest = 0f
        hRest = 0f
        if (releaseCapture && view.hasPointerCapture()) view.releasePointerCapture()
        if (lastPadSent.buttons != 0 || lastPadSent.hasAxes()) sendPad(PadState(kind = lastPadSent.kind))
        padState = PadState(kind = lastPadSent.kind)
        padKeys = 0
        hat = 0
        l2Key = 0
        r2Key = 0
    }

    fun touch(event: MotionEvent): Boolean {
        if (!desktop()) return false
        if (event.isFromSource(InputDevice.SOURCE_MOUSE)) return mouse(event, relative = false)
        if (mode != TouchMode.Trackpad) {
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> { pointer = event.getPointerId(0); absolute(event.x, event.y); button(1, true) }
                MotionEvent.ACTION_MOVE -> event.findPointerIndex(pointer).takeIf { it >= 0 }?.let {
                    absolute(event.getX(it), event.getY(it))
                }
                MotionEvent.ACTION_POINTER_UP, MotionEvent.ACTION_UP -> {
                    val index = event.actionIndex
                    if (event.getPointerId(index) == pointer) {
                        absolute(event.getX(index), event.getY(index))
                        button(1, false)
                        pointer = -1
                    }
                }
                MotionEvent.ACTION_CANCEL -> { button(1, false); pointer = -1 }
            }
            return true
        }
        fun midpoint() = (event.getX(0) + event.getX(1)) / 2 to (event.getY(0) + event.getY(1)) / 2
        fun span() = hypot(event.getX(0) - event.getX(1), event.getY(0) - event.getY(1))
        val gesture = when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> touchpad.down(event.x, event.y, event.eventTime)
            MotionEvent.ACTION_POINTER_DOWN -> if (event.pointerCount == 2) {
                val (x, y) = midpoint()
                touchpad.second(x, y, span())
            } else null
            MotionEvent.ACTION_MOVE -> if (event.pointerCount == 2) {
                val (x, y) = midpoint()
                touchpad.move(x, y, span())
            } else if (event.pointerCount == 1) touchpad.move(event.x, event.y) else null
            MotionEvent.ACTION_UP -> touchpad.up(event.eventTime)
            MotionEvent.ACTION_CANCEL -> touchpad.up(event.eventTime, cancelled = true)
            else -> null
        }
        when (gesture) {
            is Gesture.Move -> move(gesture.x, gesture.y)
            is Gesture.Wheel -> wheel(gesture.y * 3f, -gesture.x * 3f)
            is Gesture.Zoom -> zoom(gesture.factor)
            is Gesture.Button -> button(gesture.button, gesture.down)
            is Gesture.Click -> click(gesture.button)
            null -> Unit
        }
        return true
    }

    fun mouse(event: MotionEvent, relative: Boolean): Boolean {
        if (!desktop()) return false
        if (event.actionMasked == MotionEvent.ACTION_SCROLL) {
            wheel(event.getAxisValue(MotionEvent.AXIS_VSCROLL) * 120f, event.getAxisValue(MotionEvent.AXIS_HSCROLL) * 120f)
        } else if (relative || event.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE)) {
            if (event.actionMasked == MotionEvent.ACTION_MOVE) {
                for (i in 0 until event.historySize) move(event.getHistoricalX(i), event.getHistoricalY(i))
                move(event.x, event.y)
            }
        } else {
            absolute(event.x, event.y)
            if (event.actionMasked == MotionEvent.ACTION_DOWN && mode == TouchMode.Capture) capture()
        }
        if (event.actionMasked == MotionEvent.ACTION_CANCEL) buttons.toList().forEach { button(it, false) }
        else if (event.actionMasked != MotionEvent.ACTION_SCROLL) {
            for ((flag, id) in mouseMapping) button(id, event.buttonState and flag != 0)
        }
        return true
    }

    private fun absolute(x: Float, y: Float) {
        if (view.width <= 0 || view.height <= 0) return
        send(0, (x / view.width * 32766).roundToInt().coerceIn(0, 32766),
            (y / view.height * 32766).roundToInt().coerceIn(0, 32766), 0)
    }

    private fun move(x: Float, y: Float) {
        dxRest += x
        dyRest += y
        val ix = dxRest.toInt()
        val iy = dyRest.toInt()
        if ((ix != 0 || iy != 0) && send(3, ix, iy, 0)) { dxRest -= ix; dyRest -= iy }
        dxRest = dxRest.coerceIn(-1024f, 1024f)
        dyRest = dyRest.coerceIn(-1024f, 1024f)
    }

    private fun wheel(vertical: Float, horizontal: Float) {
        vRest = (vRest + vertical).coerceIn(-960f, 960f)
        hRest = (hRest + horizontal).coerceIn(-960f, 960f)
        val v = vRest.toInt()
        val h = hRest.toInt()
        if ((v != 0 || h != 0) && send(4, v, h, 0)) { vRest -= v; hRest -= h }
    }

    private fun button(code: Int, down: Boolean): Boolean {
        if ((code in buttons) == down) return false
        if (!send(1, if (down) 1 else 0, code, 0)) return false
        if (down) buttons.add(code) else buttons.remove(code)
        return true
    }

    private fun click(code: Int) { if (button(code, true)) button(code, false) }

    fun key(code: Int, down: Boolean): Boolean {
        if (!down && code !in keys) return false
        val modifiers = (if (0xa0 in keys || 0xa1 in keys) 1 else 0) or
            (if (LEFT_CTRL in keys || 0xa3 in keys) 2 else 0) or
            (if (LEFT_ALT in keys || 0xa5 in keys) 4 else 0) or
            (if (0x5b in keys || 0x5c in keys) 8 else 0)
        if (!send(2, if (down) 1 else 0, code, modifiers)) return false
        if (down) keys.add(code) else keys.remove(code)
        return true
    }

    fun special(code: Int): Boolean {
        if (!desktop()) return false
        if (code in listOf(LEFT_CTRL, LEFT_ALT, 0x5b)) return key(code, code !in keys)
        return key(code, true) && key(code, false)
    }

    fun secureAttention(): Boolean {
        if (!desktop()) return false
        val control = LEFT_CTRL !in keys && 0xa3 !in keys
        val alt = LEFT_ALT !in keys && 0xa5 !in keys
        val first = !control || key(LEFT_CTRL, true)
        val second = first && (!alt || key(LEFT_ALT, true))
        val sent = second && special(0x2e)
        if (alt) key(LEFT_ALT, false)
        if (control) key(LEFT_CTRL, false)
        return sent
    }

    fun keyboard(event: KeyEvent, remote: Boolean): Boolean {
        val down = event.action == KeyEvent.ACTION_DOWN
        if (!down && event.action != KeyEvent.ACTION_UP) return false
        if (event.keyCode == KeyEvent.KEYCODE_BACK && remote) {
            if (view.hasPointerCapture() && event.isFromSource(InputDevice.SOURCE_MOUSE)) return true
            if (television && down && !backOpened && (event.isLongPress ||
                    event.eventTime - event.downTime >= ViewConfiguration.getLongPressTimeout())) {
                backOpened = true
                onMenu()
            }
            if (!down) {
                if (!backOpened) onMenu()
                backOpened = false
            }
            return true
        }
        if (event.isFromSource(InputDevice.SOURCE_GAMEPAD) || event.isFromSource(InputDevice.SOURCE_JOYSTICK)) {
            val mask = gamepadKey(event.keyCode)
            if (mask != 0 || event.keyCode in KeyEvent.KEYCODE_BUTTON_L2..KeyEvent.KEYCODE_BUTTON_R2) {
                if (mask != 0) padKeys = if (down) padKeys or mask else padKeys and mask.inv()
                if (event.keyCode == KeyEvent.KEYCODE_BUTTON_L2) l2Key = if (down) 255 else 0
                if (event.keyCode == KeyEvent.KEYCODE_BUTTON_R2) r2Key = if (down) 255 else 0
                val shortcut = padKeys and 0x30 == 0x30 || padKeys and 0x310 == 0x310
                if (remote && shortcut && !combo) {
                    combo = true
                    onMenu()
                    return true
                }
                if (!shortcut && padKeys and 0x330 == 0) combo = false
                if (!remote || !allowGamepad) return false
                if (combo) return true
                return sendPad(padState.copy(buttons = padKeys or hat, lt = maxOf(l2Key, padState.lt),
                    rt = maxOf(r2Key, padState.rt), kind = deviceKind(event.device)))
            }
        }
        if (!remote || !desktop()) return false
        if (television && event.isFromSource(InputDevice.SOURCE_DPAD) && !externalPointerOrPad()) {
            val delta = (16 + event.repeatCount * 5).coerceAtMost(65).toFloat()
            when (event.keyCode) {
                KeyEvent.KEYCODE_DPAD_LEFT -> if (down) move(-delta, 0f)
                KeyEvent.KEYCODE_DPAD_RIGHT -> if (down) move(delta, 0f)
                KeyEvent.KEYCODE_DPAD_UP -> if (down) move(0f, -delta)
                KeyEvent.KEYCODE_DPAD_DOWN -> if (down) move(0f, delta)
                KeyEvent.KEYCODE_DPAD_CENTER -> button(1, down)
                else -> return false
            }
            return true
        }
        val code = virtualKey(event.keyCode)
        if (view.hasPointerCapture() && chord.key(if (code == 0) -event.keyCode else code, down)) {
            release()
            return true
        }
        if (code == 0) return false
        return key(code, down)
    }

    fun controller(event: MotionEvent): Boolean {
        if (!allowGamepad || !event.isFromSource(InputDevice.SOURCE_JOYSTICK) ||
            event.actionMasked != MotionEvent.ACTION_MOVE) return false
        val device = event.device
        fun value(axis: Int) = event.getAxisValue(axis).takeIf { it.isFinite() } ?: 0f
        fun exists(axis: Int) = device?.getMotionRange(axis, event.source) != null
        fun stick(axis: Int, invert: Boolean = false): Int {
            val input = value(axis).coerceIn(-1f, 1f)
            val flat = device?.getMotionRange(axis, event.source)?.flat ?: .08f
            return if (abs(input) <= flat) 0 else (input * if (invert) -32767 else 32767).roundToInt()
        }
        fun trigger(primary: Int, fallback: Int): Int {
            val axis = if (exists(primary)) primary else fallback
            val range = device?.getMotionRange(axis, event.source) ?: return 0
            return ((value(axis) - range.min) / range.range.coerceAtLeast(.01f) * 255f).roundToInt().coerceIn(0, 255)
        }
        val x = value(MotionEvent.AXIS_HAT_X)
        val y = value(MotionEvent.AXIS_HAT_Y)
        hat = (if (x < -.5f) 4 else if (x > .5f) 8 else 0) or (if (y < -.5f) 1 else if (y > .5f) 2 else 0)
        padState = PadState(padKeys or hat, stick(MotionEvent.AXIS_X), stick(MotionEvent.AXIS_Y, true),
            stick(if (exists(MotionEvent.AXIS_Z)) MotionEvent.AXIS_Z else MotionEvent.AXIS_RX),
            stick(if (exists(MotionEvent.AXIS_RZ)) MotionEvent.AXIS_RZ else MotionEvent.AXIS_RY, true),
            trigger(MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_BRAKE),
            trigger(MotionEvent.AXIS_RTRIGGER, MotionEvent.AXIS_GAS), deviceKind(device))
        return sendPad(padState.copy(lt = maxOf(l2Key, padState.lt), rt = maxOf(r2Key, padState.rt)))
    }

    private fun sendPad(value: PadState): Boolean {
        if (!pad(value)) return false
        lastPadSent = value
        return true
    }

    private fun externalPointerOrPad() = InputDevice.getDeviceIds().any { id ->
        InputDevice.getDevice(id)?.let {
            !it.isVirtual && (it.supportsSource(InputDevice.SOURCE_MOUSE) || it.supportsSource(InputDevice.SOURCE_GAMEPAD))
        } == true
    }

    private fun deviceKind(device: InputDevice?) = when (device?.vendorId) {
        0x045e -> 1
        0x054c -> 2
        0x057e -> 3
        else -> 0
    }

    companion object {
        private val mouseMapping = listOf(
            MotionEvent.BUTTON_PRIMARY to 1, MotionEvent.BUTTON_SECONDARY to 3, MotionEvent.BUTTON_TERTIARY to 2,
            MotionEvent.BUTTON_BACK to 4, MotionEvent.BUTTON_FORWARD to 5,
        )
        fun gamepadKey(key: Int): Int = when (key) {
            KeyEvent.KEYCODE_DPAD_UP -> 1
            KeyEvent.KEYCODE_DPAD_DOWN -> 2
            KeyEvent.KEYCODE_DPAD_LEFT -> 4
            KeyEvent.KEYCODE_DPAD_RIGHT -> 8
            KeyEvent.KEYCODE_BUTTON_START -> 0x10
            KeyEvent.KEYCODE_BUTTON_SELECT -> 0x20
            KeyEvent.KEYCODE_BUTTON_THUMBL -> 0x40
            KeyEvent.KEYCODE_BUTTON_THUMBR -> 0x80
            KeyEvent.KEYCODE_BUTTON_L1 -> 0x100
            KeyEvent.KEYCODE_BUTTON_R1 -> 0x200
            KeyEvent.KEYCODE_BUTTON_MODE -> 0x400
            KeyEvent.KEYCODE_BUTTON_A -> 0x1000
            KeyEvent.KEYCODE_BUTTON_B -> 0x2000
            KeyEvent.KEYCODE_BUTTON_X -> 0x4000
            KeyEvent.KEYCODE_BUTTON_Y -> 0x8000
            else -> 0
        }

        fun virtualKey(key: Int): Int = when (key) {
            in KeyEvent.KEYCODE_A..KeyEvent.KEYCODE_Z -> 'A'.code + key - KeyEvent.KEYCODE_A
            in KeyEvent.KEYCODE_0..KeyEvent.KEYCODE_9 -> '0'.code + key - KeyEvent.KEYCODE_0
            in KeyEvent.KEYCODE_F1..KeyEvent.KEYCODE_F12 -> 0x70 + key - KeyEvent.KEYCODE_F1
            KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_DPAD_CENTER -> 0x0d
            KeyEvent.KEYCODE_ESCAPE -> 0x1b
            KeyEvent.KEYCODE_DEL -> 0x08
            KeyEvent.KEYCODE_FORWARD_DEL -> 0x2e
            KeyEvent.KEYCODE_SPACE -> 0x20
            KeyEvent.KEYCODE_TAB -> 0x09
            KeyEvent.KEYCODE_DPAD_LEFT -> 0x25
            KeyEvent.KEYCODE_DPAD_UP -> 0x26
            KeyEvent.KEYCODE_DPAD_RIGHT -> 0x27
            KeyEvent.KEYCODE_DPAD_DOWN -> 0x28
            KeyEvent.KEYCODE_SHIFT_LEFT -> 0xa0
            KeyEvent.KEYCODE_SHIFT_RIGHT -> 0xa1
            KeyEvent.KEYCODE_CTRL_LEFT -> 0xa2
            KeyEvent.KEYCODE_CTRL_RIGHT -> 0xa3
            KeyEvent.KEYCODE_ALT_LEFT -> 0xa4
            KeyEvent.KEYCODE_ALT_RIGHT -> 0xa5
            KeyEvent.KEYCODE_META_LEFT -> 0x5b
            KeyEvent.KEYCODE_META_RIGHT -> 0x5c
            KeyEvent.KEYCODE_MINUS -> 0xbd
            KeyEvent.KEYCODE_EQUALS -> 0xbb
            KeyEvent.KEYCODE_LEFT_BRACKET -> 0xdb
            KeyEvent.KEYCODE_RIGHT_BRACKET -> 0xdd
            KeyEvent.KEYCODE_BACKSLASH -> 0xdc
            KeyEvent.KEYCODE_SEMICOLON -> 0xba
            KeyEvent.KEYCODE_APOSTROPHE -> 0xde
            KeyEvent.KEYCODE_GRAVE -> 0xc0
            KeyEvent.KEYCODE_COMMA -> 0xbc
            KeyEvent.KEYCODE_PERIOD -> 0xbe
            KeyEvent.KEYCODE_SLASH -> 0xbf
            KeyEvent.KEYCODE_INSERT -> 0x2d
            KeyEvent.KEYCODE_SYSRQ -> 0x2c
            KeyEvent.KEYCODE_CAPS_LOCK -> 0x14
            KeyEvent.KEYCODE_NUM_LOCK -> 0x90
            in KeyEvent.KEYCODE_NUMPAD_0..KeyEvent.KEYCODE_NUMPAD_9 -> 0x60 + key - KeyEvent.KEYCODE_NUMPAD_0
            KeyEvent.KEYCODE_NUMPAD_ENTER -> 0x0d
            KeyEvent.KEYCODE_NUMPAD_MULTIPLY -> 0x6a
            KeyEvent.KEYCODE_NUMPAD_ADD -> 0x6b
            KeyEvent.KEYCODE_NUMPAD_SUBTRACT -> 0x6d
            KeyEvent.KEYCODE_NUMPAD_DOT -> 0x6e
            KeyEvent.KEYCODE_NUMPAD_DIVIDE -> 0x6f
            KeyEvent.KEYCODE_MOVE_HOME -> 0x24
            KeyEvent.KEYCODE_MOVE_END -> 0x23
            KeyEvent.KEYCODE_PAGE_UP -> 0x21
            KeyEvent.KEYCODE_PAGE_DOWN -> 0x22
            else -> 0
        }
    }
}

internal data class PadState(
    val buttons: Int = 0, val lx: Int = 0, val ly: Int = 0, val rx: Int = 0, val ry: Int = 0,
    val lt: Int = 0, val rt: Int = 0, val kind: Int = 0,
) {
    fun hasAxes() = lx != 0 || ly != 0 || rx != 0 || ry != 0 || lt != 0 || rt != 0
}
