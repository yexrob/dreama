package com.limelight.local.dreamahost

import com.limelight.local.dreamahost.DreamaTestSupport.TestIdentity
import com.limelight.local.dreamahost.DreamaTestSupport.frameBytes
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.io.Closeable
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.InetAddress
import java.security.KeyStore
import java.security.cert.X509Certificate
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference
import javax.net.ssl.KeyManagerFactory
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLServerSocket
import javax.net.ssl.SSLSocket
import javax.net.ssl.X509TrustManager
import kotlin.coroutines.CoroutineContext

/** DreamaHostSession against [FakeDreamaHost] over real TLS and UDP on loopback. */
class DreamaHostEndToEndTest {
    companion object {
        // RSA key generation is slow; share identities across tests.
        private val hostIdentity by lazy { DreamaTestSupport.identity("Dreama Host Test") }
        private val headsetIdentity by lazy { DreamaTestSupport.identity("PICO 4 Test", bcKey = true) }
        private val mitmIdentity by lazy { DreamaTestSupport.identity("Dreama Host Test") }
    }

    private val closeables = ArrayList<Closeable>()
    private val sessions = ArrayList<DreamaHostSession>()

    @After
    fun tearDown() {
        sessions.forEach { it.stop() }
        closeables.forEach { it.close() }
    }

    private class Recorder : DreamaHostListener {
        val states = CopyOnWriteArrayList<SessionState>()
        val video = CopyOnWriteArrayList<VideoAccessUnit>()
        val depth = CopyOnWriteArrayList<DepthFrame>()
        val audio = CopyOnWriteArrayList<AudioPacket>()
        val status = CopyOnWriteArrayList<ControlMessage.Status>()
        val stats = CopyOnWriteArrayList<StreamStats>()
        override fun onStateChanged(state: SessionState) { states.add(state) }
        override fun onVideoFrame(unit: VideoAccessUnit) { video.add(unit) }
        override fun onDepthFrame(frame: DepthFrame) { depth.add(frame) }
        override fun onAudioPacket(packet: AudioPacket) { audio.add(packet) }
        override fun onStatus(status: ControlMessage.Status) { this.status.add(status) }
        override fun onStats(stats: StreamStats) { this.stats.add(stats) }
    }

    private class CapturingLog : DreamaLog {
        val lines = CopyOnWriteArrayList<String>()
        override fun info(msg: String) { lines.add(msg) }
        override fun warn(msg: String) { lines.add(msg) }
    }

    private fun host(lossRate: Double = 0.02): FakeDreamaHost =
        FakeDreamaHost(hostIdentity, lossRate = lossRate).also { closeables.add(it) }

    private fun session(trust: TrustStore, listener: DreamaHostListener, log: DreamaLog = DreamaLog.NONE,
                        identity: TestIdentity = headsetIdentity) =
        DreamaHostSession(identity, trust, "PICO 4", 0x07, listener, log = log).also { sessions.add(it) }

    private fun pinFor(h: FakeDreamaHost) = PinProvider { "%06d".format(h.pin) }

    private fun waitFor(what: String, timeoutMs: Long = 10_000, cond: () -> Boolean) {
        val deadline = System.currentTimeMillis() + timeoutMs
        while (!cond()) {
            if (System.currentTimeMillis() > deadline) fail("timed out waiting for $what")
            Thread.sleep(10)
        }
    }

    private fun endReason(s: DreamaHostSession): EndReason = (s.state.value as SessionState.Ended).reason

