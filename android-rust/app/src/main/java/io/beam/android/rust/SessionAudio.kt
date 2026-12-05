package io.beam.android.rust

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioFormat
import android.media.AudioManager
import android.media.AudioTrack
import android.media.MediaCodec
import android.media.MediaFormat
import android.os.Handler
import android.os.HandlerThread
import android.os.Process
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.ArrayDeque
import java.util.concurrent.atomic.AtomicBoolean

internal class SessionAudio(context: Context, private val error: (String) -> Unit) : AutoCloseable {
    private val thread = HandlerThread("Beam Opus", Process.THREAD_PRIORITY_AUDIO).apply { start() }
    private val handler = Handler(thread.looper)
    private val manager = context.getSystemService(AudioManager::class.java)
    private val attrs = AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_GAME)
        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build()
    private val focus = AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
        .setAudioAttributes(attrs).setWillPauseWhenDucked(true)
        .setOnAudioFocusChangeListener(::focusChanged, handler).build()
    private val queue = EncodedInbox(depth = 4, maxBytes = 1500, needsKey = false)
    private val inputs = ArrayDeque<Int>()
    private val closed = AtomicBoolean(false)
    private val posted = AtomicBoolean(false)
    @Volatile private var accepting = false
    private var requested = false
    private var foreground = false
    private var focusHeld = false
    private var focused = false
    private var codec: MediaCodec? = null
    private var track: AudioTrack? = null
    private var format: AudioSpec? = null
    private data class AudioSpec(val rate: Int, val channels: Int, val packetSamples: Int)

    fun configure(rate: Int, channels: Int, samplesPerPacket: Int) {
        handler.post {
            if (closed.get()) return@post
            releaseAudio()
            format = AudioSpec(rate, channels, samplesPerPacket)
            if (focused && requested && foreground) startOutput()
        }
    }

    fun enabled(value: Boolean) {
        handler.post {
            requested = value
            applyFocus()
        }
    }

    fun foreground(value: Boolean) {
        handler.post {
            foreground = value
            applyFocus()
        }
    }

    fun packet(buffer: ByteBuffer, size: Int, ptsUs: Long) {
        if (!accepting || closed.get()) return
        queue.offer(buffer, size, ptsUs, false)
        if (posted.compareAndSet(false, true)) handler.post {
            posted.set(false)
            codec?.let(::drain)
        }
    }

    private fun applyFocus() {
        if (closed.get() || !requested || !foreground) {
            focused = false
            releaseAudio()
            if (focusHeld) manager.abandonAudioFocusRequest(focus)
            focusHeld = false
            return
        }
        if (!focusHeld) {
            focusHeld = manager.requestAudioFocus(focus) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED
            focused = focusHeld
            if (!focusHeld) error("Звук недоступен. Android не предоставил аудиофокус")
        }
        if (focused && codec == null) startOutput()
    }

    private fun focusChanged(change: Int) {
        focused = change == AudioManager.AUDIOFOCUS_GAIN
        if (change == AudioManager.AUDIOFOCUS_LOSS) {
            if (focusHeld) manager.abandonAudioFocusRequest(focus)
            focusHeld = false
        }
        if (focused && requested && foreground && !closed.get()) startOutput() else releaseAudio()
    }

    private fun startOutput() {
        val spec = format ?: return
        if (codec != null || closed.get()) return
        try {
            val channel = if (spec.channels == 1) AudioFormat.CHANNEL_OUT_MONO else AudioFormat.CHANNEL_OUT_STEREO
            val minimum = AudioTrack.getMinBufferSize(spec.rate, channel, AudioFormat.ENCODING_PCM_16BIT)
            require(minimum > 0) { "Unsupported PCM output" }
            val buffer = maxOf(minimum, spec.packetSamples * spec.channels * 2 * 4)
            val pcm = AudioFormat.Builder().setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                .setSampleRate(spec.rate).setChannelMask(channel).build()
            val output = AudioTrack.Builder().setAudioAttributes(attrs).setAudioFormat(pcm)
                .setTransferMode(AudioTrack.MODE_STREAM).setBufferSizeInBytes(buffer)
                .setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY).build()
            track = output
            check(output.state == AudioTrack.STATE_INITIALIZED)
            output.setBufferSizeInFrames(maxOf(spec.packetSamples * 3, 480))
            val input = MediaFormat.createAudioFormat("audio/opus", spec.rate, spec.channels)
            input.setInteger(MediaFormat.KEY_PCM_ENCODING, AudioFormat.ENCODING_PCM_16BIT)
            val head = ByteBuffer.allocate(19).order(ByteOrder.LITTLE_ENDIAN)
            head.put("OpusHead".toByteArray(Charsets.US_ASCII))
                .put(1.toByte()).put(spec.channels.toByte()).putShort(0)
                .putInt(spec.rate).putShort(0).put(0.toByte()).flip()
            input.setByteBuffer("csd-0", head)
            input.setByteBuffer("csd-1", ByteBuffer.allocate(8).order(ByteOrder.nativeOrder()).putLong(0, 0))
            input.setByteBuffer("csd-2", ByteBuffer.allocate(8).order(ByteOrder.nativeOrder()).putLong(0, 80_000_000L))
            val decoder = MediaCodec.createDecoderByType("audio/opus")
            codec = decoder
            decoder.setCallback(callback, handler)
            decoder.configure(input, null, null, 0)
            decoder.start()
            output.play()
            accepting = true
        } catch (_: Exception) {
            releaseAudio()
            error("Не удалось запустить звук сеанса")
        }
    }

    private val callback = object : MediaCodec.Callback() {
        override fun onInputBufferAvailable(decoder: MediaCodec, index: Int) {
            if (decoder !== codec || closed.get()) return
            inputs.addLast(index)
            drain(decoder)
        }
        override fun onOutputBufferAvailable(decoder: MediaCodec, index: Int, info: MediaCodec.BufferInfo) {
            if (decoder !== codec || closed.get()) return
            try {
                if (focused && info.size > 0) {
                    decoder.getOutputBuffer(index)?.apply {
                        position(info.offset)
                        limit(info.offset + info.size)
                        track?.write(this, info.size, AudioTrack.WRITE_NON_BLOCKING)
                    }
                }
                decoder.releaseOutputBuffer(index, false)
            } catch (_: Exception) {
                releaseAudio()
                error("Звук сеанса остановлен")
            }
        }
        override fun onOutputFormatChanged(decoder: MediaCodec, output: MediaFormat) = Unit
        override fun onError(decoder: MediaCodec, error: MediaCodec.CodecException) {
            if (decoder === codec) {
                releaseAudio()
                this@SessionAudio.error("Декодер Opus остановлен")
            }
        }
    }

    private fun drain(decoder: MediaCodec) {
        while (inputs.isNotEmpty()) {
            val packet = queue.take() ?: break
            try {
                val index = inputs.removeFirst()
                val target = decoder.getInputBuffer(index) ?: throw IllegalStateException("Opus input buffer")
                target.clear()
                target.put(packet.buffer)
                decoder.queueInputBuffer(index, 0, packet.size, packet.ptsUs, 0)
            } catch (_: Exception) {
                releaseAudio()
                error("Декодер Opus остановлен")
                return
            } finally {
                queue.recycle(packet)
            }
        }
    }

    private fun releaseAudio() {
        accepting = false
        queue.reset()
        inputs.clear()
        val previous = codec
        codec = null
        if (previous != null) {
            runCatching { previous.stop() }
            runCatching { previous.release() }
        }
        track?.let {
            runCatching { it.pause() }
            runCatching { it.flush() }
            runCatching { it.release() }
        }
        track = null
    }

    override fun close() {
        if (!closed.compareAndSet(false, true)) return
        accepting = false
        handler.post {
            releaseAudio()
            if (focusHeld) manager.abandonAudioFocusRequest(focus)
            focusHeld = false
            thread.quitSafely()
        }
    }
}

