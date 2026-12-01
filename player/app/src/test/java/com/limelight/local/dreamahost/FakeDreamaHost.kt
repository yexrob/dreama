package com.limelight.local.dreamahost

import com.limelight.local.dreamahost.DreamaTestSupport.SeqCounter
import com.limelight.local.dreamahost.DreamaTestSupport.TestIdentity
import com.limelight.local.dreamahost.DreamaTestSupport.fragment
import com.limelight.local.dreamahost.DreamaTestSupport.frameBytes
import java.io.Closeable
import java.io.IOException
import java.io.OutputStream
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.SocketTimeoutException
import java.security.KeyStore
import java.security.MessageDigest
import java.security.SecureRandom
import java.security.cert.X509Certificate
import java.util.Collections
import java.util.Random
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference
import javax.net.ssl.KeyManagerFactory
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLServerSocket
import javax.net.ssl.SSLSocket
import javax.net.ssl.X509TrustManager

/**
 * Test-only Mac side of the protocol: a TLS control server (client certificate required, Mac-side
 * pairing with a fixed PIN, HELLO_ACK, STREAM_STARTED, PING/PONG on a host clock = nanoTime + offset,
 * input recording, STOP) and a UDP sender (waits for UDP_HELLO; deterministic video at 60 fps, IDR at
 * start and on request, DEPTH for every even frame, audio every 10 ms, seeded loss, 300 ms retention,
 * NACK retransmits, UDP_PONG).
 */
