package com.limelight.local.dreamahost

import java.util.zip.Inflater

/** One complete Annex B access unit, in decode order. */
class VideoAccessUnit(
    val frameId: Long,
    /** Mac clock (CLOCK_UPTIME_RAW). */
    val captureTimeNs: Long,
    /** [captureTimeNs] in the headset clock, or null before clock sync. */
    val captureLocalNs: Long?,
    val keyframe: Boolean,
    /** frameFlags.bit3: a DEPTH frame with this frameId is coming. */
    val hasDepth: Boolean,
    val hasParameterSets: Boolean,
    val hostDelayUs: Long,
    val data: ByteArray,
    /** Headset clock when the last fragment arrived. */
    val completeNs: Long,
    /** 0 = primary display, 1..2 = extra virtual screens (v1.1). */
    val screenIndex: Int = 0,
)

class AudioPacket(
    val streamSeq: Long,
    val captureTimeNs: Long,
    val captureLocalNs: Long?,
    val samples: Int,
    /** One Opus packet or one raw AAC frame (no ADTS). */
    val data: ByteArray,
    val receivedNs: Long,
)

enum class MediaLinkState {
    /** STREAM_STARTED received, no media datagram yet. */
    WAITING,
    LIVE,
    /** No media for 1 s: show 「正在重新连接…」. */
    STALLED,
    /** No media for 5 s: the session ends. */
    FAILED,
}

/** A one-second snapshot for the overlay and logs. */
data class StreamStats(
    val videoFps: Double = 0.0,
    val depthFps: Double = 0.0,
    val audioPacketsPerSec: Double = 0.0,
    val receiveMbps: Double = 0.0,
    /** Final video fragment loss over the last second, percent. */
    val videoLossPercent: Double = 0.0,
    val nackedFragments: Long = 0,
    val retransmitsReceived: Long = 0,
    val framesAbandoned: Long = 0,
    val framesDropped: Long = 0,
    val keyframeRequests: Long = 0,
    /** Mean capture → last-fragment latency over the last second, ms; null before clock sync. */
    val captureToCompleteMs: Double? = null,
    val depthCaptureToCompleteMs: Double? = null,
    val rttMs: Double? = null,
    val clockOffsetNs: Long? = null,
    val queueDelayUs: Int = 0,
    val droppedDatagrams: Long = 0,
)

/** Where the receiver sends things: datagrams to the Mac, and the control-channel keyframe fallback. */
interface MediaOutput {
    fun sendDatagram(datagram: ByteArray)
    fun sendControlKeyframeRequest(lastGoodFrameId: Long, requestId: Long)
    fun sendControlKeyframeRequestScreen(lastGoodFrameId: Long, requestId: Long, screenIndex: Int) {
        if (screenIndex == 0) sendControlKeyframeRequest(lastGoodFrameId, requestId)
    }
}

interface MediaListener {
    fun onVideoFrame(unit: VideoAccessUnit) {}
    fun onDepthFrame(frame: DepthFrame) {}
    fun onAudioPacket(packet: AudioPacket) {}
    fun onLinkState(state: MediaLinkState) {}
    fun onStats(stats: StreamStats) {}
}

class MediaReceiverConfig(
    val sessionId: Long,
    val mediaKey: ByteArray,
    val depthWidth: Int,
    val depthHeight: Int,
    val maxVideoFrameBytes: Int = 8 * 1024 * 1024,
    val maxVideoFramesInFlight: Int = 12,
    val maxDepthFramesInFlight: Int = 4,
    val nackPolicy: NackPolicy = NackPolicy(),
    val helloIntervalNs: Long = 100 * NS_PER_MS,
    val feedbackIntervalNs: Long = 100 * NS_PER_MS,
    val stallAfterNs: Long = NS_PER_S,
    val failAfterNs: Long = 5 * NS_PER_S,
    /** Media silence after which keyframe requests also go over the control channel. */
    val controlFallbackAfterNs: Long = 250 * NS_PER_MS,
    val statsIntervalNs: Long = NS_PER_S,
    /** Secondary screen indices (1..2) negotiated via STREAM_STARTED (v1.1). */
    val activeExtraScreens: Set<Int> = emptySet(),
) {
    init {
        StreamStartedCheck.depthProblem(depthWidth, depthHeight)?.let { throw IllegalArgumentException(it) }
    }

    /** STREAM_STARTED said 0 × 0: the Mac sends no depth, so any DEPTH frame is discarded. */
    val hasDepth: Boolean get() = depthWidth > 0 && depthHeight > 0
}

