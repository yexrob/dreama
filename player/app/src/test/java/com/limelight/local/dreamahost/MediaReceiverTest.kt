package com.limelight.local.dreamahost

import com.limelight.local.dreamahost.DreamaTestSupport.SeqCounter
import com.limelight.local.dreamahost.DreamaTestSupport.fragment
import com.limelight.local.dreamahost.DreamaTestSupport.frameBytes
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** Receiver behaviour with injected time (spec "丢包、重传与关键帧", "心跳、超时与结束", "时钟同步"). */
class MediaReceiverTest {

    /** Feeds a [MediaReceiver] as the Mac would and records everything it sends back. */
    class Harness(
        depthW: Int = 8,
        depthH: Int = 4,
        val startNs: Long = 1_000_000_000L,
        activeExtraScreens: Set<Int> = emptySet(),
    ) {
        val key = ByteArray(32) { (it + 1).toByte() }
        val sid = 0x0A0B0C0DL
        var now = startNs
        val macSealer = MediaSealer(key, sid, DreamaProtocol.DIRECTION_HOST_TO_HEADSET)
        private val macOpener = MediaOpener(key, sid, DreamaProtocol.DIRECTION_HEADSET_TO_HOST)
        val sent = ArrayList<Pair<Long, MediaPacket>>()
        val controlKeyframes = ArrayList<Pair<Long, Long>>()
        val controlScreenKeyframes = ArrayList<Triple<Long, Long, Int>>()
        val video = ArrayList<VideoAccessUnit>()
        val depth = ArrayList<DepthFrame>()
        val audio = ArrayList<AudioPacket>()
        val states = ArrayList<MediaLinkState>()
        val stats = ArrayList<StreamStats>()
        val clock = ClockSync()
        val videoSeq = SeqCounter()
        val depthSeq = SeqCounter()

        val rx = MediaReceiver(
            MediaReceiverConfig(sid, key, depthW, depthH, activeExtraScreens = activeExtraScreens),
            object : MediaOutput {
                override fun sendDatagram(datagram: ByteArray) {
                    assertTrue(datagram.size <= 1400)
                    val p = macOpener.open(datagram, 0, datagram.size)
                    assertNotNull("headset datagram must authenticate as direction 2", p)
                    sent.add(now to p!!)
                }
                override fun sendControlKeyframeRequest(lastGoodFrameId: Long, requestId: Long) {
                    controlKeyframes.add(lastGoodFrameId to requestId)
                }
                override fun sendControlKeyframeRequestScreen(lastGoodFrameId: Long, requestId: Long, screenIndex: Int) {
                    controlScreenKeyframes.add(Triple(lastGoodFrameId, requestId, screenIndex))
                }
            },
            object : MediaListener {
                override fun onVideoFrame(unit: VideoAccessUnit) { video.add(unit) }
                override fun onDepthFrame(frame: DepthFrame) { depth.add(frame) }
                override fun onAudioPacket(packet: AudioPacket) { audio.add(packet) }
                override fun onLinkState(state: MediaLinkState) { states.add(state) }
                override fun onStats(stats: StreamStats) { this@Harness.stats.add(stats) }
            },
            clock, DreamaLog.NONE, startNs,
        )

        fun deliver(type: Int, payload: ByteArray) {
            val d = macSealer.seal(type, payload)
            rx.onDatagram(d, 0, d.size, now)
        }

        fun send(f: Fragment, type: Int = MediaType.VIDEO) = deliver(type, f.encode())

        fun videoFrame(frameId: Long, size: Int, key: Boolean = false, flags: Int = 0, captureNs: Long = now + 5_000_000_000L,
                       maxChunk: Int = 1000): List<Fragment> =
            fragment(videoSeq, frameId, frameBytes(frameId, size),
                flags or (if (key) Fragment.FLAG_KEYFRAME or Fragment.FLAG_PARAMETER_SETS else 0), captureNs,
                maxChunk = maxChunk)

        /** Advances time in 1 ms steps, ticking each step. */
        fun advance(ms: Int) {
            repeat(ms) {
                now += NS_PER_MS
                rx.tick(now)
            }
        }

        fun tick() = rx.tick(now)

        fun sentOf(type: Int) = sent.filter { it.second.type == type }
        fun nacks() = sentOf(MediaType.NACK).map { NackPayload.decode(it.second.payload) }
        fun keyframeRequests() = sentOf(MediaType.KEYFRAME_REQUEST).map { KeyframeRequestPayload.decode(it.second.payload) }
        fun feedbacks() = sentOf(MediaType.FEEDBACK).map { FeedbackPayload.decode(it.second.payload) }
        fun nackedSeqs(): List<Long> = nacks().flatMap { n -> n.ranges.flatMap { r -> (r.firstSeq until r.firstSeq + r.n).toList() } }
    }