    @Test
    fun pairStreamInputStop() {
        val h = host()
        val trust = InMemoryTrustStore()
        val rec = Recorder()
        val log = CapturingLog()
        val s = session(trust, rec, log)
        val pinRequests = CopyOnWriteArrayList<PinRequest>()

        val info = runBlocking {
            s.connect(DreamaHostEndpoint("127.0.0.1", h.port)) { req -> pinRequests.add(req); "%06d".format(h.pin) }
        }
        assertTrue(info.pairedNow)
        assertEquals(h.hostId, info.hostId)
        assertEquals(h.hostName, info.hostName)
        assertArrayEquals(h.fingerprint, info.fingerprint)
        assertEquals(PinRequest(h.hostName, 6, 120, 1), pinRequests.single())
        val record = trust.get(h.hostId)!!
        assertArrayEquals(h.fingerprint, record.hostFingerprint)
        assertEquals(Hex.encode(headsetIdentity.fingerprint), h.pairedClients.single())
        assertEquals(listOf(DreamaProtocol.ALPN), h.negotiatedAlpn)

        val stream = runBlocking { s.startStream(StartStreamRequest(depthWidth = 64, depthHeight = 36)) }
        assertEquals(64, stream.depthWidth)
        assertTrue(s.state.value is SessionState.Streaming)

        waitFor("media") {
            rec.video.size >= 60 && rec.depth.size >= 20 && rec.audio.size >= 60 && h.retransmits.get() > 0 &&
                rec.stats.isNotEmpty() && rec.status.isNotEmpty() && h.feedbacks.size >= 5
        }

        // Video: deterministic bytes, increasing ids, keyframe first, gating respected.
        var prev = 0L
        for (u in rec.video) {
            assertTrue(u.frameId > prev)
            if (!u.keyframe) assertEquals(prev + 1, u.frameId)
            assertArrayEquals(frameBytes(u.frameId, h.sentFrames[u.frameId]!!), u.data)
            assertEquals(u.frameId % 2 == 0L, u.hasDepth)
            prev = u.frameId
        }
        assertTrue(rec.video.first().keyframe)
        assertTrue(rec.video.first().hasParameterSets)
        // Depth matches the frame with the same id.
        val videoIds = rec.video.map { it.frameId }.toSet()
        for (d in rec.depth) {
            assertArrayEquals(DreamaTestSupport.depthSamples(d.frameId, 64, 36), d.q)
            assertEquals(0.5f, d.lo); assertEquals(4f, d.hi); assertEquals(120, d.modelMs10)
        }
        // Depth is not gated like video (an abandoned video frame skips frames until the next keyframe), so
        // depth may exist for frames never decoded; but every depth frame is one the host sent.
        assertTrue(rec.depth.all { it.frameId in h.sentDepth })
        val matched = rec.depth.count { it.frameId in videoIds }
        assertTrue("depth matching decoded video: $matched of ${rec.depth.size}", matched >= rec.depth.size / 2)
        // Audio sequence numbers increase (gaps allowed: lossy).
        assertTrue(rec.audio.zipWithNext().all { (a, b) -> b.streamSeq > a.streamSeq })

        // Clock: offset ≈ the fake host's, and capture → complete latency is small and positive.
        assertTrue(s.clockSync.isSynced)
        assertTrue("offset ${s.clockSync.offsetNs}", kotlin.math.abs(s.clockSync.offsetNs - h.clockOffsetNs) < 5 * NS_PER_MS)
        val late = rec.video.last()
        val latencyMs = (late.completeNs - late.captureLocalNs!!) / 1e6
        assertTrue("latency $latencyMs ms", latencyMs > -5 && latencyMs < 200)
        assertTrue(h.udpPings.get() >= 5)
        assertTrue("the headset answered host PINGs", h.pongsFromHeadset.get() >= 1)
        assertTrue(rec.status.first().depthModelAvailable)
        assertTrue(rec.stats.last().videoFps > 20)
        assertTrue(h.udpHellos.get() >= 1)

        // Input: all 7 types arrive in order; pointer moves are coalesced but the final position precedes the click.
        for (i in 0..100) s.sendInput(InputEvent.PointerAbsolute(i / 100f, 0.25f))
        s.sendInput(InputEvent.Button(0, true))
        s.sendInput(InputEvent.Button(0, false))
        s.sendInput(InputEvent.PointerRelative(3, -4))
        s.sendInput(InputEvent.Scroll(1.0))
        s.sendInput(InputEvent.Key(0x41, true, InputEvent.MOD_SHIFT))
        s.sendInput(InputEvent.Key(0x41, false))
        s.sendInput(InputEvent.Text("你好"))
        s.sendInput(InputEvent.Modifiers(InputEvent.MOD_CTRL))
        // Mixed kinds never merge and keep their order.
        s.sendInput(InputEvent.PointerRelative(1, 1))
        s.sendInput(InputEvent.PointerRelative(1, 1))
        s.sendInput(InputEvent.PointerAbsolute(0.5f, 0.5f))
        s.sendInput(InputEvent.PointerRelative(2, 2))
        s.sendInput(InputEvent.Button(1, true))
        waitFor("inputs") { h.inputs.any { it == ControlMessage.PointerButton(1, true) } }
        val inputs = h.inputs.toList()
        val moves = inputs.filterIsInstance<ControlMessage.PointerMove>()
        assertTrue("coalesced: ${moves.size}", moves.size < 50)
        val clickAt = inputs.indexOfFirst { it is ControlMessage.PointerButton }
        assertEquals(ControlMessage.PointerMove(65535, 16384), inputs[clickAt - 1])
        assertEquals(
            listOf(ControlMessage.PointerButton(0, true), ControlMessage.PointerButton(0, false),
                ControlMessage.PointerMoveRel(3, -4), ControlMessage.Scroll(0, 120),
                ControlMessage.Key(0x41, true, 2), ControlMessage.Key(0x41, false, 0),
                ControlMessage.Text("你好"), ControlMessage.Modifiers(1),
                ControlMessage.PointerMoveRel(2, 2), ControlMessage.PointerMove(32768, 32768),
                ControlMessage.PointerMoveRel(2, 2), ControlMessage.PointerButton(1, true)),
            sumRelativeRuns(inputs.subList(clickAt, inputs.size)),
        )

        assertTrue(s.setParams(ControlMessage.SetStreamParams(10_000, 30, 15, ControlMessage.SetStreamParams.FLAG_MUTE_AUDIO,
            Float.NaN, Float.NaN)))
        waitFor("set params") { h.received.any { it is ControlMessage.SetStreamParams } }

        // Forced resync: a keyframe request goes out and a new keyframe is decoded.
        val keyframesBefore = rec.video.count { it.keyframe }
        s.requestKeyframe()
        waitFor("resync keyframe") { rec.video.count { it.keyframe } > keyframesBefore }

        s.stop()
        waitFor("host saw STOP and BYE") { h.received.any { it is ControlMessage.Bye } }
        val tail = h.received.filter { it is ControlMessage.StopStream || it is ControlMessage.Bye }
        assertEquals(listOf(ControlMessage.StopStream(StopReason.NORMAL), ControlMessage.Bye(ByeReason.NORMAL,
            "headset closed the session")), tail)
        assertEquals(EndReason.Local, endReason(s))
        waitFor("sender stopped") { h.activeSenders() == 0 }

        val seen = rec.states.map { it.javaClass.simpleName }
        assertEquals(listOf("Connecting", "Pairing", "AwaitingPin", "Pairing", "Ready", "Starting", "Streaming"),
            seen.take(7).distinctConsecutive())
        assertEquals("Ended", seen.last())

        // Secrets never reach the log.
        val all = log.lines.joinToString("\n")
        assertFalse(all.contains("%06d".format(h.pin)))
        assertFalse(all.contains(Hex.encode(h.fingerprint)))
    }

