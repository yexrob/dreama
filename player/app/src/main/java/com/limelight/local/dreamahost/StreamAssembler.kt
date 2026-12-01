package com.limelight.local.dreamahost

/** A fully reassembled VIDEO or DEPTH frame. */
class AssembledFrame(
    val frameId: Long,
    /** Fragment flags OR-ed over all fragments, minus the retransmit bit. */
    val frameFlags: Int,
    val captureTimeNs: Long,
    val hostDelayUs: Long,
    val data: ByteArray,
    val firstArrivalNs: Long,
    val completeNs: Long,
    val screenIndex: Int = 0,
) {
    val isKeyframe get() = frameFlags and Fragment.FLAG_KEYFRAME != 0
    val expectsDepth get() = frameFlags and Fragment.FLAG_HAS_DEPTH != 0
    val hasParameterSets get() = frameFlags and Fragment.FLAG_PARAMETER_SETS != 0
}

/** Retransmit timing (spec "丢包、重传与关键帧", headset reference behaviour). */
class NackPolicy(
    val firstDelayNs: Long = 3 * NS_PER_MS,
    val firstAfterPackets: Int = 2,
    val minRetryNs: Long = 10 * NS_PER_MS,
    val retryRttFactor: Double = 1.5,
    val maxNacks: Int = 3,
    val minAbandonNs: Long = 50 * NS_PER_MS,
    val abandonRttFactor: Double = 4.5,
) {
    fun retryIntervalNs(rttNs: Long): Long = maxOf(minRetryNs, (rttNs * retryRttFactor).toLong())
    fun abandonAfterNs(rttNs: Long): Long = maxOf(minAbandonNs, (rttNs * abandonRttFactor).toLong())
}

/**
 * Per-stream (video or depth) reassembly with sequence-gap tracking for NACKs. Everything is bounded:
 * at most [maxFramesInFlight] partial frames (the oldest is abandoned when a new one starts), at most
 * [maxTrackedMissing] missing sequence numbers (older gaps are written off as lost), frames up to
 * [maxFrameBytes]. Not thread-safe; driven by the media thread with explicit timestamps.
 *
 * NACK suppression on abandon, and tail-loss detection, assume a frame's fragments occupy consecutive
 * `streamSeq` values (`firstSeq = streamSeq − fragIndex`, valid for retransmits because they keep the
 * original sequence).
 *
 * Tail loss: a sequence gap is normally revealed by a later packet, but the last fragments of a burst have
 * no later packet until the next frame (16 ms of video, 33 ms of depth — a third to two thirds of the 50 ms abandon budget).
 * Because the fragment header gives `fragCount`, the newest frame's missing tail is recorded as a gap once
 * no new packet (any unique fragment, retransmits included) has arrived for `firstDelayNs` (3 ms), and is NACKed like any other gap.
 */