    @Test
    fun reassemblesReorderedAndDuplicatedFragmentsInOrder() {
        val h = Harness()
        val f1 = h.videoFrame(1, 4500, key = true)
        val f2 = h.videoFrame(2, 2500)
        assertEquals(5, f1.size)
        for (f in f1.reversed()) h.send(f)
        h.send(f1[2]) // duplicate
        h.send(f2[1]); h.send(f2[1]); h.send(f2[0]); h.send(f2[2])
        h.tick()

        assertEquals(listOf(1L, 2L), h.video.map { it.frameId })
        assertArrayEquals(frameBytes(1, 4500), h.video[0].data)
        assertArrayEquals(frameBytes(2, 2500), h.video[1].data)
        assertTrue(h.video[0].keyframe)
        assertTrue(h.video[0].hasParameterSets)
        assertFalse(h.video[1].keyframe)
        assertEquals(8L, h.rx.videoAssembler.uniqueReceived)
        assertEquals(2L, h.rx.videoAssembler.duplicates)
        assertEquals(0L, h.rx.videoAssembler.lost)
        // Reordering inside one frame produced gaps that healed before any NACK was due... except the
        // reversed delivery reported 4 "later" packets for seq 1..4, so NACKs may be sent; none may be
        // sent for sequences that already arrived afterwards.
        h.advance(50)
        assertTrue(h.nacks().isEmpty() || h.nackedSeqs().all { it in 1L..4L })
        assertEquals(0L, h.rx.videoAssembler.lost)
    }

    @Test
    fun nackWaitsThreeMillisecondsOrTwoLaterPackets() {
        // Packet-count trigger.
        run {
            val h = Harness()
            val frags = h.videoFrame(1, 9000, key = true)
            h.send(frags[0]); h.send(frags[1]); h.send(frags[3]) // seq 3 missing
            h.tick()
            assertTrue(h.nacks().isEmpty())
            h.send(frags[4]); h.tick()
            assertTrue("one later packet is not enough", h.nacks().isEmpty())
            h.send(frags[5]); h.tick()
            assertEquals(listOf(3L), h.nackedSeqs())
            assertEquals(NackPayload.STREAM_VIDEO, h.nacks().single().stream)
        }
        // Time trigger.
        run {
            val h = Harness()
            val frags = h.videoFrame(1, 9000, key = true)
            h.send(frags[0]); h.send(frags[2]) // seq 2 missing, and the tail 4..9 never comes
            h.advance(2)
            assertTrue(h.nacks().isEmpty())
            h.advance(1)
            assertEquals(listOf(2L) + (4L..9L), h.nackedSeqs())
            assertEquals(1, h.nacks().size)
        }
    }

    @Test
    fun lostTailFragmentsAreNackedWithoutWaitingForTheNextFrame() {
        val h = Harness()
        val frags = h.videoFrame(1, 5000, key = true) // 5 fragments, seq 1..5
        for (f in frags.dropLast(2)) h.send(f)
        h.advance(2)
        assertTrue(h.nacks().isEmpty())
        h.advance(1)
        assertEquals(listOf(4L, 5L), h.nackedSeqs())
        h.send(frags[3]); h.send(frags[4])
        assertEquals(1, h.video.size)
        // The next frame does not re-report the recovered tail.
        h.videoFrame(2, 2000).forEach { h.send(it) }
        h.advance(50)
        assertEquals(listOf(4L, 5L), h.nackedSeqs())
        assertEquals(0L, h.rx.videoAssembler.lost)
        assertEquals(7L, h.rx.videoAssembler.highestSeq)
    }