    /** Coalescing is timing-dependent: consecutive relative moves may arrive merged or split. */
    private fun sumRelativeRuns(list: List<ControlMessage>): List<ControlMessage> =
        list.fold(ArrayList()) { acc, m ->
            val last = acc.lastOrNull()
            if (m is ControlMessage.PointerMoveRel && last is ControlMessage.PointerMoveRel) {
                acc[acc.size - 1] = ControlMessage.PointerMoveRel(last.dx + m.dx, last.dy + m.dy)
            } else acc.add(m)
            acc
        }

    private fun List<String>.distinctConsecutive(): List<String> =
        fold(ArrayList()) { acc, s -> if (acc.lastOrNull() != s) acc.add(s); acc }

    @Test
    fun pairedHeadsetReconnectsWithoutPin() {
        val h = host(lossRate = 0.0)
        val trust = InMemoryTrustStore()
        runBlocking { session(trust, Recorder()).connect(DreamaHostEndpoint("127.0.0.1", h.port), pinFor(h)) }
        sessions.forEach { it.stop() }

        val s2 = session(trust, Recorder())
        val info = runBlocking {
            s2.connect(DreamaHostEndpoint("127.0.0.1", h.port, hostId = h.hostId)) { fail("asked for a PIN"); null }
        }
        assertFalse(info.pairedNow)
        assertTrue(s2.state.value is SessionState.Ready)
        val rec = Recorder()
        val s3 = session(trust, rec)
        runBlocking {
            s3.connect(DreamaHostEndpoint("127.0.0.1", h.port, hostId = h.hostId)) { null }
            s3.startStream(StartStreamRequest(wantDepth = false))
        }
        waitFor("video") { rec.video.size >= 5 }
        assertTrue(rec.depth.isEmpty())
        assertTrue(rec.video.none { it.hasDepth })
    }

    @Test
    fun wrongPinFailsAndStoresNothing() {
        val h = host()
        val trust = InMemoryTrustStore()
        val s = session(trust, Recorder())
        val e = expectFailure { runBlocking { s.connect(DreamaHostEndpoint("127.0.0.1", h.port)) { "%06d".format(h.pin xor 1) } } }
        assertEquals(EndReason.PairingFailed(PairingOutcome.WrongPinOrInsecure), e.reason)
        assertTrue(trust.all().isEmpty())
        assertTrue(h.pairedClients.isEmpty())
        assertEquals(1, h.pairingFailures.get())
    }

    @Test
    fun cancelledPinSendsByeAndStoresNothing() {
        val h = host()
        val trust = InMemoryTrustStore()
        val s = session(trust, Recorder())
        val e = expectFailure { runBlocking { s.connect(DreamaHostEndpoint("127.0.0.1", h.port)) { null } } }
        assertEquals(EndReason.PairingFailed(PairingOutcome.Cancelled), e.reason)
        waitFor("BYE") { h.received.any { it is ControlMessage.Bye } }
        assertTrue(trust.all().isEmpty())
    }

    @Test
    fun invalidPinTextIsAskedAgainUpToThreeTimes() {
        val h = host()
        val trust = InMemoryTrustStore()
        val attempts = CopyOnWriteArrayList<Int>()
        val info = runBlocking {
            session(trust, Recorder()).connect(DreamaHostEndpoint("127.0.0.1", h.port)) { req ->
                attempts.add(req.attempt)
                if (req.attempt < 3) "12a" else "%06d".format(h.pin)
            }
        }
        assertTrue(info.pairedNow)
        assertEquals(listOf(1, 2, 3), attempts)
    }

    @Test
    fun changedHostCertificateIsDetected() {
        val h = host()
        // A record for this hostId with another certificate's fingerprint.
        val trust = InMemoryTrustStore()
        trust.put(TrustRecord(h.hostId, h.hostName, ByteArray(32) { 7 }, 1))
        // mDNS gave the hostId: the TLS pin fails during the handshake.
        val e1 = expectFailure {
            runBlocking { session(trust, Recorder()).connect(DreamaHostEndpoint("127.0.0.1", h.port, h.hostId), pinFor(h)) }
        }
        assertEquals(EndReason.IdentityChanged, e1.reason)
        // A typed address: detected after HELLO_ACK names the hostId.
        val e2 = expectFailure {
            runBlocking { session(trust, Recorder()).connect(DreamaHostEndpoint("127.0.0.1", h.port), pinFor(h)) }
        }
        assertEquals(EndReason.IdentityChanged, e2.reason)
        assertTrue(h.pairedClients.isEmpty())
        assertArrayEquals(ByteArray(32) { 7 }, trust.get(h.hostId)!!.hostFingerprint)
    }