class StreamAssembler(
    val stream: Int,
    private val maxFrameBytes: Int,
    private val maxFramesInFlight: Int,
    private val policy: NackPolicy = NackPolicy(),
    private val maxTrackedMissing: Int = 512,
    val screenIndex: Int = 0,
) {
    private class Partial(
        val frameId: Long,
        val fragCount: Int,
        val frameSize: Int,
        val chunk: Int,
        val firstSeq: Long,
        val captureTimeNs: Long,
        val hostDelayUs: Long,
        val firstArrivalNs: Long,
    ) {
        val buf = ByteArray(frameSize)
        val have = BooleanArray(fragCount)
        var count = 0
        var flags = 0
    }

    private class Missing(val detectedNs: Long, val receivedAtDetection: Long) {
        var nacks = 0
        var lastNackNs = 0L
    }

    private val seen = ReplayWindow(SEEN_WINDOW)
    private val partials = LinkedHashMap<Long, Partial>()
    private val finished = object : LinkedHashMap<Long, Boolean>(64, 0.75f, false) {
        override fun removeEldestEntry(eldest: MutableMap.MutableEntry<Long, Boolean>?) = size > FINISHED_MEMORY
    }
    private val missing = java.util.TreeMap<Long, Missing>()
    private val evicted = ArrayList<Long>()

    var highestSeq = 0L; private set
    /** Highest sequence either received or already recorded as missing (≥ [highestSeq]). */
    private var trackedThrough = 0L
    private var lastArrivalNs = 0L
    var uniqueReceived = 0L; private set
    var lost = 0L; private set
    var duplicates = 0L; private set
    var retransmitsReceived = 0L; private set
    var nackedSeqs = 0L; private set
    var rejected = 0L; private set
    var bytesReceived = 0L; private set

    val missingCount: Int get() = missing.size
    val framesInFlight: Int get() = partials.size

    /**
     * Ingests one fragment. Returns the frame it completed, or null. [onStarted] fires with the frameId when
     * this fragment is the first one seen for a frame (the sequencer uses it to detect wholly lost frames).
     */
    fun onFragment(f: Fragment, nowNs: Long, onStarted: ((Long) -> Unit)? = null): AssembledFrame? {
        val seq = f.streamSeq
        if (seq <= 0) {
            rejected++; return null
        }
        if (!seen.check(seq)) {
            duplicates++; return null
        }
        seen.commit(seq)
        uniqueReceived++
        bytesReceived += f.dataLength
        if (f.isRetransmit) retransmitsReceived++
        trackSequence(seq, nowNs)

        if (finished.containsKey(f.frameId)) return null
        var p = partials[f.frameId]
        if (p == null) {
            if (f.frameSize > maxFrameBytes) {
                rejected++; return null
            }
            if (partials.size >= maxFramesInFlight) {
                val oldest = partials.values.minByOrNull { it.firstArrivalNs }!!
                abandon(oldest)
                evicted.add(oldest.frameId)
            }
            p = Partial(f.frameId, f.fragCount, f.frameSize.toInt(), f.chunkSize.toInt(),
                seq - f.fragIndex, f.captureTimeNs, f.hostDelayUs, nowNs)
            partials[f.frameId] = p
            onStarted?.invoke(f.frameId)
        } else if (p.fragCount != f.fragCount || p.frameSize.toLong() != f.frameSize) {
            rejected++; return null
        }
        if (p.have[f.fragIndex]) return null
        System.arraycopy(f.data, f.dataOffset, p.buf, f.fragIndex * p.chunk, f.dataLength)
        p.have[f.fragIndex] = true
        p.count++
        p.flags = p.flags or (f.frameFlags and Fragment.FLAG_RETRANSMIT.inv())
        if (p.count < p.fragCount) return null
        partials.remove(p.frameId)
        finished[p.frameId] = true
        return AssembledFrame(p.frameId, p.flags, p.captureTimeNs, p.hostDelayUs, p.buf, p.firstArrivalNs, nowNs,
            screenIndex)
    }

    private fun trackSequence(seq: Long, nowNs: Long) {
        lastArrivalNs = nowNs
        if (seq > highestSeq) highestSeq = seq
        if (seq > trackedThrough) {
            // uniqueReceived already counts the packet that revealed the gap; "2 later packets" are beyond it.
            recordMissing(trackedThrough + 1, seq - 1, nowNs)
            trackedThrough = seq
        } else {
            missing.remove(seq)
        }
    }

    private fun recordMissing(fromSeq: Long, toSeq: Long, detectedNs: Long) {
        if (toSeq < fromSeq) return
        var from = fromSeq
        val gap = toSeq - fromSeq + 1
        if (gap > maxTrackedMissing) {
            lost += gap - maxTrackedMissing
            from = toSeq - maxTrackedMissing + 1
        }
        for (s in from..toSeq) missing[s] = Missing(detectedNs, uniqueReceived)
        while (missing.size > maxTrackedMissing) {
            missing.pollFirstEntry(); lost++
        }
    }

    /** Records the newest partial frame's unreceived tail as missing once no new packet of this stream has arrived for 3 ms. */
    private fun detectTailLoss(nowNs: Long) {
        if (partials.isEmpty() || nowNs - lastArrivalNs < policy.firstDelayNs) return
        var end = trackedThrough
        for (p in partials.values) end = maxOf(end, p.firstSeq + p.fragCount - 1)
        if (end <= trackedThrough) return
        // Detected as of the last arrival, so the 3 ms wait has already elapsed and the NACK goes out now.
        recordMissing(trackedThrough + 1, end, lastArrivalNs)
        trackedThrough = end
    }

    /** Sequence ranges due for a NACK now (at most 64, ascending); marks them as requested. */
    fun collectNacks(nowNs: Long, rttNs: Long): List<NackRange> {
        detectTailLoss(nowNs)
        if (missing.isEmpty()) return emptyList()
        val retry = policy.retryIntervalNs(rttNs)
        val due = ArrayList<Long>()
        val it = missing.entries.iterator()
        var ranges = 0
        var prev = -2L
        while (it.hasNext()) {
            val (seq, m) = it.next()
            val isDue = if (m.nacks == 0) {
                nowNs - m.detectedNs >= policy.firstDelayNs ||
                    uniqueReceived - m.receivedAtDetection >= policy.firstAfterPackets
            } else if (m.nacks < policy.maxNacks) {
                nowNs - m.lastNackNs >= retry
            } else {
                if (nowNs - m.lastNackNs >= retry) {
                    it.remove(); lost++
                }
                false
            }
            if (!isDue) continue
            if (seq != prev + 1) {
                if (ranges == NackPayload.MAX_RANGES) continue
                ranges++
            }
            m.nacks++
            m.lastNackNs = nowNs
            due.add(seq)
            prev = seq
        }
        nackedSeqs += due.size
        return toRanges(due)
    }

    /** Abandons partial frames older than `max(50 ms, 4.5 × rtt)`; returns their ids (plus any evicted ones). */
    fun expire(nowNs: Long, rttNs: Long): List<Long> {
        val limit = policy.abandonAfterNs(rttNs)
        var out: MutableList<Long>? = null
        if (evicted.isNotEmpty()) {
            out = ArrayList(evicted); evicted.clear()
        }
        val it = partials.values.iterator()
        while (it.hasNext()) {
            val p = it.next()
            if (nowNs - p.firstArrivalNs < limit) continue
            it.remove()
            writeOff(p)
            if (out == null) out = ArrayList(2)
            out.add(p.frameId)
        }
        return out ?: emptyList()
    }

    /** Drops every partial frame (keyframe gating or teardown), writing off their missing fragments. */
    fun abandonAll(): List<Long> {
        val ids = partials.keys.toList()
        for (p in partials.values.toList()) abandon(p)
        return ids
    }

    private fun abandon(p: Partial) {
        partials.remove(p.frameId)
        writeOff(p)
    }

    private fun writeOff(p: Partial) {
        finished[p.frameId] = true
        val range = missing.subMap(p.firstSeq, true, p.firstSeq + p.fragCount - 1, true)
        lost += range.size
        range.clear()
    }

    companion object {
        private const val SEEN_WINDOW = 8192
        private const val FINISHED_MEMORY = 512

        fun toRanges(sortedSeqs: List<Long>): List<NackRange> {
            if (sortedSeqs.isEmpty()) return emptyList()
            val out = ArrayList<NackRange>()
            var start = sortedSeqs[0]
            var n = 1
            for (i in 1 until sortedSeqs.size) {
                val s = sortedSeqs[i]
                if (s == start + n && n < 0xFFFF) {
                    n++
                } else {
                    out.add(NackRange(start, n)); start = s; n = 1
                }
            }
            out.add(NackRange(start, n))
            return out
        }
    }
}
