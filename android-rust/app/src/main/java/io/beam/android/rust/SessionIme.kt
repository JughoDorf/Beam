package io.beam.android.rust

import android.content.Context
import android.text.InputType
import android.view.KeyEvent
import android.view.View
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection

internal class SessionIme(context: Context, private val text: (String) -> Boolean, private val key: (Int) -> Boolean) : View(context) {
    init { isFocusable = true; isFocusableInTouchMode = true }
    override fun onCheckIsTextEditor() = true

    override fun onCreateInputConnection(outAttrs: EditorInfo): InputConnection {
        outAttrs.inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        outAttrs.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI or EditorInfo.IME_ACTION_NONE
        return object : BaseInputConnection(this, false) {
            private var composing = ""
            override fun setComposingText(text: CharSequence?, newCursorPosition: Int): Boolean {
                composing = text?.toString().orEmpty()
                return true
            }
            override fun finishComposingText(): Boolean {
                val value = composing
                composing = ""
                return value.isEmpty() || text(value)
            }
            override fun commitText(text: CharSequence?, newCursorPosition: Int): Boolean {
                composing = ""
                return text?.toString()?.let(this@SessionIme.text) ?: false
            }
            override fun deleteSurroundingText(beforeLength: Int, afterLength: Int): Boolean {
                if (composing.isNotEmpty()) {
                    composing = composing.dropLast(beforeLength.coerceIn(0, composing.length))
                    return true
                }
                repeat(beforeLength.coerceIn(0, 64)) { key(0x08) }
                repeat(afterLength.coerceIn(0, 64)) { key(0x2e) }
                return true
            }
            override fun deleteSurroundingTextInCodePoints(beforeLength: Int, afterLength: Int) =
                deleteSurroundingText(beforeLength, afterLength)
            override fun sendKeyEvent(event: KeyEvent): Boolean {
                val code = SessionInput.virtualKey(event.keyCode)
                return code != 0 && (event.action != KeyEvent.ACTION_DOWN || key(code))
            }
        }
    }
}