/**
 * The headset side of the media channel (spec "媒体通道" .. "心跳、超时与结束"): decrypts, reassembles,
 * orders and gates video, decodes depth, forwards audio, and drives UDP_HELLO, NACK, FEEDBACK,
 * KEYFRAME_REQUEST, UDP_PING and the media timeouts.
 *
 * Single-threaded by design: the session's media thread calls [onDatagram] and [tick] (every few ms)
 * with headset-clock timestamps; listener callbacks run on that thread and must not block.
 * Nothing queues: completed frames go straight to the listener; partial frames are bounded.
 */
class MediaReceiver(
    private val config: MediaReceiverConfig,
    private val output: MediaOutput,
    private val listener: MediaListener,
    private val clock: ClockSync,
    private val log: DreamaLog,
    private val startNs: Long,
) {
    private class SecondaryScreenPipeline(
        val screenIndex: Int,
        val assembler: StreamAssembler,
        val sequencer: VideoSequencer,
    )

    private val opener = MediaOpener(config.mediaKey, config.sessionId, DreamaProtocol.DIRECTION_HOST_TO_HEADSET)
    private val sealer = MediaSealer(config.mediaKey, config.sessionId, DreamaProtocol.DIRECTION_HEADSET_TO_HOST)
    private val video = StreamAssembler(NackPayload.STREAM_VIDEO, config.maxVideoFrameBytes,
        config.maxVideoFramesInFlight, config.nackPolicy, screenIndex = 0)
    private val depth = StreamAssembler(NackPayload.STREAM_DEPTH, maxDepthBytes(config),
        config.maxDepthFramesInFlight, config.nackPolicy, screenIndex = 0)
    private val sequencer = VideoSequencer(screenIndex = 0)
    private val secondaryScreens = LinkedHashMap<Int, SecondaryScreenPipeline>().apply {
        for (idx in config.activeExtraScreens.sorted()) {
            if (idx in 1..DreamaProtocol.MAX_EXTRA_SCREENS_WIRE) {
                put(
                    idx,
                    SecondaryScreenPipeline(
                        screenIndex = idx,
                        assembler = StreamAssembler(
                            NackPayload.STREAM_VIDEO,
                            config.maxVideoFrameBytes,
                            config.maxVideoFramesInFlight,
                            config.nackPolicy,
                            screenIndex = idx,
                        ),
                        sequencer = VideoSequencer(screenIndex = idx),
                    ),
                )
            }
        }
    }
    private val pings = PingSchedule()
    private val inflater = Inflater(true)
    private val owd = OneWayDelayWindow()

    // Monotonic totals retired from secondary screens dropped mid-session.
    private var retiredReceived = 0L
    private var retiredLost = 0L
    private var retiredNacked = 0L
    private var retiredRetransmits = 0L
    private var retiredAbandoned = 0L
    private var retiredDropped = 0L
    private var retiredKeyframeRequests = 0L

    private var firstMediaNs = Long.MIN_VALUE
    private var lastMediaNs = startNs
    private var lastHelloNs = Long.MIN_VALUE
    private var lastFeedbackNs = Long.MIN_VALUE
    private var bytesSinceFeedback = 0L
    private var state = MediaLinkState.WAITING
    private var closed = false

    // Per-stats-window accumulators.
    private var statsWindowStart = startNs
    private var winVideoFrames = 0
    private var winDepthFrames = 0
    private var winAudio = 0
    private var winBytes = 0L
    private var winLatencySumNs = 0L
    private var winLatencyCount = 0
    private var winDepthLatencySumNs = 0L
    private var winDepthLatencyCount = 0
    private var winStartReceived = 0L
    private var winStartLost = 0L
    private var depthDecodeFailures = 0L
    private var lastQueueDelayUs = 0

    var linkState: MediaLinkState
        get() = state
        private set(value) {
            if (state == value) return
            state = value
            listener.onLinkState(value)
        }

    val lastDeliveredFrameId: Long get() = sequencer.lastDelivered
    val videoAssembler: StreamAssembler get() = video
    val depthAssembler: StreamAssembler get() = depth
    val videoSequencer: VideoSequencer get() = sequencer

    fun videoAssemblerFor(screenIndex: Int): StreamAssembler? =
        if (screenIndex == 0) video else secondaryScreens[screenIndex]?.assembler

    fun videoSequencerFor(screenIndex: Int): VideoSequencer? =
        if (screenIndex == 0) sequencer else secondaryScreens[screenIndex]?.sequencer

    fun onDatagram(buf: ByteArray, off: Int, len: Int, nowNs: Long) {
        if (closed) return
        val packet = opener.open(buf, off, len) ?: return
        bytesSinceFeedback += len
        winBytes += len
        if (firstMediaNs == Long.MIN_VALUE) firstMediaNs = nowNs
        lastMediaNs = nowNs
        if (state != MediaLinkState.LIVE) linkState = MediaLinkState.LIVE
        try {
            when (packet.type) {
                MediaType.VIDEO -> onVideoFragment(Fragment.decode(packet.payload), nowNs)
                MediaType.DEPTH -> onDepthFragment(Fragment.decode(packet.payload), nowNs)
                MediaType.AUDIO -> onAudio(AudioPayload.decode(packet.payload), nowNs)
                MediaType.UDP_PONG -> {
                    val p = UdpPingCodec.decodePong(packet.payload)
                    clock.onPong(p.id, p.t0, p.t1, p.t2, nowNs)
                }
                else -> Unit // FEC (reserved), stage-3 types, and anything unknown are skipped.
            }
        } catch (e: ProtocolException) {
            // An authenticated but malformed payload: drop it, keep the stream.
            log.warn("media payload type ${packet.type} dropped: ${e.message}")
        }
    }

    private fun onVideoFragment(f: Fragment, nowNs: Long) {
        if (f.screenIndex == 0) {
            if (f.fragIndex == 0 && !f.isRetransmit) owd.add(nowNs, nowNs - (f.captureTimeNs + f.hostDelayUs * 1000))
            val done = video.onFragment(f, nowNs) { id -> sequencer.onFrameStarted(id, nowNs) } ?: return
            deliver(sequencer.onComplete(done, nowNs))
            return
        }
        val sec = secondaryScreens[f.screenIndex] ?: return
        val done = sec.assembler.onFragment(f, nowNs) { id -> sec.sequencer.onFrameStarted(id, nowNs) } ?: return
        deliver(sec.sequencer.onComplete(done, nowNs))
    }

    private fun onDepthFragment(f: Fragment, nowNs: Long) {
        if (f.screenIndex != 0) return
        if (config.depthWidth == 0 || config.depthHeight == 0) return
        val done = depth.onFragment(f, nowNs) ?: return
        val frame = try {
            if (!config.hasDepth) throw ProtocolException("no depth was negotiated")
            DepthCodec.decode(done.frameId, done.data, done.captureTimeNs, done.hostDelayUs, nowNs, inflater,
                config.depthWidth, config.depthHeight)
        } catch (e: ProtocolException) {
            depthDecodeFailures++
            log.warn("depth frame ${done.frameId} discarded: ${e.message}")
            return
        }
        winDepthFrames++
        clock.hostToLocal(done.captureTimeNs)?.let {
            winDepthLatencySumNs += nowNs - it; winDepthLatencyCount++
        }
        listener.onDepthFrame(frame)
    }

    private fun onAudio(a: AudioPayload, nowNs: Long) {
        winAudio++
        listener.onAudioPacket(AudioPacket(a.streamSeq, a.captureTimeNs, clock.hostToLocal(a.captureTimeNs),
            a.samples, a.data, nowNs))
    }

    private fun deliver(frames: List<AssembledFrame>) {
        for (fr in frames) {
            val local = clock.hostToLocal(fr.captureTimeNs)
            if (fr.screenIndex == 0) {
                winVideoFrames++
                if (local != null) {
                    winLatencySumNs += fr.completeNs - local; winLatencyCount++
                }
            }
            listener.onVideoFrame(VideoAccessUnit(fr.frameId, fr.captureTimeNs, local, fr.isKeyframe,
                fr.expectsDepth, fr.hasParameterSets, fr.hostDelayUs, fr.data, fr.completeNs, fr.screenIndex))
        }
    }

    /** Timers. Call at least every 5 ms. */
    fun tick(nowNs: Long) {
        if (closed) return
        val rtt = clock.typicalRttNs
        val abandonAfter = config.nackPolicy.abandonAfterNs(rtt)

        for (id in video.expire(nowNs, rtt)) sequencer.onAbandoned(id)
        depth.expire(nowNs, rtt)
        deliver(sequencer.tick(nowNs, abandonAfter))

        sendNacks(video, nowNs, rtt)
        sendNacks(depth, nowNs, rtt)

        sequencer.keyframeRequestDue(nowNs)?.let { req ->
            send(MediaType.KEYFRAME_REQUEST, req.encode())
            if (nowNs - lastMediaNs >= config.controlFallbackAfterNs) {
                output.sendControlKeyframeRequest(req.lastGoodFrameId, req.requestId)
            }
        }

        for (sec in secondaryScreens.values) {
            for (id in sec.assembler.expire(nowNs, rtt)) sec.sequencer.onAbandoned(id)
            deliver(sec.sequencer.tick(nowNs, abandonAfter))
            val ranges = sec.assembler.collectNacks(nowNs, rtt)
            if (ranges.isNotEmpty()) {
                send(MediaType.NACK_SCREEN, NackPayload(sec.assembler.stream, ranges, sec.screenIndex).encodeWithScreen())
            }
            sec.sequencer.keyframeRequestDue(nowNs)?.let { req ->
                send(MediaType.KEYFRAME_REQUEST_SCREEN, req.encodeWithScreen())
                if (nowNs - lastMediaNs >= config.controlFallbackAfterNs) {
                    output.sendControlKeyframeRequestScreen(req.lastGoodFrameId, req.requestId, sec.screenIndex)
                }
            }
        }

        if (firstMediaNs == Long.MIN_VALUE &&
            (lastHelloNs == Long.MIN_VALUE || nowNs - lastHelloNs >= config.helloIntervalNs)
        ) {
            lastHelloNs = nowNs
            send(MediaType.UDP_HELLO, UdpHello.encode(config.sessionId))
        }

        if (pings.due(nowNs)) {
            pings.markSent(nowNs)
            val id = clock.newPing(nowNs)
            send(MediaType.UDP_PING, UdpPingCodec.encodePing(id, nowNs))
        }

        if (lastFeedbackNs == Long.MIN_VALUE || nowNs - lastFeedbackNs >= config.feedbackIntervalNs) {
            sendFeedback(nowNs)
        }

        val silence = nowNs - lastMediaNs
        if (silence >= config.failAfterNs) {
            linkState = MediaLinkState.FAILED
        } else if (silence >= config.stallAfterNs && state != MediaLinkState.FAILED) {
            linkState = MediaLinkState.STALLED
        }

        if (nowNs - statsWindowStart >= config.statsIntervalNs) publishStats(nowNs)
    }

    private fun sendNacks(a: StreamAssembler, nowNs: Long, rtt: Long) {
        val ranges = a.collectNacks(nowNs, rtt)
        if (ranges.isNotEmpty()) send(MediaType.NACK, NackPayload(a.stream, ranges).encode())
    }

    private fun totalVideoReceived(): Long {
        var total = video.uniqueReceived + retiredReceived
        for (sec in secondaryScreens.values) total += sec.assembler.uniqueReceived
        return total
    }

    private fun totalVideoLost(): Long {
        var total = video.lost + retiredLost
        for (sec in secondaryScreens.values) total += sec.assembler.lost
        return total
    }

    private fun totalFramesDropped(): Long {
        var total = sequencer.framesDropped + retiredDropped
        for (sec in secondaryScreens.values) total += sec.sequencer.framesDropped
        return total
    }

    private fun totalFramesAbandoned(): Long {
        var total = sequencer.framesAbandoned + retiredAbandoned
        for (sec in secondaryScreens.values) total += sec.sequencer.framesAbandoned
        return total
    }

    private fun totalNackedFragments(): Long {
        var total = video.nackedSeqs + depth.nackedSeqs + retiredNacked
        for (sec in secondaryScreens.values) total += sec.assembler.nackedSeqs
        return total
    }

    private fun totalRetransmitsReceived(): Long {
        var total = video.retransmitsReceived + depth.retransmitsReceived + retiredRetransmits
        for (sec in secondaryScreens.values) total += sec.assembler.retransmitsReceived
        return total
    }

    private fun totalKeyframeRequests(): Long {
        var total = sequencer.keyframeRequests + retiredKeyframeRequests
        for (sec in secondaryScreens.values) total += sec.sequencer.keyframeRequests
        return total
    }

    private fun sendFeedback(nowNs: Long) {
        val elapsed = if (lastFeedbackNs == Long.MIN_VALUE) config.feedbackIntervalNs else nowNs - lastFeedbackNs
        lastFeedbackNs = nowNs
        val kbps = if (elapsed > 0) bytesSinceFeedback * 8 * NS_PER_S / elapsed / 1000 else 0
        bytesSinceFeedback = 0
        lastQueueDelayUs = if (clock.isSynced) owd.queueDelayUs(nowNs) else 0
        val fb = FeedbackPayload(
            highestVideoSeq = video.highestSeq,
            videoReceived = totalVideoReceived(),
            videoLost = totalVideoLost(),
            lastDecodedFrameId = sequencer.lastDelivered,
            framesDropped = totalFramesDropped(),
            queueDelayUs = lastQueueDelayUs,
            receiveKbps = kbps,
        )
        send(MediaType.FEEDBACK, fb.encode())
    }

    private fun send(type: Int, payload: ByteArray) {
        output.sendDatagram(sealer.seal(type, payload))
    }

    private fun publishStats(nowNs: Long) {
        val dt = (nowNs - statsWindowStart).toDouble() / NS_PER_S
        val totalRecv = totalVideoReceived()
        val totalLost = totalVideoLost()
        val recv = totalRecv - winStartReceived
        val lost = totalLost - winStartLost
        val stats = StreamStats(
            videoFps = winVideoFrames / dt,
            depthFps = winDepthFrames / dt,
            audioPacketsPerSec = winAudio / dt,
            receiveMbps = winBytes * 8 / dt / 1e6,
            videoLossPercent = if (recv + lost > 0) lost * 100.0 / (recv + lost) else 0.0,
            nackedFragments = totalNackedFragments(),
            retransmitsReceived = totalRetransmitsReceived(),
            framesAbandoned = totalFramesAbandoned(),
            framesDropped = totalFramesDropped(),
            keyframeRequests = totalKeyframeRequests(),
            captureToCompleteMs = if (winLatencyCount > 0) winLatencySumNs.toDouble() / winLatencyCount / 1e6 else null,
            depthCaptureToCompleteMs = if (winDepthLatencyCount > 0) {
                winDepthLatencySumNs.toDouble() / winDepthLatencyCount / 1e6
            } else null,
            rttMs = if (clock.isSynced) clock.minRttNs / 1e6 else null,
            clockOffsetNs = if (clock.isSynced) clock.offsetNs else null,
            queueDelayUs = lastQueueDelayUs,
            droppedDatagrams = opener.dropCount,
        )
        statsWindowStart = nowNs
        winVideoFrames = 0; winDepthFrames = 0; winAudio = 0; winBytes = 0
        winLatencySumNs = 0; winLatencyCount = 0; winDepthLatencySumNs = 0; winDepthLatencyCount = 0
        winStartReceived = totalRecv; winStartLost = totalLost
        listener.onStats(stats)
    }

    /** Gate video and request a keyframe (decoder error on the headset) for [screenIndex]. */
    fun requestResync(screenIndex: Int = 0) {
        if (screenIndex == 0) sequencer.forceResync()
        else secondaryScreens[screenIndex]?.sequencer?.forceResync()
    }

    /** Stops receiving/retransmitting for a secondary screen that was removed or whose decoder failed. */
    fun dropSecondaryScreen(screenIndex: Int) {
        if (screenIndex <= 0) return
        val sec = secondaryScreens.remove(screenIndex) ?: return
        sec.assembler.abandonAll()
        retiredReceived += sec.assembler.uniqueReceived
        retiredLost += sec.assembler.lost
        retiredNacked += sec.assembler.nackedSeqs
        retiredRetransmits += sec.assembler.retransmitsReceived
        retiredAbandoned += sec.sequencer.framesAbandoned
        retiredDropped += sec.sequencer.framesDropped
        retiredKeyframeRequests += sec.sequencer.keyframeRequests
    }

    fun close() {
        if (closed) return
        closed = true
        inflater.end()
    }

    internal companion object {
        /** Bounded because [MediaReceiverConfig] admits at most [DepthCodec.MAX_SAMPLES] samples (about 17 MB). */
        fun maxDepthBytes(c: MediaReceiverConfig): Int {
            val samples = c.depthWidth.toLong() * c.depthHeight
            // Header + raw samples + DEFLATE's worst-case stored-block overhead.
            return (DepthDataHeader.SIZE + samples + samples / 1000 + 1024).coerceAtMost(Int.MAX_VALUE.toLong()).toInt()
        }
    }
}