    private fun pairStarts(h: FakeDreamaHost) = h.received.count { it is ControlMessage.PairStart }

    @Test
    fun pairingNotOpenOnTheMacEndsWithoutAPin() {
        val h = host()
        h.pairingOpen = false
        val trust = InMemoryTrustStore()
        val e = expectFailure {
            runBlocking { session(trust, Recorder()).connect(DreamaHostEndpoint("127.0.0.1", h.port)) { fail("asked for a PIN"); null } }
        }
        assertEquals(EndReason.PairingFailed(PairingOutcome.PairingClosed), e.reason)
        assertEquals(DreamaEndKind.PAIR_CLOSED, DreamaEndKind.of(e.reason))
        assertEquals(1, pairStarts(h))
        assertTrue(trust.all().isEmpty())
        assertTrue(h.pairedClients.isEmpty())
        // Once the user opens pairing on the Mac, the same pair action works.
        h.pairingOpen = true
        val info = runBlocking { session(trust, Recorder()).connect(DreamaHostEndpoint("127.0.0.1", h.port), pinFor(h)) }
        assertTrue(info.pairedNow)
    }

    @Test
    fun aTrustedMacThatForgotTheHeadsetEndsWithoutPairing() {
        val h = host()
        val trust = InMemoryTrustStore()
        runBlocking { session(trust, Recorder()).connect(DreamaHostEndpoint("127.0.0.1", h.port), pinFor(h)) }
        val record = trust.get(h.hostId)!!
        // The Mac removed this headset: HELLO_ACK now says paired = 0.
        h.pairedClients.clear()
        val startsBefore = pairStarts(h)
        for (endpoint in listOf(DreamaHostEndpoint("127.0.0.1", h.port, h.hostId), DreamaHostEndpoint("127.0.0.1", h.port))) {
            val s = session(trust, Recorder())
            val e = expectFailure { runBlocking { s.connect(endpoint) { fail("asked for a PIN"); null } } }
            assertEquals(EndReason.HostForgotHeadset, e.reason)
            assertEquals(DreamaEndKind.HOST_FORGOT_HEADSET, DreamaEndKind.of(e.reason))
            assertEquals(SessionState.Ended(EndReason.HostForgotHeadset), s.state.value)
        }
        waitFor("BYE") { h.received.count { it is ControlMessage.Bye } >= 2 }
        assertEquals("no PAIR_START without the user", startsBefore, pairStarts(h))
        assertTrue(h.pairedClients.isEmpty())
        assertEquals(record, trust.get(h.hostId))
    }

    @Test
    fun theRepairFlagPairsATrustedMacAgain() {
        val h = host()
        val trust = InMemoryTrustStore()
        runBlocking { session(trust, Recorder()).connect(DreamaHostEndpoint("127.0.0.1", h.port), pinFor(h)) }
        h.pairedClients.clear()
        val pins = CopyOnWriteArrayList<PinRequest>()
        val info = runBlocking {
            session(trust, Recorder()).connect(DreamaHostEndpoint("127.0.0.1", h.port, h.hostId), repair = true) { req ->
                pins.add(req); "%06d".format(h.pin)
            }
        }
        assertTrue(info.pairedNow)
        assertEquals(1, pins.size)
        assertEquals(Hex.encode(headsetIdentity.fingerprint), h.pairedClients.single())
        assertArrayEquals(h.fingerprint, trust.get(h.hostId)!!.hostFingerprint)
        // Trusted again on both sides: the next connect needs no PIN and no flag.
        val again = runBlocking {
            session(trust, Recorder()).connect(DreamaHostEndpoint("127.0.0.1", h.port, h.hostId)) { fail("asked for a PIN"); null }
        }
        assertFalse(again.pairedNow)
    }

    @Test
    fun anUnknownMacPairsWithOrWithoutTheRepairFlag() {
        val h = host()
        for (repair in listOf(false, true)) {
            val trust = InMemoryTrustStore()
            val info = runBlocking {
                session(trust, Recorder()).connect(DreamaHostEndpoint("127.0.0.1", h.port), repair, pinFor(h))
            }
            assertTrue("repair=$repair", info.pairedNow)
            assertArrayEquals(h.fingerprint, trust.get(h.hostId)!!.hostFingerprint)
        }
    }

    @Test
    fun theRepairFlagKeepsTheIdentityChecks() {
        val h = host()
        h.pairedClients.add(Hex.encode(headsetIdentity.fingerprint))
        // A known hostId with another certificate: refused before any pairing, by address or by hostId.
        val wrongFp = InMemoryTrustStore().apply { put(TrustRecord(h.hostId, h.hostName, ByteArray(32) { 7 }, 1)) }
        for (endpoint in listOf(DreamaHostEndpoint("127.0.0.1", h.port, h.hostId), DreamaHostEndpoint("127.0.0.1", h.port))) {
            val e = expectFailure {
                runBlocking { session(wrongFp, Recorder()).connect(endpoint, repair = true, pinFor(h)) }
            }
            assertEquals(EndReason.IdentityChanged, e.reason)
        }
        // The pinned certificate answering with another hostId is an identity change too.
        val otherId = InMemoryTrustStore().apply { put(TrustRecord("other-mac", "Other", h.fingerprint, 1)) }
        val e = expectFailure {
            runBlocking {
                session(otherId, Recorder()).connect(DreamaHostEndpoint("127.0.0.1", h.port, "other-mac"),
                    repair = true, pinFor(h))
            }
        }
        assertEquals(EndReason.IdentityChanged, e.reason)
        assertEquals(0, pairStarts(h))
        assertArrayEquals(ByteArray(32) { 7 }, wrongFp.get(h.hostId)!!.hostFingerprint)
        assertTrue(otherId.get(h.hostId) == null)
    }