    @Test
    fun nackRetriesAtMaxTenMsOrOneAndAHalfRttThenGivesUp() {
        val h = Harness()
        val frags = h.videoFrame(1, 9000, key = true) // 9 fragments of 1000
        for (f in frags) if (f.fragIndex != 1) h.send(f) // seq 2 missing; 7 later packets already here
        h.advance(1)
        val firstAt = h.sentOf(MediaType.NACK).single().first
        assertEquals("2 later packets: no 3 ms wait", h.startNs + NS_PER_MS, firstAt)
        h.advance(9)
        assertEquals(1, h.nacks().size)
        h.advance(1) // 10 ms after the first
        assertEquals(2, h.nacks().size)
        assertEquals(firstAt + 10 * NS_PER_MS, h.sentOf(MediaType.NACK)[1].first)
        h.advance(10)
        assertEquals(3, h.nacks().size)
        h.advance(30)
        assertEquals("at most 3 NACKs per hole", 3, h.nacks().size)
        assertTrue(h.nackedSeqs().all { it == 2L })

        // With rtt 20 ms the retry interval is 30 ms.
        val h2 = Harness()
        val t0 = h2.now
        val id = h2.clock.newPing(t0)
        h2.clock.onPong(id, t0, 100, 100, t0 + 20 * NS_PER_MS)
        val fr = h2.videoFrame(1, 9000, key = true)
        for (f in fr) if (f.fragIndex != 1) h2.send(f)
        h2.advance(1)
        val n1 = h2.sentOf(MediaType.NACK).filter { NackPayload.decode(it.second.payload).ranges.any { r -> r.firstSeq == 2L } }
        assertEquals(1, n1.size)
        h2.advance(29)
        assertEquals(1, h2.nacks().count { n -> n.ranges.any { it.firstSeq == 2L } })
        h2.advance(1)
        assertEquals(2, h2.nacks().count { n -> n.ranges.any { it.firstSeq == 2L } })
    }

    @Test
    fun retransmissionCompletesFrameAndStopsNacks() {
        val h = Harness()
        val frags = h.videoFrame(1, 5000, key = true)
        for (f in frags) if (f.fragIndex != 2) h.send(f)
        h.advance(3)
        assertEquals(listOf(3L), h.nackedSeqs())
        val r = frags[2]
        h.send(Fragment(r.streamSeq, r.frameId, r.fragIndex, r.fragCount, r.frameFlags or Fragment.FLAG_RETRANSMIT,
            r.captureTimeNs, r.hostDelayUs, r.frameSize, r.data, r.dataOffset, r.dataLength))
        assertEquals(1, h.video.size)
        assertArrayEquals(frameBytes(1, 5000), h.video[0].data)
        h.advance(50)
        assertEquals(1, h.nacks().size)
        assertEquals(1L, h.rx.videoAssembler.retransmitsReceived)
        assertEquals(0L, h.rx.videoAssembler.lost)
    }