class FakeDreamaHost(
    private val identity: TestIdentity,
    val pin: Int = 314159,
    val hostId: String = "fake-host-0001",
    val hostName: String = "测试 Mac",
    val clockOffsetNs: Long = 7_000_000_000L,
    @Volatile var lossRate: Double = 0.02,
    seed: Long = 1,
    private val bindAddress: InetAddress = InetAddress.getLoopbackAddress(),
) : Closeable {
    val fingerprint: ByteArray = Fingerprint.of(identity.certificate)
    /** Hex fingerprints of paired headsets. */
    val pairedClients: MutableSet<String> = Collections.synchronizedSet(HashSet())

    val received = CopyOnWriteArrayList<ControlMessage>()
    val inputs = CopyOnWriteArrayList<ControlMessage>()
    val clientFingerprints = CopyOnWriteArrayList<String>()
    val negotiatedAlpn = CopyOnWriteArrayList<String>()
    val pongsFromHeadset = AtomicInteger()
    val pairingFailures = AtomicInteger()

    // Media counters (any session)
    val sentFrames: MutableMap<Long, Int> = Collections.synchronizedMap(LinkedHashMap())
    val keyframes: MutableSet<Long> = Collections.synchronizedSet(HashSet())
    val sentDepth: MutableSet<Long> = Collections.synchronizedSet(HashSet())
    val nacksReceived = AtomicInteger()
    val retransmits = AtomicInteger()
    val dropped = AtomicInteger()
    val udpKeyframeRequests = AtomicInteger()
    val controlKeyframeRequests = AtomicInteger()
    val feedbacks = CopyOnWriteArrayList<FeedbackPayload>()
    val udpHellos = AtomicInteger()
    val udpPings = AtomicInteger()

    /** PAIR_READY.digits the host announces (a real Mac always says 6). */
    @Volatile var pairDigits: Int = DreamaProtocol.PIN_DIGITS
    /** False: the user has not opened pairing on the Mac, so PAIR_START gets PAIR_RESULT(5) and no PIN. */
    @Volatile var pairingOpen: Boolean = true
    /** When set, STREAM_STARTED carries this udpPort instead of the media sender's (a broken host). */
    @Volatile var udpPortOverride: Int? = null
    /** When set, STREAM_STARTED carries this depth size instead of the requested one (a broken host). */
    @Volatile var depthSizeOverride: Pair<Int, Int>? = null
    /** Capabilities advertised in HELLO_ACK. */
    @Volatile var hostCaps: Long = 0x0FL
    /** Optional extra screen descriptors returned in STREAM_STARTED. */
    @Volatile var extraScreensResponse: List<ExtraScreenInfo> = emptyList()

    private val random = Random(seed)
    private val secure = SecureRandom()
    private val server: SSLServerSocket
    private val running = AtomicBoolean(true)
    private val connections = CopyOnWriteArrayList<Conn>()
    private val acceptThread: Thread

    val port: Int get() = server.localPort

    init {
        val ks = KeyStore.getInstance("PKCS12")
        ks.load(null, null)
        val pw = "test".toCharArray()
        ks.setKeyEntry("host", identity.privateKey, pw, arrayOf(identity.certificate))
        val kmf = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm())
        kmf.init(ks, pw)
        val ctx = SSLContext.getInstance("TLS")
        ctx.init(kmf.keyManagers, arrayOf(AcceptAnyClient), secure)
        server = ctx.serverSocketFactory.createServerSocket(0, 4, bindAddress) as SSLServerSocket
        server.needClientAuth = true
        server.enabledProtocols = arrayOf("TLSv1.3", "TLSv1.2")
        val params = server.sslParameters
        params.applicationProtocols = arrayOf(DreamaProtocol.ALPN)
        server.sslParameters = params
        acceptThread = Thread(::acceptLoop, "fake-host-accept").apply { isDaemon = true; start() }
    }

    fun hostNow(): Long = System.nanoTime() + clockOffsetNs

    private object AcceptAnyClient : X509TrustManager {
        override fun checkClientTrusted(chain: Array<out X509Certificate>?, authType: String?) {
            if (chain.isNullOrEmpty()) throw java.security.cert.CertificateException("no client certificate")
        }
        override fun checkServerTrusted(chain: Array<out X509Certificate>?, authType: String?) =
            throw java.security.cert.CertificateException("server only")
        override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()
    }

    private fun acceptLoop() {
        while (running.get()) {
            val s = try {
                server.accept() as SSLSocket
            } catch (_: IOException) {
                break
            }
            val c = Conn(s)
            connections.add(c)
            Thread(c::run, "fake-host-conn").apply { isDaemon = true; start() }
        }
    }

    /** Sends STOP_STREAM(reason) to every connected headset. */
    fun stopStreamFromHost(reason: Int) = connections.forEach { it.hostStop(reason) }

    /** Sends BYE to every connected headset and closes. */
    fun byeFromHost(reason: Int) = connections.forEach { it.hostBye(reason) }

    fun activeSenders(): Int = connections.count { it.sender.get() != null }

    /** Drops every control connection without a BYE (a reset, the Mac losing the network). */
    fun dropConnections() = connections.forEach { it.close() }

    /** Control connections still open on the host side (a closed headset socket drops out within ~200 ms). */
    fun openConnections(): Int = connections.size

    override fun close() {
        running.set(false)
        try {
            server.close()
        } catch (_: IOException) {
        }
        connections.forEach { it.close() }
    }

    private inner class Conn(private val socket: SSLSocket) {
        private lateinit var out: OutputStream
        private var fpC = ByteArray(32)
        val sender = AtomicReference<MediaSender?>(null)

        // Mac-side pairing state
        private var pairing = false
        private var round = 0
        private var ca = ByteArray(0)
        private var nb = ByteArray(0)

        fun write(m: ControlMessage) {
            val bytes = ControlCodec.frame(m)
            synchronized(this) {
                if (!::out.isInitialized) return
                try {
                    out.write(bytes); out.flush()
                } catch (_: IOException) {
                }
            }
        }

        fun hostStop(reason: Int) {
            sender.getAndSet(null)?.shutdown()
            write(ControlMessage.StopStream(reason))
        }

        fun hostBye(reason: Int) {
            write(ControlMessage.Bye(reason, "host exiting"))
            close()
        }

        fun close() {
            sender.getAndSet(null)?.shutdown()
            try {
                socket.close()
            } catch (_: IOException) {
            }
        }

        fun run() {
            try {
                socket.soTimeout = 200
                socket.startHandshake()
                synchronized(this) { out = socket.outputStream }
                fpC = Fingerprint.of(socket.session.peerCertificates[0].encoded)
                clientFingerprints.add(Hex.encode(fpC))
                socket.applicationProtocol?.let { negotiatedAlpn.add(it) }
                val decoder = ControlFrameDecoder()
                val buf = ByteArray(16384)
                val input = socket.inputStream
                var lastPing = 0L
                var pingId = 1L
                while (running.get()) {
                    val now = System.nanoTime()
                    if (now - lastPing >= NS_PER_S) {
                        lastPing = now
                        write(ControlMessage.Ping(pingId++, hostNow()))
                        if (sender.get() != null) write(ControlMessage.Status(0x07, 20_000, 600, 300, 42, 180))
                    }
                    val n = try {
                        input.read(buf)
                    } catch (_: SocketTimeoutException) {
                        continue
                    }
                    if (n < 0) break
                    for (m in decoder.feed(buf, 0, n)) {
                        if (m is ControlMessage.Unknown) continue
                        received.add(m)
                        if (!handle(m)) return
                    }
                }
            } catch (_: IOException) {
            } finally {
                close()
                connections.remove(this)
            }
        }

        /** Returns false to drop the connection. */
        private fun handle(m: ControlMessage): Boolean {
            val paired = Hex.encode(fpC) in pairedClients
            when (m) {
                is ControlMessage.Hello -> write(ControlMessage.HelloAck(DreamaProtocol.VERSION, hostCaps, paired, hostId,
                    hostName, "0.0-test", minorVersion = 1))
                is ControlMessage.PairStart -> {
                    if (!pairingOpen) {
                        write(ControlMessage.PairResult(PairResultCode.PAIRING_CLOSED, 0))
                    } else {
                        pairing = true; round = 0
                        write(ControlMessage.PairReady(pairDigits, 120))
                    }
                }
                is ControlMessage.PairCommit -> {
                    if (!pairing || m.type != ControlType.PAIR_COMMIT_C || m.round != round) return protocolError()
                    ca = m.commitment.copyOf()
                    nb = ByteArray(16).also { secure.nextBytes(it) }
                    write(ControlMessage.PairCommit(ControlType.PAIR_COMMIT_H, round,
                        PairingCommitments.host(nb, fpC, fingerprint, round, PairingCommitments.bit(pin, round))))
                }
                is ControlMessage.PairReveal -> {
                    if (!pairing || m.type != ControlType.PAIR_REVEAL_C || m.round != round) return protocolError()
                    val expect = PairingCommitments.headset(m.nonce, fpC, fingerprint, round,
                        PairingCommitments.bit(pin, round))
                    if (!MessageDigest.isEqual(expect, ca)) {
                        pairing = false
                        pairingFailures.incrementAndGet()
                        write(ControlMessage.PairResult(1, 0))
                    } else {
                        write(ControlMessage.PairReveal(ControlType.PAIR_REVEAL_H, round, nb))
                        round++
                    }
                }
                is ControlMessage.PairDone -> {
                    if (!pairing || round != DreamaProtocol.PAIR_ROUNDS) return protocolError()
                    pairing = false
                    pairedClients.add(Hex.encode(fpC))
                    write(ControlMessage.PairResult(0, 0))
                }
                is ControlMessage.StartStream -> {
                    if (!paired) {
                        write(ControlMessage.Bye(ByeReason.NOT_PAIRED, "not paired")); return false
                    }
                    var sid: Long
                    do {
                        sid = secure.nextInt().toLong() and 0xFFFFFFFFL
                    } while (sid == 0L)
                    val key = ByteArray(32).also { secure.nextBytes(it) }
                    val dw = if (m.flags and ControlMessage.StartStream.FLAG_DEPTH != 0) m.depthWidth else 0
                    val dh = if (dw > 0) m.depthHeight else 0
                    val s = MediaSender(sid, key, dw, dh)
                    sender.getAndSet(s)?.shutdown()
                    val (sw, sh) = depthSizeOverride ?: (dw to dh)
                    write(ControlMessage.StreamStarted(sid, udpPortOverride ?: s.port, key, 1, 1, 1920, 1080, 60, 20_000,
                        3024, 1964, 48_000, 2, 480, sw, sh, if (dw > 0) 30 else 0, 0, DepthDataHeader.CODEC_DEFLATE_UP,
                        ByteArray(0), extraScreens = extraScreensResponse))
                    s.start()
                }
                is ControlMessage.StopStream -> sender.getAndSet(null)?.shutdown()
                is ControlMessage.RequestKeyframe -> {
                    controlKeyframeRequests.incrementAndGet()
                    sender.get()?.requestKeyframe(m.lastGoodFrameId)
                }
                is ControlMessage.Ping -> {
                    val t = hostNow()
                    write(ControlMessage.Pong(m.id, m.t0, t, t))
                }
                is ControlMessage.Pong -> pongsFromHeadset.incrementAndGet()
                is ControlMessage.PointerMove, is ControlMessage.PointerMoveRel, is ControlMessage.PointerButton,
                is ControlMessage.Scroll, is ControlMessage.Key, is ControlMessage.Text, is ControlMessage.Modifiers ->
                    inputs.add(m)
                is ControlMessage.Bye -> return false
                else -> Unit
            }
            return true
        }

        private fun protocolError(): Boolean {
            write(ControlMessage.Bye(ByeReason.PROTOCOL_ERROR, "pairing order"))
            return false
        }
    }

    inner class MediaSender(sessionId: Long, key: ByteArray, private val depthW: Int, private val depthH: Int) :
        Thread("fake-host-media") {
        private val socket = DatagramSocket(InetSocketAddress(bindAddress, 0)).apply { soTimeout = 1 }
        val port: Int get() = socket.localPort
        private val sealer = MediaSealer(key, sessionId, DreamaProtocol.DIRECTION_HOST_TO_HEADSET)
        private val opener = MediaOpener(key, sessionId, DreamaProtocol.DIRECTION_HEADSET_TO_HOST)
        private val alive = AtomicBoolean(true)
        @Volatile private var peer: InetSocketAddress? = null
        private val videoSeq = SeqCounter()
        private val depthSeq = SeqCounter()
        private var audioSeq = 0L
        private var frameId = 0L
        @Volatile private var idrPending = true
        private var lastIdrNs = Long.MIN_VALUE / 2
        private var lastIdrFrameId = 0L
        private val retained = HashMap<Long, Pair<Fragment, Long>>()
        private val lastRetransmit = HashMap<Long, Long>()

        init {
            isDaemon = true
        }

        @Synchronized
        fun requestKeyframe(lastGood: Long) {
            if (System.nanoTime() - lastIdrNs < 100 * NS_PER_MS && lastIdrFrameId > lastGood) return
            idrPending = true
        }

        fun shutdown() {
            alive.set(false)
            socket.close()
        }

        private fun send(d: ByteArray, lossy: Boolean = true) {
            val p = peer ?: return
            if (lossy && random.nextDouble() < lossRate) {
                dropped.incrementAndGet(); return
            }
            try {
                socket.send(DatagramPacket(d, d.size, p))
            } catch (_: IOException) {
            }
        }

        private fun sendFragment(type: Int, f: Fragment) {
            val stream = if (type == MediaType.VIDEO) 1L else 2L
            synchronized(this) { retained[(stream shl 40) or f.streamSeq] = f to System.nanoTime() }
            send(sealer.seal(type, f.encode()))
        }

        private fun produceFrame() {
            frameId++
            val isKey: Boolean
            synchronized(this) {
                isKey = idrPending
                if (isKey) {
                    idrPending = false; lastIdrNs = System.nanoTime(); lastIdrFrameId = frameId
                }
            }
            val size = if (isKey) 20_000 else 1_500 + ((frameId * 7919) % 6000).toInt()
            sentFrames[frameId] = size
            if (isKey) keyframes.add(frameId)
            val withDepth = depthW > 0 && frameId % 2 == 0L
            var flags = if (isKey) Fragment.FLAG_KEYFRAME or Fragment.FLAG_PARAMETER_SETS else 0
            if (withDepth) flags = flags or Fragment.FLAG_HAS_DEPTH
            val capture = hostNow()
            for (f in fragment(videoSeq, frameId, frameBytes(frameId, size), flags, capture, 3000)) {
                sendFragment(MediaType.VIDEO, f)
            }
            if (withDepth) {
                val data = DreamaTestSupport.encodeDepth(depthW, depthH,
                    DreamaTestSupport.depthSamples(frameId, depthW, depthH), 0.5f, 4f, modelMs10 = 120)
                for (f in fragment(depthSeq, frameId, data, 0, capture, 15_000)) sendFragment(MediaType.DEPTH, f)
                sentDepth.add(frameId)
            }
            val now = System.nanoTime()
            synchronized(this) { retained.values.removeIf { now - it.second > 300 * NS_PER_MS } }
        }

        private fun onDatagram(d: ByteArray, from: InetSocketAddress) {
            val p = opener.open(d, 0, d.size) ?: return
            peer = from
            when (p.type) {
                MediaType.UDP_HELLO -> udpHellos.incrementAndGet()
                MediaType.NACK -> {
                    nacksReceived.incrementAndGet()
                    val nack = NackPayload.decode(p.payload)
                    val stream = nack.stream.toLong()
                    val now = System.nanoTime()
                    for (r in nack.ranges) for (seq in r.firstSeq until r.firstSeq + r.n) {
                        val k = (stream shl 40) or seq
                        val f = synchronized(this) {
                            val e = retained[k] ?: return@synchronized null
                            val last = lastRetransmit[k]
                            if (last != null && now - last < 10 * NS_PER_MS) return@synchronized null
                            lastRetransmit[k] = now
                            e.first
                        } ?: continue
                        retransmits.incrementAndGet()
                        val type = if (stream == 1L) MediaType.VIDEO else MediaType.DEPTH
                        send(sealer.seal(type, Fragment(f.streamSeq, f.frameId, f.fragIndex, f.fragCount,
                            f.frameFlags or Fragment.FLAG_RETRANSMIT, f.captureTimeNs, f.hostDelayUs, f.frameSize,
                            f.data, f.dataOffset, f.dataLength).encode()))
                    }
                }
                MediaType.KEYFRAME_REQUEST -> {
                    udpKeyframeRequests.incrementAndGet()
                    requestKeyframe(KeyframeRequestPayload.decode(p.payload).lastGoodFrameId)
                }
                MediaType.FEEDBACK -> feedbacks.add(FeedbackPayload.decode(p.payload))
                MediaType.UDP_PING -> {
                    udpPings.incrementAndGet()
                    val ping = UdpPingCodec.decodePing(p.payload)
                    val t = hostNow()
                    send(sealer.seal(MediaType.UDP_PONG, UdpPingCodec.encodePong(ping.id, ping.t0, t, t)), lossy = false)
                }
            }
        }

        override fun run() {
            val buf = ByteArray(2048)
            val packet = DatagramPacket(buf, buf.size)
            var nextFrame = 0L
            var nextAudio = 0L
            try {
                while (alive.get()) {
                    try {
                        packet.setData(buf, 0, buf.size)
                        socket.receive(packet)
                        onDatagram(buf.copyOf(packet.length), packet.socketAddress as InetSocketAddress)
                    } catch (_: SocketTimeoutException) {
                    }
                    if (peer == null) continue
                    val now = System.nanoTime()
                    if (nextFrame == 0L) {
                        nextFrame = now; nextAudio = now
                    }
                    if (now >= nextFrame) {
                        produceFrame(); nextFrame += 16_666_667L
                        if (now - nextFrame > 100 * NS_PER_MS) nextFrame = now
                    }
                    if (now >= nextAudio) {
                        send(sealer.seal(MediaType.AUDIO, AudioPayload(++audioSeq, hostNow(), 480, ByteArray(60) {
                            audioSeq.toByte()
                        }).encode()))
                        nextAudio += 10 * NS_PER_MS
                        if (now - nextAudio > 100 * NS_PER_MS) nextAudio = now
                    }
                }
            } catch (_: IOException) {
            } finally {
                socket.close()
            }
        }
    }
}
