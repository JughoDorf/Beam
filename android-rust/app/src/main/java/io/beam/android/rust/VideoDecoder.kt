package io.beam.android.rust

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.os.Process
import android.view.Surface
import java.nio.ByteBuffer
import java.util.ArrayDeque
import java.util.concurrent.atomic.AtomicBoolean

internal enum class VideoFormat(val wire: Int, val mime: String) {
    AVC(1, "video/avc"), HEVC(0x100, "video/hevc"), AV1(0x1000, "video/av01");
}

internal data class VideoSpec(val format: VideoFormat, val width: Int, val height: Int, val fps: Int)

internal object AndroidDecoders {
    private val codecs by lazy { MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos }

    fun candidates(spec: VideoSpec): List<DecoderCandidate> = rankDecoders(codecs.mapNotNull { info ->
        if (info.isEncoder || (Build.VERSION.SDK_INT >= 29 && info.isAlias)) return@mapNotNull null
        val type = info.supportedTypes.firstOrNull { it.equals(spec.format.mime, true) } ?: return@mapNotNull null
        val caps = runCatching { info.getCapabilitiesForType(type) }.getOrNull() ?: return@mapNotNull null
        if (caps.isFeatureRequired(MediaCodecInfo.CodecCapabilities.FEATURE_SecurePlayback) ||
            caps.isFeatureRequired(MediaCodecInfo.CodecCapabilities.FEATURE_TunneledPlayback)) return@mapNotNull null
        val video = caps.videoCapabilities ?: return@mapNotNull null
        if (!video.isSizeSupported(spec.width, spec.height)) return@mapNotNull null
        val lower = info.name.lowercase()
        val software = lower.startsWith("c2.android.") || lower.startsWith("omx.google.") ||
            lower.startsWith("c2.google.") || lower.startsWith("omx.ffmpeg.")
        val hardware = !software && if (Build.VERSION.SDK_INT >= 29) info.isHardwareAccelerated else true
        DecoderCandidate(info.name, hardware,
            video.areSizeAndRateSupported(spec.width, spec.height, spec.fps.toDouble()),
            Build.VERSION.SDK_INT >= 30 && caps.isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency))
    })

    fun supported(options: StreamOptions): Int {
        val choices = VideoFormat.entries.associateWith { candidates(VideoSpec(it, options.width, options.height, options.fps)) }
        val hardware = choices.filterValues { candidates -> candidates.any { it.hardware } }.keys
        val supported = hardware.ifEmpty { choices.filterValues { it.isNotEmpty() }.keys }.toMutableSet()
        if (choices[VideoFormat.AVC].orEmpty().isNotEmpty()) supported.add(VideoFormat.AVC)
        return supported.fold(0) { all, format -> all or format.wire }
    }
}