    @Test
    fun abandonedFrameGatesUntilKeyframeAndRequestsEvery100ms() {
        val h = Harness()
        h.videoFrame(1, 3000, key = true).forEach { h.send(it) }
        assertEquals(1, h.video.size)
        val f2 = h.videoFrame(2, 3000)
        h.send(f2[0]); h.send(f2[2]) // fragment 1 lost for good
        h.videoFrame(3, 2000).forEach { h.send(it) }
        assertEquals("frame 3 waits for frame 2", 1, h.video.size)

        h.advance(49)
        assertTrue(h.keyframeRequests().isEmpty())
        h.advance(1) // 50 ms after frame 2 started: abandoned
        assertEquals(1L, h.rx.videoSequencer.framesAbandoned)
        assertTrue(h.rx.videoSequencer.gated)
        val reqs = h.keyframeRequests()
        assertEquals(1, reqs.size)
        assertEquals(1L, reqs[0].lastGoodFrameId)
        assertEquals(1, h.video.size)

        h.videoFrame(4, 2000).forEach { h.send(it) }
        h.advance(99)
        assertEquals(1, h.keyframeRequests().size)
        h.advance(1)
        assertEquals(2, h.keyframeRequests().size)
        assertEquals(2L, h.keyframeRequests()[1].requestId - h.keyframeRequests()[0].requestId + 1)
        assertEquals("non-keyframes are not decoded while gated", 1, h.video.size)
        assertTrue("media is flowing, so no control fallback", h.controlKeyframes.isEmpty())

        h.videoFrame(5, 3000, key = true).forEach { h.send(it) }
        h.videoFrame(6, 1000).forEach { h.send(it) }
        assertEquals(listOf(1L, 5L, 6L), h.video.map { it.frameId })
        assertFalse(h.rx.videoSequencer.gated)
        h.advance(300)
        assertEquals("requests stop once a keyframe is delivered", 2, h.keyframeRequests().size)

        val fb = h.feedbacks().last()
        assertEquals(6L, fb.lastDecodedFrameId)
        assertEquals("abandoned 2 + skipped 3 and 4", 3L, fb.framesDropped)
        assertEquals(1L, fb.videoLost)
        assertEquals(h.rx.videoAssembler.highestSeq, fb.highestVideoSeq)
    }

    @Test
    fun keyframeRequestFallsBackToControlWhenMediaIsSilent() {
        val h = Harness()
        h.videoFrame(1, 3000, key = true).forEach { h.send(it) }
        val f2 = h.videoFrame(2, 3000)
        h.send(f2[0])
        h.advance(50)
        assertEquals(1, h.keyframeRequests().size)
        assertTrue(h.controlKeyframes.isEmpty())
        h.advance(300)
        assertTrue(h.keyframeRequests().size >= 3)
        assertTrue("silent media → REQUEST_KEYFRAME on the control channel", h.controlKeyframes.isNotEmpty())
        assertEquals(1L, h.controlKeyframes[0].first)
    }

    @Test
    fun wholeFrameLossIsDetectedFromLaterFrames() {
        val h = Harness()
        h.videoFrame(1, 1000, key = true).forEach { h.send(it) }
        h.videoFrame(2, 1000) // generated (consumes its sequence) but never sent
        h.videoFrame(3, 1000).forEach { h.send(it) }
        assertEquals(1, h.video.size)
        h.advance(50)
        assertTrue(h.rx.videoSequencer.gated)
        assertEquals(1, h.keyframeRequests().size)
        h.videoFrame(4, 1000, key = true).forEach { h.send(it) }
        assertEquals(listOf(1L, 4L), h.video.map { it.frameId })
    }

    @Test
    fun missedOpeningKeyframeIsRequested() {
        val h = Harness()
        h.videoFrame(2, 1000).forEach { h.send(it) }
        h.tick()
        assertTrue(h.video.isEmpty())
        assertEquals(1, h.keyframeRequests().size)
        assertEquals(0L, h.keyframeRequests()[0].lastGoodFrameId)
        h.videoFrame(3, 1000, key = true).forEach { h.send(it) }
        assertEquals(listOf(3L), h.video.map { it.frameId })
    }

    @Test
    fun resyncRequestGatesAndAsksForKeyframe() {
        val h = Harness()
        h.videoFrame(1, 1000, key = true).forEach { h.send(it) }
        h.rx.requestResync()
        h.tick()
        assertEquals(1, h.keyframeRequests().size)
        h.videoFrame(2, 1000).forEach { h.send(it) }
        assertEquals(1, h.video.size)
        h.videoFrame(3, 1000, key = true).forEach { h.send(it) }
        assertEquals(listOf(1L, 3L), h.video.map { it.frameId })
    }

