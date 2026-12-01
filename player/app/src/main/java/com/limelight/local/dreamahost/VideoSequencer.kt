package com.limelight.local.dreamahost

import java.util.TreeMap

/**
 * Delivers video frames to the decoder in `frameId` order and gates decoding after a loss
 * (spec "丢包、重传与关键帧"): once a frame is abandoned, nothing is delivered until the next keyframe,
 * and a keyframe is requested immediately and then every [keyframeRetryNs] until one is delivered.
 *
 * Holds at most [maxHeld] completed frames waiting for an earlier frame; overflow writes the
 * earliest pending frame off. Frames that never produced a single fragment are detected from later
 * frameIds and abandoned after the same timeout as partial frames. Not thread-safe.
 */
class VideoSequencer(
    private val maxHeld: Int = 8,
    private val keyframeRetryNs: Long = 100 * NS_PER_MS,
    /** While waiting for the very first keyframe, how long to wait before asking for one. */
    private val initialKeyframeGraceNs: Long = 100 * NS_PER_MS,
    private val maxPhantoms: Int = 64,
    val screenIndex: Int = 0,
) {
    private val held = TreeMap<Long, AssembledFrame>()
    private val phantoms = TreeMap<Long, Long>() // frameId never seen -> noticed at
    private val abandoned = java.util.TreeSet<Long>()
    private var highestSeen = 0L
    private var firstFragmentNs = Long.MIN_VALUE

    /** Last frameId handed to the decoder (0 = none yet). */
    var lastDelivered = 0L; private set
    /** True until a keyframe is delivered; set again on every loss. */
    var gated = true; private set
    /** True when keyframe requests should be sent (a loss happened or the first IDR is overdue). */
    var keyframeWanted = false; private set

    var framesAbandoned = 0L; private set
    var framesSkipped = 0L; private set
    var framesDelivered = 0L; private set
    var keyframeRequests = 0L; private set

    private var nextRequestNs = Long.MIN_VALUE
    private var requestId = 0L

    /** FEEDBACK.framesDropped: abandoned plus completed-but-undecodable frames. */
    val framesDropped: Long get() = framesAbandoned + framesSkipped

    /** Called when the first fragment of [frameId] arrives. */
    fun onFrameStarted(frameId: Long, nowNs: Long) {
        if (firstFragmentNs == Long.MIN_VALUE) firstFragmentNs = nowNs
        phantoms.remove(frameId)
        if (frameId <= highestSeen) return
        val from = maxOf(highestSeen, lastDelivered) + 1
        if (frameId - from <= maxPhantoms) {
            for (id in from until frameId) phantoms[id] = nowNs
        } else {
            // A jump larger than we track: everything between is gone.
            phantoms.clear()
            framesAbandoned += frameId - from
            if (gated) keyframeWanted = true else enterGate()
        }
        while (phantoms.size > maxPhantoms) {
            markAbandoned(phantoms.pollFirstEntry().key)
        }
        highestSeen = frameId
    }

    /** A complete frame; returns the frames now deliverable, in order. */
    fun onComplete(frame: AssembledFrame, nowNs: Long): List<AssembledFrame> {
        if (frame.frameId <= lastDelivered) {
            framesSkipped++; return emptyList()
        }
        phantoms.remove(frame.frameId)
        if (gated) {
            if (frame.isKeyframe) {
                val dropped = held.headMap(frame.frameId, false)
                framesSkipped += dropped.size
                dropped.clear()
                abandoned.headSet(frame.frameId, true).clear()
                phantoms.headMap(frame.frameId, true).clear()
                gated = false
                keyframeWanted = false
                return deliverFrom(frame)
            }
            if (lastDelivered == 0L && !keyframeWanted) keyframeWanted = true // missed the opening IDR
            hold(frame)
            return emptyList()
        }
        if (frame.frameId == lastDelivered + 1) return deliverFrom(frame)
        hold(frame)
        return checkHeadOfLine()
    }

    /** A frame the assembler gave up on. */
    fun onAbandoned(frameId: Long) {
        if (frameId <= lastDelivered) return
        markAbandoned(frameId)
    }

    /** Expires phantom frames, keeps the gate state current; returns frames that became deliverable. */
    fun tick(nowNs: Long, abandonAfterNs: Long): List<AssembledFrame> {
        while (phantoms.isNotEmpty()) {
            val first = phantoms.firstEntry()
            if (nowNs - first.value < abandonAfterNs) break
            phantoms.pollFirstEntry()
            markAbandoned(first.key)
        }
        if (gated && lastDelivered == 0L && !keyframeWanted && firstFragmentNs != Long.MIN_VALUE &&
            nowNs - firstFragmentNs >= initialKeyframeGraceNs
        ) keyframeWanted = true
        return if (gated) emptyList() else checkHeadOfLine()
    }

    /** Decoder trouble on the headset: stop delivering and ask for a keyframe. */
    fun forceResync() {
        if (!gated) enterGate() else {
            keyframeWanted = true
            nextRequestNs = Long.MIN_VALUE
        }
    }

    /** Returns a KEYFRAME_REQUEST to send now, or null when none is due. */
    fun keyframeRequestDue(nowNs: Long): KeyframeRequestPayload? {
        if (!keyframeWanted || nowNs < nextRequestNs) return null
        nextRequestNs = nowNs + keyframeRetryNs
        requestId = (requestId + 1) and 0xFFFF_FFFFL
        keyframeRequests++
        return KeyframeRequestPayload(lastDelivered, requestId, screenIndex)
    }

    private fun markAbandoned(frameId: Long) {
        if (frameId <= lastDelivered || abandoned.contains(frameId)) return
        if (held.remove(frameId) != null) framesSkipped++
        abandoned.add(frameId)
        while (abandoned.size > 256) abandoned.pollFirst()
        framesAbandoned++
        if (!gated) {
            val next = lastDelivered + 1
            // Frames before the abandoned one can still decode; gate once the head of line hits it.
            if (frameId == next) enterGate()
        } else if (!keyframeWanted) {
            keyframeWanted = true
        }
    }

    private fun checkHeadOfLine(): List<AssembledFrame> {
        val next = lastDelivered + 1
        if (abandoned.contains(next)) {
            enterGate(); return emptyList()
        }
        held[next]?.let { held.remove(next); return deliverFrom(it) }
        if (held.size > maxHeld) {
            // The head-of-line frame is taking too long; write it off rather than queue.
            phantoms.remove(next)
            markAbandoned(next)
            if (!gated) enterGate()
        }
        return emptyList()
    }

    private fun enterGate() {
        gated = true
        keyframeWanted = true
        nextRequestNs = Long.MIN_VALUE
        framesSkipped += held.size
        held.clear()
    }

    private fun hold(frame: AssembledFrame) {
        held[frame.frameId] = frame
        while (held.size > maxHeld + 1) {
            held.pollFirstEntry(); framesSkipped++
        }
    }

    private fun deliverFrom(first: AssembledFrame): List<AssembledFrame> {
        val out = ArrayList<AssembledFrame>(2)
        out.add(first)
        lastDelivered = first.frameId
        framesDelivered++
        while (true) {
            val next = held.remove(lastDelivered + 1) ?: break
            out.add(next)
            lastDelivered = next.frameId
            framesDelivered++
        }
        if (abandoned.contains(lastDelivered + 1)) enterGate()
        abandoned.headSet(lastDelivered, true).clear()
        return out
    }
}