internal class VideoDecoder(
    private val requestIdr: () -> Unit,
    private val onMessage: (String) -> Unit,
    private val report: (String, Boolean, Int, Int, Long, Long) -> Unit,
    private val onPicture: (Int, Int) -> Unit,
) : AutoCloseable {
    private val thread = HandlerThread("Beam MediaCodec", Process.THREAD_PRIORITY_DISPLAY).apply { start() }
    private val handler = Handler(thread.looper)
    private val inbox = EncodedInbox(depth = 3, maxBytes = 8 * 1024 * 1024, needsKey = true)
    private val drainScheduled = AtomicBoolean(false)
    private val closed = AtomicBoolean(false)
    @Volatile private var accepting = false
    private var spec: VideoSpec? = null
    private var surface: Surface? = null
    private var surfaceWidth = 0
    private var surfaceHeight = 0
    private var codec: MediaCodec? = null
    private var selected: DecoderCandidate? = null
    private var failedDecoder: String? = null
    private var lastRetryNs = 0L
    private var firstFrame = true
    private val inputs = ArrayDeque<Int>()
    private val timestamps = LongArray(64) { Long.MIN_VALUE }
    private val entered = LongArray(64)
    private var submitted = 0
    private var rendered = 0L
    private var decodeAverageUs = 0L
    private var lastReportNs = 0L

    fun format(value: VideoSpec) {
        accepting = false
        inbox.reset()
        handler.post {
            if (closed.get()) return@post
            spec = value
            failedDecoder = null
            onPicture(value.width, value.height)
            rebuild()
        }
    }

    fun attach(value: Surface) {
        handler.post {
            if (closed.get()) return@post
            surface = value
            rebuild()
        }
    }

    fun resize(width: Int, height: Int) {
        handler.post {
            surfaceWidth = width
            surfaceHeight = height
        }
    }

    fun detach() {
        accepting = false
        handler.post {
            surface = null
            releaseCodec()
        }
    }

    fun packet(bytes: ByteBuffer, size: Int, ptsUs: Long, key: Boolean): Boolean {
        if (!accepting || closed.get()) return true
        val accepted = inbox.offer(bytes, size, ptsUs, key)
        scheduleDrain()
        return accepted
    }

    private fun scheduleDrain() {
        if (drainScheduled.compareAndSet(false, true)) handler.post {
            drainScheduled.set(false)
            codec?.let(::drain)
        }
    }

    private fun rebuild() {
        releaseCodec()
        val spec = spec ?: return
        val output = surface?.takeIf { it.isValid } ?: return
        val candidates = AndroidDecoders.candidates(spec)
        val progress = candidates.sortedBy { it.name == failedDecoder }
        for (candidate in progress) {
            val optional = Build.VERSION.SDK_INT >= 30
            for (mode in configureModes(optional, vendorHint(candidate.name) != null && Build.VERSION.SDK_INT >= 31)) {
                if (configure(candidate, spec, output, mode)) {
                    selected = candidate
                    firstFrame = true
                    accepting = true
                    requestIdr()
                    onMessage("Ожидание ключевого кадра…")
                    return
                }
            }
        }
        onMessage("Не удалось запустить декодер " + spec.format.name)
    }

    private fun configure(candidate: DecoderCandidate, spec: VideoSpec, output: Surface, mode: ConfigureMode): Boolean {
        val decoder = runCatching { MediaCodec.createByCodecName(candidate.name) }.getOrNull() ?: return false
        return try {
            val format = MediaFormat.createVideoFormat(spec.format.mime, spec.width, spec.height)
            if (mode != ConfigureMode.Baseline) {
                format.setInteger(MediaFormat.KEY_PRIORITY, 0)
                if (Build.VERSION.SDK_INT >= 30) format.setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
            }
            if (Build.VERSION.SDK_INT >= 31 && mode == ConfigureMode.Vendor) {
                vendorHint(candidate.name)?.takeIf { it in decoder.supportedVendorParameters }?.let {
                    format.setInteger(it, 1)
                }
            }
            decoder.setCallback(callback, handler)
            decoder.configure(format, output, null, 0)
            decoder.start()
            codec = decoder
            true
        } catch (_: Exception) {
            runCatching { decoder.release() }
            false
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
                val frame = info.flags and (MediaCodec.BUFFER_FLAG_CODEC_CONFIG or MediaCodec.BUFFER_FLAG_END_OF_STREAM) == 0
                decoder.releaseOutputBuffer(index, frame)
                if (frame) {
                    val now = System.nanoTime()
                    val at = timestamps.indexOf(info.presentationTimeUs)
                    if (at >= 0) {
                        val sample = (now - entered[at]).coerceAtLeast(0) / 1000
                        timestamps[at] = Long.MIN_VALUE
                        decodeAverageUs = if (decodeAverageUs == 0L) sample else (decodeAverageUs * 7 + sample) / 8
                    }
                    rendered++
                    if (firstFrame) {
                        firstFrame = false
                        onMessage("")
                    }
                    if (now - lastReportNs >= 500_000_000L) {
                        lastReportNs = now
                        publishMetrics()
                    }
                }
            } catch (_: IllegalStateException) {
                recover()
            }
        }
        override fun onOutputFormatChanged(decoder: MediaCodec, format: MediaFormat) {
            if (decoder !== codec) return
            val width = format.intOr(MediaFormat.KEY_WIDTH, 0)
            val height = format.intOr(MediaFormat.KEY_HEIGHT, 0)
            if (width > 0 && height > 0) {
                val visibleWidth = format.intOr("crop-right", width - 1) - format.intOr("crop-left", 0) + 1
                val visibleHeight = format.intOr("crop-bottom", height - 1) - format.intOr("crop-top", 0) + 1
                onPicture(visibleWidth, visibleHeight)
            }
        }
        override fun onError(decoder: MediaCodec, error: MediaCodec.CodecException) {
            if (decoder === codec) recover()
        }
    }

    private fun drain(decoder: MediaCodec) {
        while (inputs.isNotEmpty()) {
            val packet = inbox.take() ?: break
            try {
                val index = inputs.removeFirst()
                val target = decoder.getInputBuffer(index) ?: throw IllegalStateException("MediaCodec input buffer")
                target.clear()
                if (target.remaining() < packet.size) throw IllegalStateException("Encoded frame too large")
                target.put(packet.buffer)
                val entry = submitted++ and (timestamps.size - 1)
                timestamps[entry] = packet.ptsUs
                entered[entry] = System.nanoTime()
                decoder.queueInputBuffer(index, 0, packet.size, packet.ptsUs,
                    if (packet.key) MediaCodec.BUFFER_FLAG_KEY_FRAME else 0)
            } catch (_: Exception) {
                recover()
                return
            } finally {
                inbox.recycle(packet)
            }
        }
    }

    private fun recover() {
        val now = System.nanoTime()
        if (now - lastRetryNs < 7_000_000_000L) failedDecoder = selected?.name
        lastRetryNs = now
        releaseCodec()
        onMessage("Восстановление изображения…")
        handler.postDelayed({ if (!closed.get() && codec == null) rebuild() }, 180)
    }

    private fun publishMetrics() {
        selected?.let { report(it.name, it.hardware, surfaceWidth, surfaceHeight, rendered, decodeAverageUs) }
    }

    private fun releaseCodec() {
        accepting = false
        inbox.reset()
        inputs.clear()
        timestamps.fill(Long.MIN_VALUE)
        val previous = codec
        codec = null
        if (previous != null) {
            runCatching { previous.stop() }
            runCatching { previous.release() }
        }
    }

    override fun close() {
        if (!closed.compareAndSet(false, true)) return
        accepting = false
        handler.post {
            publishMetrics()
            surface = null
            releaseCodec()
            thread.quitSafely()
        }
    }

    private fun vendorHint(name: String): String? = when {
        name.contains("qti", true) || name.contains("qcom", true) -> "vendor.qti-ext-dec-low-latency.enable"
        name.contains("mtk", true) -> "vendor.mtk-ext-dec-lowlatency.enable"
        name.contains("exynos", true) -> "vendor.sec-dec-low-latency.enable"
        name.contains("amlogic", true) -> "vendor.amlogic.low-latency.enable"
        else -> null
    }
}


private fun MediaFormat.intOr(key: String, fallback: Int): Int = if (containsKey(key)) getInteger(key) else fallback