    @Test
    fun partialFramesAreBounded() {
        val h = Harness()
        h.videoFrame(1, 1000, key = true).forEach { h.send(it) }
        for (id in 2L..40L) h.send(h.videoFrame(id, 3000)[0]) // never complete
        assertTrue(h.rx.videoAssembler.framesInFlight <= 12)
        h.tick()
        assertTrue(h.rx.videoSequencer.gated)
        // Frames bigger than the cap are refused outright.
        val huge = Fragment(h.videoSeq.next(), 99, 0, 7000, 0, 0, 0, 7000L * 1336, ByteArray(1336), 0, 1336)
        h.send(huge)
        assertTrue(h.rx.videoAssembler.rejected >= 1)
    }

    @Test
    fun udpHelloEvery100msUntilFirstMediaPacket() {
        val h = Harness()
        h.tick()
        h.advance(350)
        val hellos = h.sentOf(MediaType.UDP_HELLO)
        assertEquals(4, hellos.size)
        assertEquals(h.sid, UdpHello.decode(hellos[0].second.payload))
        assertEquals(listOf(0L, 100L, 200L, 300L), hellos.map { (it.first - h.startNs) / NS_PER_MS })
        h.deliver(MediaType.AUDIO, AudioPayload(1, 0, 480, byteArrayOf(1)).encode())
        h.advance(500)
        assertEquals(4, h.sentOf(MediaType.UDP_HELLO).size)
        assertEquals(1, h.audio.size)
    }

    @Test
    fun feedbackEvery100msWithCounters() {
        val h = Harness()
        h.tick()
        h.videoFrame(1, 3000, key = true).forEach { h.send(it) }
        h.advance(100)
        val fbs = h.feedbacks()
        assertEquals(2, fbs.size)
        val fb = fbs[1]
        assertEquals(3L, fb.highestVideoSeq)
        assertEquals(3L, fb.videoReceived)
        assertEquals(0L, fb.videoLost)
        assertEquals(1L, fb.lastDecodedFrameId)
        assertEquals(0L, fb.framesDropped)
        assertEquals("no clock sync yet", 0, fb.queueDelayUs)
        // 3 datagrams of (16 + 32 + 1000 + 16) bytes in 100 ms.
        assertEquals(3L * 1064 * 8 / 100, fb.receiveKbps)
        val gaps = h.sentOf(MediaType.FEEDBACK).zipWithNext { a, b -> b.first - a.first }
        assertTrue(gaps.all { it == 100 * NS_PER_MS })
    }

    @Test
    fun queueDelayFollowsOneWayDelayAboveTheTwoSecondMinimum() {
        val h = Harness()
        val offset = 5_000_000_000L
        // Sync the clock (rtt 0.2 ms).
        val id = h.clock.newPing(h.now)
        h.clock.onPong(id, h.now, h.now + offset + 100_000, h.now + offset + 100_000, h.now + 200_000)
        assertTrue(h.clock.isSynced)
        var frame = 1L
        // 1 s of frames with 4 ms one-way delay.
        repeat(60) {
            val capture = h.now + offset - 4 * NS_PER_MS
            h.videoFrame(frame, 500, key = frame == 1L, captureNs = capture).forEach { h.send(it) }
            frame++
            h.advance(16)
        }
        assertTrue(h.feedbacks().last().queueDelayUs < 1000)
        // Then 200 ms with 24 ms one-way delay: ~20 ms of queueing.
        repeat(12) {
            val capture = h.now + offset - 24 * NS_PER_MS
            h.videoFrame(frame, 500, captureNs = capture).forEach { h.send(it) }
            frame++
            h.advance(16)
        }
        val q = h.feedbacks().last().queueDelayUs
        assertTrue("queueDelayUs=$q", q in 18_000..21_000)
        // Latency capture → complete uses the offset.
        val last = h.video.last()
        assertEquals(last.captureTimeNs - h.clock.offsetNs, last.captureLocalNs)
    }