    @Test
    fun manInTheMiddleRelayCannotPair() {
        val h = host()
        val relay = MitmRelay(mitmIdentity, h.port).also { closeables.add(it) }
        val trust = InMemoryTrustStore()
        val s = session(trust, Recorder())
        // The user types the PIN the real Mac shows; the relay forwards every byte unchanged.
        val e = expectFailure { runBlocking { s.connect(DreamaHostEndpoint("127.0.0.1", relay.port), pinFor(h)) } }
        assertEquals(EndReason.PairingFailed(PairingOutcome.WrongPinOrInsecure), e.reason)
        assertTrue(relay.relayedBytes > 0)
        assertTrue(trust.all().isEmpty())
        assertTrue(h.pairedClients.isEmpty())
    }

    @Test
    fun hostStopAndByeEndTheSession() {
        val h = host(lossRate = 0.0)
        val trust = InMemoryTrustStore()
        val rec = Recorder()
        val s = session(trust, rec)
        runBlocking {
            s.connect(DreamaHostEndpoint("127.0.0.1", h.port), pinFor(h))
            s.startStream(StartStreamRequest(depthWidth = 32, depthHeight = 18))
        }
        waitFor("video") { rec.video.size >= 3 }
        h.stopStreamFromHost(StopReason.CAPTURE_FAILED)
        waitFor("ended") { s.state.value is SessionState.Ended }
        assertEquals(EndReason.HostStopped(StopReason.CAPTURE_FAILED), endReason(s))
        assertFalse("ended sessions ignore input", s.sendInput(InputEvent.Button(0, true)))

        val s2 = session(trust, Recorder())
        runBlocking { s2.connect(DreamaHostEndpoint("127.0.0.1", h.port, h.hostId), pinFor(h)) }
        h.byeFromHost(ByeReason.HOST_EXITING)
        waitFor("ended") { s2.state.value is SessionState.Ended }
        assertEquals(EndReason.HostBye(ByeReason.HOST_EXITING, "host exiting"), endReason(s2))
    }

    @Test
    fun unreachableHostFailsFast() {
        val port = java.net.ServerSocket(0, 1, InetAddress.getLoopbackAddress()).use { it.localPort }
        val e = expectFailure {
            runBlocking { session(InMemoryTrustStore(), Recorder()).connect(DreamaHostEndpoint("127.0.0.1", port)) { null } }
        }
        assertTrue(e.reason is EndReason.ConnectionFailed)
    }

    @Test
    fun startStreamAfterTheSessionEndedReportsThatEnd() {
        val h = host(lossRate = 0.0)
        val trust = InMemoryTrustStore()
        // The Mac says BYE between connect() and startStream().
        val s1 = session(trust, Recorder())
        runBlocking { s1.connect(DreamaHostEndpoint("127.0.0.1", h.port), pinFor(h)) }
        h.byeFromHost(ByeReason.HOST_EXITING)
        waitFor("ended") { s1.state.value is SessionState.Ended }
        val e1 = expectFailure { runBlocking { s1.startStream(StartStreamRequest()) } }
        assertEquals(EndReason.HostBye(ByeReason.HOST_EXITING, "host exiting"), e1.reason)

        // The connection drops without a word.
        val s2 = session(trust, Recorder())
        runBlocking { s2.connect(DreamaHostEndpoint("127.0.0.1", h.port, h.hostId), pinFor(h)) }
        h.dropConnections()
        waitFor("ended") { s2.state.value is SessionState.Ended }
        val e2 = expectFailure { runBlocking { s2.startStream(StartStreamRequest()) } }
        assertTrue(e2.reason.toString(), e2.reason is EndReason.ConnectionLost)

        // stop() by the app in that window.
        val s3 = session(trust, Recorder())
        runBlocking { s3.connect(DreamaHostEndpoint("127.0.0.1", h.port, h.hostId), pinFor(h)) }
        s3.stop()
        assertEquals(EndReason.Local, expectFailure { runBlocking { s3.startStream(StartStreamRequest()) } }.reason)
    }