/**
 * One-way delay samples (headset receive time − Mac send time, offset-free) for FEEDBACK.queueDelayUs:
 * the mean of the last 100 ms minus the minimum of the last 2 s. The clock offset cancels out of the
 * difference, so samples stay valid when the offset estimate moves. Bounded to [capacity] samples.
 */
internal class OneWayDelayWindow(
    private val recentNs: Long = 100 * NS_PER_MS,
    private val baseNs: Long = 2 * NS_PER_S,
    private val capacity: Int = 512,
) {
    private val times = LongArray(capacity)
    private val values = LongArray(capacity)
    private var head = 0
    private var size = 0

    fun add(nowNs: Long, rawDelayNs: Long) {
        val idx = (head + size) % capacity
        times[idx] = nowNs; values[idx] = rawDelayNs
        if (size < capacity) size++ else head = (head + 1) % capacity
    }

    fun queueDelayUs(nowNs: Long): Int {
        while (size > 0 && nowNs - times[head] > baseNs) {
            head = (head + 1) % capacity; size--
        }
        if (size == 0) return 0
        var min = Long.MAX_VALUE
        for (i in 0 until size) min = minOf(min, values[(head + i) % capacity])
        var recentSum = 0L
        var recentCount = 0
        for (i in 0 until size) {
            val idx = (head + i) % capacity
            if (nowNs - times[idx] <= recentNs) {
                recentSum += values[idx] - min; recentCount++
            }
        }
        if (recentCount == 0) return 0
        val q = recentSum / recentCount / 1000
        return q.coerceIn(0, Int.MAX_VALUE.toLong()).toInt()
    }
}