    @Test
    fun udpPingCadenceAndClockOffset() {
        val h = Harness()
        val offset = 123_456_789_000L
        h.tick()
        h.advance(2500)
        val pings = h.sentOf(MediaType.UDP_PING)
        val times = pings.map { (it.first - h.startNs) / NS_PER_MS }
        assertEquals(listOf(0L, 100, 200, 300, 400, 500, 600, 700, 800, 900, 1900), times.take(11))
        assertEquals(11, pings.size) // the next one, at 2900 ms, is beyond the window

        // Answer three of them with different rtts; the lowest-rtt sample wins.
        val rtts = listOf(6L, 2L, 9L)
        for ((i, rtt) in rtts.withIndex()) {
            val p = UdpPingCodec.decodePing(pings[i].second.payload)
            h.now = p.t0 + rtt * NS_PER_MS
            val t1 = p.t0 + offset + (rtt / 2) * NS_PER_MS
            h.deliver(MediaType.UDP_PONG, UdpPingCodec.encodePong(p.id, p.t0, t1, t1))
        }
        assertEquals(2 * NS_PER_MS, h.clock.minRttNs)
        assertEquals(offset, h.clock.offsetNs) // symmetric 1 ms each way
        // A PONG for an unknown id is ignored.
        h.deliver(MediaType.UDP_PONG, UdpPingCodec.encodePong(999, 1, 2, 3))
        assertEquals(2 * NS_PER_MS, h.clock.minRttNs)
    }

    @Test
    fun clockSyncKeepsLowestRttOfLastSixteen() {
        val c = ClockSync()
        fun sample(rttMs: Long, offsetMs: Long) {
            val t0 = 1_000_000_000L
            val id = c.newPing(t0)
            val t1 = t0 + offsetMs * NS_PER_MS + rttMs * NS_PER_MS / 2
            assertTrue(c.onPong(id, t0, t1, t1, t0 + rttMs * NS_PER_MS))
        }
        sample(1, 100)
        for (i in 0 until 15) sample(5, 200)
        assertEquals(100 * NS_PER_MS, c.offsetNs)
        sample(5, 200) // pushes the 1 ms sample out of the 16-sample window
        assertEquals(200 * NS_PER_MS, c.offsetNs)
        assertEquals(5 * NS_PER_MS, c.typicalRttNs)
        assertNull(ClockSync.compute(10, 5, 4, 20)) // t2 < t1
        assertNull(ClockSync.compute(10, 0, 100, 20)) // negative rtt
        val id = c.newPing(5)
        assertFalse("t0 mismatch", c.onPong(id, 6, 7, 7, 8))
    }

    @Test
    fun linkStateStallsAfterOneSecondAndFailsAfterFive() {
        val h = Harness()
        h.tick()
        h.deliver(MediaType.AUDIO, AudioPayload(1, 0, 480, byteArrayOf(1)).encode())
        assertEquals(listOf(MediaLinkState.LIVE), h.states)
        h.advance(999)
        assertEquals(MediaLinkState.LIVE, h.rx.linkState)
        h.advance(1)
        assertEquals(MediaLinkState.STALLED, h.rx.linkState)
        h.deliver(MediaType.AUDIO, AudioPayload(2, 0, 480, byteArrayOf(1)).encode())
        assertEquals(MediaLinkState.LIVE, h.rx.linkState)
        h.advance(4999)
        assertEquals(MediaLinkState.STALLED, h.rx.linkState)
        h.advance(1)
        assertEquals(MediaLinkState.FAILED, h.rx.linkState)
        assertEquals(listOf(MediaLinkState.LIVE, MediaLinkState.STALLED, MediaLinkState.LIVE,
            MediaLinkState.STALLED, MediaLinkState.FAILED), h.states)
    }

    @Test
    fun neverReceivingMediaFailsAfterFiveSeconds() {
        val h = Harness()
        h.advance(1000)
        assertEquals(MediaLinkState.STALLED, h.rx.linkState)
        h.advance(4000)
        assertEquals(MediaLinkState.FAILED, h.rx.linkState)
    }