    @Test
    fun cancelledConnectClosesTheSocketItOpened() {
        val h = host(lossRate = 0.0)
        val caller = AtomicReference<Job?>(null)
        // Cancels the connecting coroutine as soon as the TLS connect is handed to "IO"; the connect itself
        // still completes, as it would when the user leaves mid-handshake.
        val io = object : CoroutineDispatcher() {
            override fun dispatch(context: CoroutineContext, block: Runnable) {
                caller.get()?.cancel()
                Thread(block, "test-io").apply { isDaemon = true }.start()
            }
        }
        val s = DreamaHostSession(headsetIdentity, InMemoryTrustStore(), "PICO 4", 0x07, Recorder(),
            ioDispatcher = io).also { sessions.add(it) }
        runBlocking {
            val job = launch { s.connect(DreamaHostEndpoint("127.0.0.1", h.port), pinFor(h)) }
            caller.set(job)
            job.join()
            assertTrue(job.isCancelled)
        }
        assertEquals(EndReason.Local, endReason(s))
        waitFor("the TLS handshake") { h.clientFingerprints.isNotEmpty() }
        waitFor("the host to see the socket closed") { h.openConnections() == 0 }
    }

    private class ListenerBug : Error("listener bug")

    @Test
    fun aThrowingListenerEndsTheSessionNotTheProcess() {
        val h = host(lossRate = 0.0)
        val trust = InMemoryTrustStore()
        val uncaught = CopyOnWriteArrayList<Throwable>()
        val previous = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { _, e -> uncaught.add(e) }
        try {
            for (error in listOf<Throwable>(ListenerBug(), OutOfMemoryError("test"))) {
                val s = session(trust, object : DreamaHostListener {
                    override fun onVideoFrame(unit: VideoAccessUnit) = throw error
                })
                runBlocking {
                    s.connect(DreamaHostEndpoint("127.0.0.1", h.port, trust.get(h.hostId)?.hostId), pinFor(h))
                    s.startStream(StartStreamRequest(wantDepth = false))
                }
                waitFor("ended") { s.state.value is SessionState.Ended }
                val reason = endReason(s)
                assertTrue(reason.toString(), reason is EndReason.ConnectionLost)
                val expected = if (error is VirtualMachineError) "fatal VM error" else "ListenerBug"
                assertTrue(reason.toString(), (reason as EndReason.ConnectionLost).detail.contains(expected))
            }
            Thread.sleep(100)
            assertTrue("nothing escaped the media thread: $uncaught", uncaught.isEmpty())
        } finally {
            Thread.setDefaultUncaughtExceptionHandler(previous)
        }
    }

    @Test
    fun outOfRangeStreamStartedIsAProtocolError() {
        val h = host(lossRate = 0.0)
        val trust = InMemoryTrustStore()
        // (udpPort is a u16 on the wire, so only 0 is out of range here; StreamStartedCheck covers the rest.)
        val broken = listOf<(FakeDreamaHost) -> Unit>(
            { it.udpPortOverride = 0 },
            { it.depthSizeOverride = 0xFFFF to 0xFFFF },
            { it.depthSizeOverride = 64 to 0 },
        )
        for (breakIt in broken) {
            h.udpPortOverride = null
            h.depthSizeOverride = null
            breakIt(h)
            val byes = h.received.count { it is ControlMessage.Bye }
            val s = session(trust, Recorder())
            runBlocking { s.connect(DreamaHostEndpoint("127.0.0.1", h.port, trust.get(h.hostId)?.hostId), pinFor(h)) }
            val e = expectFailure { runBlocking { s.startStream(StartStreamRequest(depthWidth = 64, depthHeight = 36)) } }
            assertTrue(e.reason.toString(), e.reason is EndReason.ProtocolError)
            waitFor("BYE(PROTOCOL_ERROR)") {
                h.received.filterIsInstance<ControlMessage.Bye>().drop(byes).any { it.reason == ByeReason.PROTOCOL_ERROR }
            }
        }
    }

    @Test
    fun pairReadyWithOtherThanSixDigitsIsAProtocolError() {
        val h = host()
        h.pairDigits = 4
        val trust = InMemoryTrustStore()
        val asked = CopyOnWriteArrayList<PinRequest>()
        val e = expectFailure {
            runBlocking { session(trust, Recorder()).connect(DreamaHostEndpoint("127.0.0.1", h.port)) { asked.add(it); "1234" } }
        }
        assertTrue(e.reason.toString(), e.reason is EndReason.ProtocolError)
        assertTrue("no PIN asked for", asked.isEmpty())
        waitFor("BYE(PROTOCOL_ERROR)") {
            h.received.any { it is ControlMessage.Bye && it.reason == ByeReason.PROTOCOL_ERROR }
        }
        assertTrue(trust.all().isEmpty())
    }

    @Test
    fun stateCellEndedIsFinalAndNotifiedLast() {
        repeat(200) {
            val ending = AtomicBoolean(false)
            val seen = CopyOnWriteArrayList<SessionState>()
            val cell = SessionStateCell({ ending.get() }) { seen.add(it) }
            val info = HostInfo("id", "Mac", "1", 0L, ByteArray(32), pairedNow = false)
            val stream = StreamInfo.of(ControlMessage.StreamStarted(1, 1, ByteArray(32), 1, 1, 1920, 1080, 60, 1,
                1, 1, 48_000, 2, 480, 0, 0, 0, 0, 0, ByteArray(0)))
            val start = CountDownLatch(1)
            val writers = List(3) { n ->
                Thread {
                    start.await()
                    repeat(200) { i ->
                        cell.set(if ((i + n) % 2 == 0) SessionState.Streaming(info, stream)
                        else SessionState.Reconnecting(info, stream))
                    }
                }.apply { start() }
            }
            val ender = Thread {
                start.await()
                Thread.yield()
                // As end() does: mark the session ended first, then publish Ended.
                ending.set(true)
                cell.set(SessionState.Ended(EndReason.Local))
            }.apply { start() }
            start.countDown()
            (writers + ender).forEach { it.join() }
            assertTrue(cell.value is SessionState.Ended)
            assertTrue(seen.last() is SessionState.Ended)
            assertEquals(1, seen.count { it is SessionState.Ended })
            assertFalse(cell.set(SessionState.Ended(EndReason.MediaTimeout)))
        }
    }

