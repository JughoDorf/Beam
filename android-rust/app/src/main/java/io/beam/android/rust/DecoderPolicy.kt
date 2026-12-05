package io.beam.android.rust

import java.nio.ByteBuffer
import java.util.ArrayDeque

internal data class DecoderCandidate(
    val name: String,
    val hardware: Boolean,
    val supportsRate: Boolean,
    val lowLatency: Boolean,
)

internal fun rankDecoders(candidates: List<DecoderCandidate>): List<DecoderCandidate> =
    candidates.sortedWith(
        compareByDescending<DecoderCandidate> { it.hardware }
            .thenByDescending { it.supportsRate }
            .thenByDescending { it.lowLatency },
    )

internal enum class ConfigureMode { Vendor, LowLatency, Baseline }

internal fun configureModes(lowLatency: Boolean, vendor: Boolean): List<ConfigureMode> = buildList {
    if (vendor) add(ConfigureMode.Vendor)
    if (lowLatency || vendor) add(ConfigureMode.LowLatency)
    add(ConfigureMode.Baseline)
}

internal class EncodedInbox(
    private val depth: Int,
    private val maxBytes: Int,
    private val needsKey: Boolean,
) {
    internal class Packet(var buffer: ByteBuffer) {
        var size = 0
        var ptsUs = 0L
        var key = false
    }

    private val ready = ArrayDeque<Packet>()
    private val free = ArrayDeque<Packet>()
    private var gate = needsKey
    private var allocated = 0

    @Synchronized fun reset() {
        while (ready.isNotEmpty()) free.addLast(ready.removeFirst())
        gate = needsKey
    }

    @Synchronized fun offer(source: ByteBuffer, size: Int, ptsUs: Long, key: Boolean): Boolean {
        if (size <= 0 || size > maxBytes || size > source.capacity()) {
            if (needsKey) reset()
            return false
        }
        if (gate && !key) return true
        if (ready.size == depth) {
            if (needsKey) {
                reset()
                if (!key) return false
            } else {
                free.addLast(ready.removeFirst())
            }
        }
        val slot = free.pollFirst() ?: if (allocated < depth + 1) {
            allocated++
            Packet(ByteBuffer.allocateDirect(size))
        } else {
            if (needsKey) reset()
            return false
        }
        if (slot.buffer.capacity() < size) {
            val capacity = Integer.highestOneBit((size - 1).coerceAtLeast(1)) * 2
            slot.buffer = ByteBuffer.allocateDirect(capacity.coerceAtMost(maxBytes))
        }
        source.clear()
        source.limit(size)
        slot.buffer.clear()
        slot.buffer.put(source)
        slot.buffer.flip()
        slot.size = size
        slot.ptsUs = ptsUs
        slot.key = key
        ready.addLast(slot)
        gate = false
        return true
    }

    @Synchronized fun take(): Packet? = ready.pollFirst()

    @Synchronized fun recycle(packet: Packet) {
        free.addLast(packet)
    }
}