    @Test
    fun depthFramesAreDecodedAndBadOnesDropped() {
        val h = Harness(depthW = 64, depthH = 36)
        val q = DreamaTestSupport.depthSamples(7, 64, 36)
        val data = DreamaTestSupport.encodeDepth(64, 36, q, -1f, 3f, modelMs10 = 150)
        for (f in fragment(h.depthSeq, 7, data, 0, 42, hostDelayUs = 20_000, maxChunk = 200)) h.send(f, MediaType.DEPTH)
        assertEquals(1, h.depth.size)
        val d = h.depth[0]
        assertEquals(7L, d.frameId)
        assertArrayEquals(q, d.q)
        assertEquals(-1f, d.lo)
        assertEquals(3f, d.hi)
        assertEquals(42L, d.captureTimeNs)
        assertEquals(20_000L, d.hostDelayUs)

        val bad = DreamaTestSupport.encodeDepth(64, 36, q, 0f, 1f).also { it[3] = 30 }
        for (f in fragment(h.depthSeq, 8, bad, 0, 0)) h.send(f, MediaType.DEPTH)
        assertEquals(1, h.depth.size)

        // Depth fragments are NACKed too, on the depth stream.
        val rawData = DreamaTestSupport.encodeDepth(64, 36, q, -1f, 3f, codec = 0)
        val more = fragment(h.depthSeq, 9, rawData, 0, 0, maxChunk = 200)
        assertTrue(more.size > 3)
        for (f in more) if (f.fragIndex != 1) h.send(f, MediaType.DEPTH)
        h.advance(3)
        assertTrue(h.nacks().any { it.stream == NackPayload.STREAM_DEPTH })
        h.advance(60)
        assertEquals(1, h.depth.size)
        assertTrue(h.rx.videoSequencer.framesAbandoned == 0L)
    }

    @Test
    fun depthOfAnotherSizeThanNegotiatedIsDropped() {
        val h = Harness(depthW = 64, depthH = 36)
        // Well-formed and self-consistent, but 32 x 18 where STREAM_STARTED said 64 x 36.
        val small = DreamaTestSupport.encodeDepth(32, 18, DreamaTestSupport.depthSamples(1, 32, 18), 0f, 1f)
        for (f in fragment(h.depthSeq, 1, small, 0, 0)) h.send(f, MediaType.DEPTH)
        assertTrue(h.depth.isEmpty())
        val right = DreamaTestSupport.encodeDepth(64, 36, DreamaTestSupport.depthSamples(2, 64, 36), 0f, 1f)
        for (f in fragment(h.depthSeq, 2, right, 0, 0, maxChunk = 400)) h.send(f, MediaType.DEPTH)
        assertEquals(listOf(2L), h.depth.map { it.frameId })

        // No depth negotiated (0 x 0): any DEPTH frame is discarded.
        val none = Harness(depthW = 0, depthH = 0)
        val tiny = DreamaTestSupport.encodeDepth(8, 4, DreamaTestSupport.depthSamples(3, 8, 4), 0f, 1f)
        for (f in fragment(none.depthSeq, 3, tiny, 0, 0)) none.send(f, MediaType.DEPTH)
        assertTrue(none.depth.isEmpty())
    }

    @Test
    fun audioPacketsAreForwardedWithLocalTime() {
        val h = Harness()
        val id = h.clock.newPing(h.now)
        h.clock.onPong(id, h.now, h.now + 1000, h.now + 1000, h.now)
        h.deliver(MediaType.AUDIO, AudioPayload(3, 5_000_000L, 480, byteArrayOf(9, 8)).encode())
        val a = h.audio.single()
        assertEquals(3L, a.streamSeq)
        assertEquals(480, a.samples)
        assertArrayEquals(byteArrayOf(9, 8), a.data)
        assertEquals(5_000_000L - h.clock.offsetNs, a.captureLocalNs)
        // Unknown and reserved media types are skipped.
        h.deliver(0x31, ByteArray(10))
        h.deliver(MediaType.FEC, ByteArray(10))
        assertEquals(1, h.audio.size)
    }

    @Test
    fun statsSummariseTheLastSecond() {
        val h = Harness()
        for (i in 1..60) {
            h.videoFrame(i.toLong(), 1000, key = i == 1).forEach { h.send(it) }
            h.advance(16)
        }
        h.advance(100)
        val s = h.stats.first()
        assertTrue("fps=${s.videoFps}", s.videoFps in 55.0..65.0)
        assertEquals(0.0, s.videoLossPercent, 0.0)
        assertNull(s.captureToCompleteMs)
        assertTrue(s.receiveMbps > 0)
    }