    @Test
    fun stateCellReadyToStartingHappensOnce() {
        repeat(200) {
            val cell = SessionStateCell({ false }) {}
            cell.set(SessionState.Ready(HostInfo("id", "Mac", "1", 0L, ByteArray(32), pairedNow = false)))
            val wins = AtomicInteger()
            val start = CountDownLatch(1)
            List(4) {
                Thread {
                    start.await()
                    if (cell.set(SessionState.Starting) { it is SessionState.Ready }) wins.incrementAndGet()
                }.apply { start() }
            }.also { start.countDown() }.forEach { it.join() }
            assertEquals(1, wins.get())
            assertEquals(SessionState.Starting, cell.value)
        }
        // A refused transition leaves the state alone and notifies nobody.
        val seen = ArrayList<SessionState>()
        val cell = SessionStateCell({ true }) { seen.add(it) }
        assertFalse(cell.set(SessionState.Connecting))
        assertEquals(SessionState.Idle, cell.value)
        assertTrue(seen.isEmpty())
    }

    private fun expectFailure(block: () -> Unit): DreamaHostException {
        try {
            block()
        } catch (e: DreamaHostException) {
            return e
        }
        fail("expected DreamaHostException")
        throw AssertionError()
    }

    /**
     * Terminates TLS on both sides with its own certificate (server role towards the headset, client role
     * towards the Mac) and relays the plaintext unchanged.
     */
    private class MitmRelay(identity: TestIdentity, private val upstreamPort: Int) : Closeable {
        private val server: SSLServerSocket
        @Volatile var relayedBytes = 0L
        private val sockets = CopyOnWriteArrayList<java.net.Socket>()
        val port: Int get() = server.localPort

        init {
            val ks = KeyStore.getInstance("PKCS12").apply { load(null, null) }
            ks.setKeyEntry("mitm", identity.privateKey, "x".toCharArray(), arrayOf(identity.certificate))
            val kmf = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm()).apply { init(ks, "x".toCharArray()) }
            val ctx = SSLContext.getInstance("TLS")
            ctx.init(kmf.keyManagers, arrayOf(object : X509TrustManager {
                override fun checkClientTrusted(chain: Array<out X509Certificate>?, authType: String?) {}
                override fun checkServerTrusted(chain: Array<out X509Certificate>?, authType: String?) {}
                override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()
            }), null)
            server = ctx.serverSocketFactory.createServerSocket(0, 2, InetAddress.getLoopbackAddress()) as SSLServerSocket
            server.needClientAuth = true
            Thread({
                try {
                    while (true) {
                        val down = server.accept() as SSLSocket
                        down.startHandshake()
                        val up = ControlTls.connect("127.0.0.1", upstreamPort, identity, pinned = null).socket
                        sockets.add(down); sockets.add(up)
                        pump(down.inputStream, up.outputStream)
                        pump(up.inputStream, down.outputStream)
                    }
                } catch (_: IOException) {
                }
            }, "mitm-accept").apply { isDaemon = true; start() }
        }

        private fun pump(input: InputStream, output: OutputStream) {
            Thread({
                val buf = ByteArray(8192)
                try {
                    while (true) {
                        val n = input.read(buf)
                        if (n < 0) break
                        relayedBytes += n
                        output.write(buf, 0, n); output.flush()
                    }
                } catch (_: IOException) {
                } finally {
                    sockets.forEach { runCatching { it.close() } }
                }
            }, "mitm-pump").apply { isDaemon = true; start() }
        }

