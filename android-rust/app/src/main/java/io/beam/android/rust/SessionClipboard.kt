package io.beam.android.rust

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext

internal class SessionClipboard(
    context: Context,
    private val scope: CoroutineScope,
    private val command: (String, String) -> String?,
    private val permitted: () -> Boolean,
    private val notice: (String, Boolean) -> Unit,
) : AutoCloseable {
    private val system = context.getSystemService(ClipboardManager::class.java)
    private val echo = ClipboardEcho()
    private val operations = Mutex()
    private var focused = false
    private var local: String? = null
    private var copyJob: Job? = null
    private var receiveJob: Job? = null
    private var pending: Pair<String, String?>? = null
    private val listener = ClipboardManager.OnPrimaryClipChangedListener {
        if (focused && permitted()) copy(false)
    }

    init { system?.addPrimaryClipChangedListener(listener) }

    fun focus(value: Boolean) {
        if (focused == value) return
        focused = value
        if (!permitted()) { pending = null; return }
        if (value) {
            val text = current()
            pending?.let { (remote, original) ->
                if (text == original) runCatching { apply(remote, text) }
            }
            pending = null
            if (receiveJob?.isActive != true || text != local) copy(false)
        } else receive(false)
    }

    private fun current(): String? {
        if (!focused) return null
        return runCatching { echo.valid(system?.primaryClip?.getItemAt(0)?.text?.toString()) }.getOrNull()
    }

    fun copy(explicit: Boolean) {
        if (!focused || !permitted()) return
        val text = current()
        local = text
        if (text == null) {
            if (explicit) notice("В буфере обмена нет текста", false)
            return
        }
        copyJob?.cancel()
        copyJob = run(explicit) {
            if (!echo.shouldSend(text)) {
                if (explicit) notice("Текст уже синхронизирован", false)
                return@run
            }
            withContext(Dispatchers.IO) { command("copy", text) }
            echo.didSend(text)
            if (explicit) notice("Текст отправлен на ПК", false)
        }
    }

    fun receive(explicit: Boolean) {
        if (!permitted()) return
        val original = if (focused) current() else local
        receiveJob?.cancel()
        receiveJob = run(explicit) {
            val remote = withContext(Dispatchers.IO) { command("paste", "") }
            if (!permitted()) return@run
            if (remote != null) {
                if (focused && current() == original) apply(remote, original)
                else if (!focused) pending = remote to original
                if (explicit) notice("Текст получен с ПК", false)
            } else if (explicit) notice("Буфер обмена ПК пуст", false)
        }
    }

    private fun apply(text: String, previous: String?) {
        if (!echo.shouldApply(text, previous)) return
        echo.didApply(text)
        system?.setPrimaryClip(ClipData.newPlainText("Beam", text))
        local = text
    }

    private fun run(explicit: Boolean, action: suspend () -> Unit): Job = scope.launch {
        try {
            operations.withLock { action() }
        } catch (cancelled: CancellationException) {
            throw cancelled
        } catch (failure: Exception) {
            if (explicit) notice(failure.message ?: "Не удалось обменяться буфером", true)
        }
    }

    override fun close() {
        copyJob?.cancel()
        receiveJob?.cancel()
        system?.removePrimaryClipChangedListener(listener)
        pending = null
        focused = false
    }
}