    @Test
    fun abandonBudgetIsMax50msOr4_5Rtt() {
        val p = NackPolicy()
        assertEquals(50 * NS_PER_MS, p.abandonAfterNs(0))
        assertEquals(50 * NS_PER_MS, p.abandonAfterNs(11 * NS_PER_MS)) // 49.5 ms < 50 ms
        assertEquals(90 * NS_PER_MS, p.abandonAfterNs(20 * NS_PER_MS))
        // The budget covers the 3rd NACK (first at 3 ms, then every max(10 ms, 1.5 rtt)) plus one rtt.
        for (rttMs in listOf(1L, 6L, 10L, 20L, 40L)) {
            val rtt = rttMs * NS_PER_MS
            val thirdNackRepairs = p.firstDelayNs + 2 * p.retryIntervalNs(rtt) + rtt
            assertTrue("rtt $rttMs ms", thirdNackRepairs <= p.abandonAfterNs(rtt))
        }
    }

    @Test
    fun multiScreenRoutingNackScreenKeyframeAndDropBeyondThreeScreens() {
        // 5 screens total (primary 0 + secondaries 1..4)
        val h = Harness(depthW = 0, depthH = 0, activeExtraScreens = setOf(1, 2, 3, 4))
        val seqs = (0..4).associateWith { SeqCounter() }

        for (screen in 0..4) {
            val frags = fragment(
                seqs.getValue(screen), 1L, frameBytes(100L + screen, 2500),
                Fragment.FLAG_KEYFRAME or Fragment.FLAG_PARAMETER_SETS, h.now,
                maxChunk = 1000, screenIndex = screen,
            )
            frags.forEach { h.send(it) }
        }
        h.tick()
        assertEquals((0..4).toList(), h.video.map { it.screenIndex })
        for (screen in 0..4) {
            val u = h.video.first { it.screenIndex == screen }
            assertArrayEquals(frameBytes(100L + screen, 2500), u.data)
        }

        // Drop fragment 1 of frame 2 on screen 4 -> triggers NACK_SCREEN targeting screen 4 only.
        val f2s4 = fragment(
            seqs.getValue(4), 2L, frameBytes(204L, 2500), 0, h.now,
            maxChunk = 1000, screenIndex = 4,
        )
        assertEquals(3, f2s4.size)
        h.send(f2s4[0])
        h.send(f2s4[2])
        h.advance(5)
        val nacks4 = h.sentOf(MediaType.NACK_SCREEN).map { NackPayload.decodeWithScreen(it.second.payload) }
        assertTrue("expected NACK_SCREEN for screen 4", nacks4.any { it.screenIndex == 4 && it.ranges.any { r -> r.firstSeq == f2s4[1].streamSeq } })

        // Force resync on screen 3 -> sends KEYFRAME_REQUEST_SCREEN with screenIndex = 3.
        h.rx.requestResync(3)
        h.advance(1)
        val kf3 = h.sentOf(MediaType.KEYFRAME_REQUEST_SCREEN).map { KeyframeRequestPayload.decodeWithScreen(it.second.payload) }
        assertTrue("expected KEYFRAME_REQUEST_SCREEN for screen 3", kf3.any { it.screenIndex == 3 })

        // Drop screen 4 -> subsequent fragments for screen 4 are ignored cleanly.
        h.rx.dropSecondaryScreen(4)
        val beforeCount = h.video.size
        val f3s4 = fragment(
            seqs.getValue(4), 3L, frameBytes(304L, 1000),
            Fragment.FLAG_KEYFRAME or Fragment.FLAG_PARAMETER_SETS, h.now,
            maxChunk = 1000, screenIndex = 4,
        )
        f3s4.forEach { h.send(it) }
        h.tick()
        assertEquals(beforeCount, h.video.size)
    }
}