        override fun close() {
            runCatching { server.close() }
            sockets.forEach { runCatching { it.close() } }
        }
    }

    @Test
    fun alpnHelperIsAvailableOnTheTestJvm() {
        val params = javax.net.ssl.SSLParameters()
        assertTrue(ControlTls.offerAlpn(params))
        assertNotNull(params.applicationProtocols)
        assertEquals(DreamaProtocol.ALPN, params.applicationProtocols.single())
    }

    @Test
    fun dropSecondaryScreenSendsScreenStatusToHost() {
        val h = host(lossRate = 0.0)
        h.hostCaps = 0x0FL or (1L shl DreamaCaps.HOST_MULTI_SCREEN)
        h.extraScreensResponse = listOf(
            ExtraScreenInfo(1, created = true, videoCodec = 1, fps = 30, width = 1920, height = 1080,
                displayWidth = 1920, displayHeight = 1080),
            ExtraScreenInfo(2, created = true, videoCodec = 1, fps = 30, width = 1920, height = 1080,
                displayWidth = 1920, displayHeight = 1080),
        )
        val trust = InMemoryTrustStore()
        val rec = Recorder()
        val s = session(trust, rec)
        runBlocking {
            s.connect(DreamaHostEndpoint("127.0.0.1", h.port), pinFor(h))
            s.startStream(StartStreamRequest(wantDepth = false, extraScreens = 2, extraScreenFps = 30))
        }
        s.dropSecondaryScreen(1, ControlMessage.ScreenStatus.REASON_DECODER_FAILED)
        s.dropSecondaryScreen(2, ControlMessage.ScreenStatus.REASON_SURFACE_FAILED)
        // notifyHost=false (Mac-originated drop) must not echo SCREEN_STATUS back to the host.
        s.dropSecondaryScreen(3, ControlMessage.ScreenStatus.REASON_DISPLAY_REMOVED, notifyHost = false)
        val expected1 = ControlMessage.ScreenStatus(
            screenIndex = 1,
            state = ControlMessage.ScreenStatus.STATE_UNAVAILABLE,
            reason = ControlMessage.ScreenStatus.REASON_DECODER_FAILED,
        )
        val expected2 = ControlMessage.ScreenStatus(
            screenIndex = 2,
            state = ControlMessage.ScreenStatus.STATE_UNAVAILABLE,
            reason = ControlMessage.ScreenStatus.REASON_SURFACE_FAILED,
        )
        val notExpected3 = ControlMessage.ScreenStatus(
            screenIndex = 3,
            state = ControlMessage.ScreenStatus.STATE_UNAVAILABLE,
            reason = ControlMessage.ScreenStatus.REASON_DISPLAY_REMOVED,
        )
        waitFor("client SCREEN_STATUS") {
            h.received.contains(expected1) && h.received.contains(expected2)
        }
        assertFalse(h.received.contains(notExpected3))
    }

    @Test
    fun screenArrangeIsGatedByCapabilityAndDeliversEntries() {
        val v12ClientCaps = DecoderSupport.ALL.clientCaps()
        val v11ClientCaps = DecoderSupport.ALL.clientCaps(screenArrange = false)

        // 1. v1.2 client + v1.1 host (no HOST_SCREEN_ARRANGE): strict no-op
        val h11 = host(lossRate = 0.0)
        h11.hostCaps = 0x0FL or (1L shl DreamaCaps.HOST_MULTI_SCREEN)
        val s11 = DreamaHostSession(headsetIdentity, InMemoryTrustStore(), "PICO 4", v12ClientCaps, Recorder())
            .also { sessions.add(it) }
        runBlocking {
            s11.connect(DreamaHostEndpoint("127.0.0.1", h11.port), pinFor(h11))
            s11.startStream(StartStreamRequest(wantDepth = false, extraScreens = 1, extraScreenFps = 30))
        }
        assertFalse(s11.sendScreenArrange(listOf(ScreenArrangeEntry(1, 3500, 0))))
        assertFalse(h11.received.any { it is ControlMessage.ScreenArrange })

        // 2. v1.1 client (no CLIENT_SCREEN_ARRANGE) + v1.2 host: strict no-op
        val h12a = host(lossRate = 0.0)
        h12a.hostCaps = 0x0FL or (1L shl DreamaCaps.HOST_MULTI_SCREEN) or (1L shl DreamaCaps.HOST_SCREEN_ARRANGE)
        val s11Client = DreamaHostSession(headsetIdentity, InMemoryTrustStore(), "PICO 4", v11ClientCaps, Recorder())
            .also { sessions.add(it) }
        runBlocking {
            s11Client.connect(DreamaHostEndpoint("127.0.0.1", h12a.port), pinFor(h12a))
            s11Client.startStream(StartStreamRequest(wantDepth = false, extraScreens = 1, extraScreenFps = 30))
        }
        assertFalse(s11Client.sendScreenArrange(listOf(ScreenArrangeEntry(1, 3500, 0))))
        assertFalse(h12a.received.any { it is ControlMessage.ScreenArrange })

        // 3. v1.2 client + v1.2 host: delivers entries (filtering primary 0) and empty reset
        val h12 = host(lossRate = 0.0)
        h12.hostCaps = 0x0FL or (1L shl DreamaCaps.HOST_MULTI_SCREEN) or (1L shl DreamaCaps.HOST_SCREEN_ARRANGE)
        val s12 = DreamaHostSession(headsetIdentity, InMemoryTrustStore(), "PICO 4", v12ClientCaps, Recorder())
            .also { sessions.add(it) }
        runBlocking {
            s12.connect(DreamaHostEndpoint("127.0.0.1", h12.port), pinFor(h12))
            s12.startStream(StartStreamRequest(wantDepth = false, extraScreens = 2, extraScreenFps = 30))
        }
        assertTrue(
            s12.sendScreenArrange(
                listOf(
                    ScreenArrangeEntry(0, 0, 0), // primary filtered out
                    ScreenArrangeEntry(1, 3500, 0),
                    ScreenArrangeEntry(2, -2850, 1525),
                ),
            ),
        )
        assertTrue(s12.sendScreenArrange(emptyList()))
        val expectedArr = ControlMessage.ScreenArrange(
            listOf(
                ScreenArrangeEntry(1, 3500, 0),
                ScreenArrangeEntry(2, -2850, 1525),
            ),
        )
        val expectedReset = ControlMessage.ScreenArrange(emptyList())
        waitFor("client SCREEN_ARRANGE") {
            h12.received.contains(expectedArr) && h12.received.contains(expectedReset)
        }
    }
}
