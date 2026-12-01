package com.limelight.local.dreamahost

import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull
import java.io.IOException
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.SocketException
import java.net.SocketTimeoutException
import java.security.MessageDigest
import java.security.SecureRandom
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference
import kotlin.math.roundToInt

/** Where to connect. [hostId] comes from the mDNS TXT `id` (null for a manually typed address). */
data class DreamaHostEndpoint(
    val host: String,
    val port: Int = DreamaProtocol.DEFAULT_CONTROL_PORT,
    val hostId: String? = null,
)

data class HostInfo(
    val hostId: String,
    val hostName: String,
    val hostVersion: String,
    val hostCaps: Long,
    /** SHA-256 of the Mac certificate on this connection. */
    val fingerprint: ByteArray,
    /** True when this connection paired with a PIN (as opposed to an existing trust record). */
    val pairedNow: Boolean,
    val minorVersion: Int = 0,
    /** Mac-reported max extra virtual screens (`0` = no fixed Mac cap / unavailable). */
    val maxExtraScreens: Int = 0,
) {
    fun hasCap(bit: Int) = (hostCaps ushr bit) and 1L != 0L
    val supportsMultiScreen: Boolean get() = hasCap(DreamaCaps.HOST_MULTI_SCREEN)
    val supportsScreenArrange: Boolean get() = supportsMultiScreen && hasCap(DreamaCaps.HOST_SCREEN_ARRANGE)
    override fun equals(other: Any?) = other is HostInfo && hostId == other.hostId &&
        fingerprint.contentEquals(other.fingerprint)
    override fun hashCode() = hostId.hashCode()
    override fun toString() = "HostInfo($hostId, $hostName, $hostVersion, fp=${Hex.shortFingerprint(fingerprint)})"
}

data class PinRequest(val hostName: String, val digits: Int, val timeoutSec: Int, val attempt: Int)

/** Asks the user for the PIN shown on the Mac. Returns null when the user cancels. */
fun interface PinProvider {
    suspend fun requestPin(request: PinRequest): String?
}

/** What the headset asks for in START_STREAM. Defaults are a 1080p60 HEVC session with depth. */
data class StartStreamRequest(
    val videoCodecs: Int = ControlMessage.StartStream.VIDEO_HEVC or ControlMessage.StartStream.VIDEO_H264,
    val audioCodecs: Int = ControlMessage.StartStream.AUDIO_OPUS or ControlMessage.StartStream.AUDIO_AAC_LC,
    val wantDepth: Boolean = true,
    val wantInput: Boolean = true,
    val muteHost: Boolean = false,
    val aligned: Boolean = false,
    val maxWidth: Int = 1920,
    val maxHeight: Int = 1080,
    val fps: Int = 60,
    val maxBitrateKbps: Long = 40_000,
    val displayId: Long = 0,
    val depthWidth: Int = 512,
    val depthHeight: Int = 288,
    val depthFps: Int = 0,
    val depthKind: Int = 0,
    val depthCodec: Int = DepthDataHeader.CODEC_DEFLATE_UP,
    val extraScreens: Int = 0,
    val extraScreenFps: Int = 0,
    val extraScreenFlags: Int = 0,
) {
    fun toMessage(): ControlMessage.StartStream {
        var flags = 0
        if (wantDepth) flags = flags or ControlMessage.StartStream.FLAG_DEPTH
        if (wantInput) flags = flags or ControlMessage.StartStream.FLAG_INPUT
        if (muteHost) flags = flags or ControlMessage.StartStream.FLAG_MUTE_HOST
        if (aligned) flags = flags or ControlMessage.StartStream.FLAG_ALIGNED
        return ControlMessage.StartStream(videoCodecs, audioCodecs, flags, maxWidth, maxHeight, fps,
            maxBitrateKbps, displayId, depthWidth, depthHeight, depthFps, depthKind, depthCodec,
            extraScreens, extraScreenFps, extraScreenFlags)
    }
}

/** STREAM_STARTED minus the media key. */
data class StreamInfo(
    val sessionId: Long,
    val videoCodec: Int,
    val audioCodec: Int,
    val width: Int,
    val height: Int,
    val fps: Int,
    val initialBitrateKbps: Long,
    val displayWidth: Long,
    val displayHeight: Long,
    val audioSampleRate: Long,
    val audioChannels: Int,
    val audioFrameSamples: Int,
    val depthWidth: Int,
    val depthHeight: Int,
    val depthFps: Int,
    val depthKind: Int,
    val depthCodec: Int,
    val audioConfig: ByteArray,
    val extraScreens: List<ExtraScreenInfo> = emptyList(),
) {
    val hasDepth get() = depthWidth > 0 && depthHeight > 0
    val activeExtraScreens: List<ExtraScreenInfo>
        get() = extraScreens.filter {
            it.created && it.screenIndex in 1..DreamaProtocol.MAX_EXTRA_SCREENS_WIRE && it.width > 0 && it.height > 0
        }
    override fun equals(other: Any?) = other is StreamInfo && sessionId == other.sessionId
    override fun hashCode() = sessionId.hashCode()

    companion object {
        fun of(m: ControlMessage.StreamStarted) = StreamInfo(m.sessionId, m.videoCodec, m.audioCodec, m.width,
            m.height, m.fps, m.initialBitrateKbps, m.displayWidth, m.displayHeight, m.audioSampleRate,
            m.audioChannels, m.audioFrameSamples, m.depthWidth, m.depthHeight, m.depthFps, m.depthKind,
            m.depthCodec, m.audioConfig, m.extraScreens)
    }
}

/** Why a session ended. B2 maps these to Chinese messages. */
sealed class EndReason {
    /** stop() on the headset. */
    object Local : EndReason()
    data class HostStopped(val stopReason: Int) : EndReason()
    data class HostBye(val reason: Int, val message: String) : EndReason()
    /** The paired Mac's certificate changed: 「电脑的身份变了，需要重新配对」. */
    object IdentityChanged : EndReason()
    /**
     * A Mac this headset trusts (same hostId and certificate) said HELLO_ACK.paired = 0: it no longer knows
     * this headset. Ends without pairing unless the user asked to pair (connect's `repair`).
     */
    object HostForgotHeadset : EndReason()
    object VersionMismatch : EndReason()
    data class PairingFailed(val outcome: PairingOutcome) : EndReason()
    /** 5 s without media. */
    object MediaTimeout : EndReason()
    data class Timeout(val waitingFor: String) : EndReason()
    data class ConnectionFailed(val detail: String) : EndReason()
    data class ConnectionLost(val detail: String) : EndReason()
    data class ProtocolError(val detail: String) : EndReason()
}

sealed class SessionState {
    object Idle : SessionState()
    object Connecting : SessionState()
    data class AwaitingPin(val request: PinRequest) : SessionState()
    object Pairing : SessionState()
    data class Ready(val host: HostInfo) : SessionState()
    object Starting : SessionState()
    data class Streaming(val host: HostInfo, val stream: StreamInfo) : SessionState()
    /** Media silent for 1 s: 「正在重新连接…」. */
    data class Reconnecting(val host: HostInfo, val stream: StreamInfo) : SessionState()
    data class Ended(val reason: EndReason) : SessionState()
}

class DreamaHostException(val reason: EndReason) : IOException(reason.toString())

/** Headset input, mapped onto the 0x40–0x47 control messages. */
sealed class InputEvent {
    /** Absolute position on the streamed primary display, u and v in 0..1 (top-left origin). */
    data class PointerAbsolute(val u: Float, val v: Float) : InputEvent()
    /** Absolute position on a specific screen (0 = primary, 1..2 = virtual screens, v1.1). */
    data class PointerAbsoluteScreen(val screen: Int, val u: Float, val v: Float) : InputEvent()
    /** Relative move in display pixels, right/down positive (head-aim mode). */
    data class PointerRelative(val dx: Int, val dy: Int) : InputEvent()
    /** 0 left, 1 right, 2 middle. */
    data class Button(val button: Int, val down: Boolean) : InputEvent()
    /** Wheel clicks (fractional allowed); positive [dyClicks] scrolls up (away from the user). */
    data class Scroll(val dyClicks: Double, val dxClicks: Double = 0.0) : InputEvent()
    /** Windows virtual-key code, as VrKeyboard produces. */
    data class Key(val vk: Int, val down: Boolean, val modifiers: Int = 0) : InputEvent()
    data class Text(val text: String) : InputEvent()
    /** bit0 Ctrl, bit1 Shift, bit2 Alt, bit3 Win. */
    data class Modifiers(val modifiers: Int) : InputEvent()

    fun toMessages(): List<ControlMessage> = when (this) {
        is PointerAbsolute -> listOf(ControlMessage.PointerMove(unit16(u), unit16(v)))
        is PointerAbsoluteScreen -> listOf(ControlMessage.PointerMoveScreen(screen.coerceIn(0, 0xFF), unit16(u), unit16(v)))
        is PointerRelative -> listOf(ControlMessage.PointerMoveRel(clamp16(dx), clamp16(dy)))
        is Button -> listOf(ControlMessage.PointerButton(button.coerceIn(0, 2), down))
        is Scroll -> listOf(ControlMessage.Scroll(clamp16((dxClicks * 120).roundToInt()),
            clamp16((dyClicks * 120).roundToInt())))
        is Key -> listOf(ControlMessage.Key(vk and 0xFFFF, down, modifiers and 0x0F))
        is Text -> Utf8.split(text, DreamaProtocol.MAX_TEXT_BYTES).map { ControlMessage.Text(it) }
        is Modifiers -> listOf(ControlMessage.Modifiers(modifiers and 0x0F))
    }

    companion object {
        const val MOD_CTRL = 1
        const val MOD_SHIFT = 2
        const val MOD_ALT = 4
        const val MOD_WIN = 8

        fun unit16(x: Float): Int = if (x.isNaN()) 0 else (x.coerceIn(0f, 1f) * 65535f).roundToInt()
        private fun clamp16(v: Int) = v.coerceIn(Short.MIN_VALUE.toInt(), Short.MAX_VALUE.toInt())
    }
}

/** Callbacks for B2. Media callbacks run on the media thread; others on the control reader thread. */
interface DreamaHostListener {
    fun onStateChanged(state: SessionState) {}
    fun onVideoFrame(unit: VideoAccessUnit) {}
    fun onDepthFrame(frame: DepthFrame) {}
    fun onAudioPacket(packet: AudioPacket) {}
    fun onStatus(status: ControlMessage.Status) {}
    fun onStats(stats: StreamStats) {}
    fun onScreenStatus(status: ControlMessage.ScreenStatus) {}
}

/**
 * The session state, written atomically with the check that the session has not ended: once [isEnding]
 * is true only [SessionState.Ended] may land, and nothing lands after it. [onChange] runs under the same
 * lock, so listeners see the states in the order they were set; it must not block.
 */
internal class SessionStateCell(
    private val isEnding: () -> Boolean,
    private val onChange: (SessionState) -> Unit,
) {
    private val lock = Any()
    private val flow = MutableStateFlow<SessionState>(SessionState.Idle)
    val state: StateFlow<SessionState> = flow.asStateFlow()
    val value: SessionState get() = flow.value

    /** Sets [s] if the current state passes [allowed]; false when it was refused. */
    fun set(s: SessionState, allowed: (SessionState) -> Boolean = { true }): Boolean = synchronized(lock) {
        val current = flow.value
        if (current is SessionState.Ended) return false
        if (s !is SessionState.Ended && (isEnding() || !allowed(current))) return false
        flow.value = s
        onChange(s)
        true
    }
}

/**
 * One connection to a Dreama Host: connect → HELLO → (pair if needed) → startStream → media.
 * The control channel uses its own reader/writer threads and the media channel one thread; the suspend
 * functions only wait on replies. All teardown paths converge on [SessionState.Ended].
 */
class DreamaHostSession(
    private val identity: ClientIdentity,
    private val trustStore: TrustStore,
    private val deviceName: String,
    private val clientCaps: Long,
    private val listener: DreamaHostListener,
    private val clock: MonotonicClock = MonotonicClock.SYSTEM,
    private val log: DreamaLog = DreamaLog.LIME,
    private val random: SecureRandom = SecureRandom(),
    private val ioDispatcher: CoroutineDispatcher = Dispatchers.IO,
    private val wallClockMs: () -> Long = System::currentTimeMillis,
    private val replyTimeoutMs: Long = 10_000,
) {
    private val ended = AtomicReference<EndReason?>(null)
    private val stateCell = SessionStateCell({ ended.get() != null }) { listener.onStateChanged(it) }
    val state: StateFlow<SessionState> = stateCell.state
    private val _stats = MutableStateFlow(StreamStats())
    val stats: StateFlow<StreamStats> = _stats.asStateFlow()
    private val _status = MutableStateFlow<ControlMessage.Status?>(null)
    val status: StateFlow<ControlMessage.Status?> = _status.asStateFlow()

    val clockSync = ClockSync()

    private val replies = Channel<ControlMessage>(capacity = 32)
    @Volatile private var awaitingReplies = false
    private val started = AtomicBoolean(false)
    @Volatile private var control: ControlConnection? = null
    @Volatile private var media: MediaThread? = null
    @Volatile private var host: HostInfo? = null
    @Volatile private var stream: StreamInfo? = null

    private fun setState(s: SessionState): Boolean = stateCell.set(s)

    /**
     * Connects, authenticates and pairs if needed. Throws [DreamaHostException] on failure.
     *
     * A Mac the headset has never paired with is paired here. A Mac it already trusts that answers
     * paired = 0 is paired again only when [repair] is set, which callers do only on an explicit pair action
     * by the user; otherwise the session ends with [EndReason.HostForgotHeadset] and sends no PAIR_START.
     */
    suspend fun connect(endpoint: DreamaHostEndpoint, repair: Boolean, pinProvider: PinProvider): HostInfo {
        check(started.compareAndSet(false, true)) { "a session connects once" }
        return endOnCancel { connectInner(endpoint, pinProvider, repair) }
    }

    /** [connect] without `repair`: never pairs a Mac this headset already trusts. */
    suspend fun connect(endpoint: DreamaHostEndpoint, pinProvider: PinProvider): HostInfo =
        connect(endpoint, repair = false, pinProvider)

    private suspend fun connectInner(endpoint: DreamaHostEndpoint, pinProvider: PinProvider,
                                     repair: Boolean): HostInfo {
        setState(SessionState.Connecting)
        val pinnedRecord = endpoint.hostId?.let { trustStore.get(it) }
        val tls = try {
            openOnIo({ it.socket.close() }) {
                ControlTls.connect(endpoint.host, endpoint.port, identity, pinnedRecord?.hostFingerprint,
                    random = random)
            }
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            throw fail(if (ControlTls.identityChanged(e)) EndReason.IdentityChanged
            else EndReason.ConnectionFailed(e.javaClass.simpleName + ": " + e.message))
        }
        log.info("control connected, host fp ${Hex.shortFingerprint(tls.serverFingerprint)}")
        val conn = ControlConnection(tls, clock, clockSync, log, ::onControlMessage, ::onControlClosed)
        control = conn
        conn.start()
        ended.get()?.let {
            // An end during the TLS connect (stop(), a cancel) did not see this connection: close it here.
            conn.close()
            throw DreamaHostException(it)
        }

        awaitingReplies = true
        conn.send(ControlMessage.Hello(clientCaps = clientCaps, deviceName = deviceName))
        val ack = awaitReply("HELLO_ACK", 5000)
        if (ack !is ControlMessage.HelloAck) throw protocolError("expected HELLO_ACK")
        if (ack.version != DreamaProtocol.VERSION) throw fail(EndReason.VersionMismatch, ByeReason.VERSION_MISMATCH)

        val fp = tls.serverFingerprint
        val known = trustStore.get(ack.hostId)
        if (known != null && !MessageDigest.isEqual(known.hostFingerprint, fp)) {
            throw fail(EndReason.IdentityChanged, ByeReason.NORMAL)
        }
        if (endpoint.hostId != null && endpoint.hostId != ack.hostId && pinnedRecord != null) {
            // The pinned certificate answered with another hostId: treat as an identity change.
            throw fail(EndReason.IdentityChanged, ByeReason.NORMAL)
        }
        val trusted = known != null
        val info: HostInfo
        if (trusted && ack.paired) {
            info = HostInfo(ack.hostId, ack.hostName, ack.hostVersion, ack.hostCaps, fp, pairedNow = false,
                minorVersion = ack.minorVersion, maxExtraScreens = ack.maxExtraScreens)
        } else if (trusted && !repair) {
            // The Mac removed this headset. Pairing again needs the user (and pairing opened on the Mac).
            log.info("host ${ack.hostId} no longer knows this headset; not pairing without the user")
            throw fail(EndReason.HostForgotHeadset, ByeReason.NORMAL)
        } else {
            pair(conn, ack, fp, pinProvider)
            info = HostInfo(ack.hostId, ack.hostName, ack.hostVersion, ack.hostCaps, fp, pairedNow = true,
                minorVersion = ack.minorVersion, maxExtraScreens = ack.maxExtraScreens)
        }
        awaitingReplies = false
        host = info
        if (!setState(SessionState.Ready(info))) throw endedException()
        return info
    }

    private suspend fun pair(conn: ControlConnection, ack: ControlMessage.HelloAck, fpH: ByteArray, pins: PinProvider) {
        setState(SessionState.Pairing)
        conn.send(ControlMessage.PairStart(deviceName))
        val ready = awaitReply("PAIR_READY", replyTimeoutMs)
        if (ready is ControlMessage.PairResult) {
            throw fail(EndReason.PairingFailed(PairingOutcome.fromResult(ready.result, ready.retryAfterSec)),
                ByeReason.NORMAL)
        }
        if (ready !is ControlMessage.PairReady) throw protocolError("expected PAIR_READY")
        if (ready.digits != DreamaProtocol.PIN_DIGITS) throw protocolError("PAIR_READY digits ${ready.digits}")
        val digits = DreamaProtocol.PIN_DIGITS
        val timeoutMs = ready.timeoutSec.coerceIn(1, 600) * 1000L
        val deadline = clock.nowNs() + timeoutMs * NS_PER_MS
        var pin: Int? = null
        var attempt = 1
        while (pin == null) {
            val request = PinRequest(ack.hostName, digits, ready.timeoutSec, attempt)
            setState(SessionState.AwaitingPin(request))
            val remainingMs = (deadline - clock.nowNs()) / NS_PER_MS
            if (remainingMs <= 0) throw fail(EndReason.PairingFailed(PairingOutcome.TimedOut), ByeReason.NORMAL)
            val text = withTimeoutOrNull(remainingMs) { pins.requestPin(request) }
            if (ended.get() != null) throw DreamaHostException(ended.get()!!)
            if (text == null) {
                val outcome = if (clock.nowNs() >= deadline) PairingOutcome.TimedOut else PairingOutcome.Cancelled
                throw fail(EndReason.PairingFailed(outcome), ByeReason.NORMAL)
            }
            pin = PairingCommitments.parsePin(text, digits)
            if (pin == null && ++attempt > 3) throw fail(EndReason.PairingFailed(PairingOutcome.Cancelled), ByeReason.NORMAL)
        }
        setState(SessionState.Pairing)
        val fpC = Fingerprint.of(identity.certificate)
        val client = PairingClient(fpC, fpH, pin, random)
        var step = client.start()
        while (true) {
            when (val s = step) {
                is PairingClient.Step.Send -> conn.send(s.message)
                is PairingClient.Step.Finished -> when (val o = s.outcome) {
                    PairingClient.Outcome.Verified -> {
                        trustStore.put(TrustRecord(ack.hostId, ack.hostName, fpH, wallClockMs()))
                        log.info("paired with ${ack.hostId}, fp ${Hex.shortFingerprint(fpH)}")
                        return
                    }
                    is PairingClient.Outcome.Failed -> {
                        val bye = if (o.outcome is PairingOutcome.ProtocolError) ByeReason.PROTOCOL_ERROR else ByeReason.NORMAL
                        throw fail(EndReason.PairingFailed(o.outcome), bye)
                    }
                }
            }
            val msg = awaitReply("pairing", replyTimeoutMs)
            step = client.onMessage(msg)
        }
    }

    /** Sends START_STREAM and starts the media thread. Throws [DreamaHostException] on failure. */
    suspend fun startStream(request: StartStreamRequest): StreamInfo = endOnCancel { startStreamInner(request) }

    private suspend fun startStreamInner(request: StartStreamRequest): StreamInfo {
        val info = host
        val conn = control
        // Ready -> Starting in one step. A session that ended after connect() (a BYE, a reset) reports that end.
        if (info == null || conn == null || !stateCell.set(SessionState.Starting) { it is SessionState.Ready }) {
            ended.get()?.let { throw DreamaHostException(it) }
            throw IllegalStateException("startStream needs the Ready state, not ${stateCell.value}")
        }
        awaitingReplies = true
        conn.send(request.toMessage())
        val reply = awaitReply("STREAM_STARTED", replyTimeoutMs)
        awaitingReplies = false
        if (reply is ControlMessage.StopStream) throw fail(EndReason.HostStopped(reply.reason), ByeReason.NORMAL)
        if (reply !is ControlMessage.StreamStarted) throw protocolError("expected STREAM_STARTED")
        if (reply.sessionId == 0L) throw protocolError("sessionId 0")
        StreamStartedCheck.problem(reply)?.let { throw protocolError("STREAM_STARTED $it") }
        val streamInfo = StreamInfo.of(reply)
        stream = streamInfo
        log.info("stream started: $reply")
        val address = conn.remoteAddress
        val socket = openOnIo({ it.close() }) {
            DatagramSocket().apply {
                // A keyframe arrives as a burst of fragments; do not rely on the platform's small default.
                try {
                    receiveBufferSize = MEDIA_RECEIVE_BUFFER
                } catch (_: SocketException) {
                }
            }
        }
        val activeExtra = ExtraScreenInfo.sanitizeActive(
            streamInfo.extraScreens,
            maxRequested = request.extraScreens,
            maxRenderer = DreamaProtocol.MAX_EXTRA_SCREENS_WIRE,
        ).map { it.screenIndex }.toSet()
        val thread = try {
            MediaThread(socket, address, reply.udpPort,
                MediaReceiverConfig(reply.sessionId, reply.mediaKey, reply.depthWidth, reply.depthHeight,
                    activeExtraScreens = activeExtra),
                info, streamInfo)
        } catch (e: Exception) {
            socket.close()
            throw fail(EndReason.ConnectionFailed("media: ${e.javaClass.simpleName}"), ByeReason.NORMAL)
        }
        media = thread
        setState(SessionState.Streaming(info, streamInfo))
        thread.start()
        ended.get()?.let {
            // end() may have run before [media] was set; then nobody else stops this thread.
            thread.shutdown()
            throw DreamaHostException(it)
        }
        return streamInfo
    }

    /** Sends input; ignored unless streaming. Returns false when nothing was queued. */
    fun sendInput(event: InputEvent): Boolean {
        val st = stateCell.value
        if (st !is SessionState.Streaming && st !is SessionState.Reconnecting) return false
        val conn = control ?: return false
        var ok = true
        for (m in event.toMessages()) ok = conn.send(m) && ok
        return ok
    }

    fun setParams(params: ControlMessage.SetStreamParams): Boolean = control?.send(params) ?: false

    /** Forces a decoder resync (e.g. after a MediaCodec error): gate and request a keyframe for [screenIndex]. */
    fun requestKeyframe(screenIndex: Int = 0) {
        if (screenIndex in 0..DreamaProtocol.MAX_EXTRA_SCREENS_WIRE) {
            media?.requestResync(screenIndex)
        }
    }

    /**
     * Stops media reassembly for a secondary screen that failed locally (e.g. MediaCodec or swapchain
     * failure) and, when [notifyHost] is true, notifies the Mac via `SCREEN_STATUS` so it releases
     * that virtual display, capture, encoder, and bitrate share.
     */
    fun dropSecondaryScreen(
        screenIndex: Int,
        reason: Int = ControlMessage.ScreenStatus.REASON_DECODER_FAILED,
        notifyHost: Boolean = true,
    ) {
        if (screenIndex !in 1..DreamaProtocol.MAX_EXTRA_SCREENS_WIRE) return
        media?.dropSecondaryScreen(screenIndex)
        if (!notifyHost) return
        val st = stateCell.value
        if ((st is SessionState.Streaming || st is SessionState.Reconnecting) && host?.supportsMultiScreen == true) {
            control?.send(
                ControlMessage.ScreenStatus(
                    screenIndex = screenIndex,
                    state = ControlMessage.ScreenStatus.STATE_UNAVAILABLE,
                    reason = reason,
                ),
            )
        }
    }

    /**
     * Sends a v1.2 `SCREEN_ARRANGE` update with the relative VR direction of each active extra
     * screen (or an empty list to restore default auto arrangement). Strictly gated on both sides
     * advertising `screenArrange` + `multiScreen`; silently returns false on v1.1 peers.
     */
    fun sendScreenArrange(entries: List<ScreenArrangeEntry>): Boolean {
        val st = stateCell.value
        if (st !is SessionState.Streaming && st !is SessionState.Reconnecting) return false
        if (!DreamaCaps.has(clientCaps, DreamaCaps.CLIENT_SCREEN_ARRANGE)) return false
        if (host?.supportsScreenArrange != true) return false
        val filtered = entries.filter { it.screenIndex in 1..DreamaProtocol.MAX_EXTRA_SCREENS_WIRE }
            .take(DreamaProtocol.MAX_EXTRA_SCREENS_WIRE)
        return control?.send(ControlMessage.ScreenArrange(filtered)) ?: false
    }

    /** Ends everything: STOP_STREAM (if streaming), BYE, close. Safe to call from any thread, repeatedly. */
    fun stop() {
        end(EndReason.Local, ByeReason.NORMAL)
    }

    // ---------------------------------------------------------------------------------------------

    /**
     * Runs the blocking [open] on the IO dispatcher. The open is not abandoned halfway: when the caller was
     * cancelled meanwhile, whatever it opened is closed with [close] instead of leaking.
     */
    private suspend fun <T : Any> openOnIo(close: (T) -> Unit, open: () -> T): T {
        val opened = AtomicReference<T?>(null)
        try {
            val result = withContext(ioDispatcher + NonCancellable) { open().also { opened.set(it) } }
            currentCoroutineContext().ensureActive()
            return result
        } catch (e: CancellationException) {
            opened.getAndSet(null)?.let { runCatching { close(it) } }
            throw e
        }
    }

    private fun endedException() = DreamaHostException(ended.get() ?: EndReason.ConnectionLost("closed"))

    /** A cancelled caller (e.g. the user left the screen) ends the session instead of leaking it. */
    private suspend fun <T> endOnCancel(block: suspend () -> T): T = try {
        block()
    } catch (e: CancellationException) {
        end(EndReason.Local, ByeReason.NORMAL)
        throw e
    }

    private suspend fun awaitReply(what: String, timeoutMs: Long): ControlMessage {
        val result = withTimeoutOrNull(timeoutMs) { replies.receiveCatching() }
        ended.get()?.let { throw DreamaHostException(it) }
        if (result == null) throw fail(EndReason.Timeout(what), ByeReason.NORMAL)
        return result.getOrNull() ?: throw DreamaHostException(ended.get() ?: EndReason.ConnectionLost("closed"))
    }

    private fun protocolError(detail: String): DreamaHostException =
        fail(EndReason.ProtocolError(detail), ByeReason.PROTOCOL_ERROR)

    private fun fail(reason: EndReason, byeReason: Int? = null): DreamaHostException {
        end(reason, byeReason)
        return DreamaHostException(ended.get() ?: reason)
    }

    private fun end(reason: EndReason, byeReason: Int?) {
        if (!ended.compareAndSet(null, reason)) return
        log.info("session ended: $reason")
        val farewell = ArrayList<ControlMessage>(2)
        if (media != null) {
            when (reason) {
                EndReason.Local -> farewell.add(ControlMessage.StopStream(StopReason.NORMAL))
                EndReason.MediaTimeout -> farewell.add(ControlMessage.StopStream(StopReason.MEDIA_TIMEOUT))
                else -> Unit
            }
        }
        if (byeReason != null) farewell.add(ControlMessage.Bye(byeReason, byeMessage(reason)))
        media?.shutdown()
        control?.close(farewell)
        replies.close()
        setState(SessionState.Ended(reason))
    }

    private fun byeMessage(reason: EndReason): String = when (reason) {
        EndReason.Local -> "headset closed the session"
        is EndReason.PairingFailed -> "pairing failed"
        EndReason.HostForgotHeadset -> "not paired on the host"
        is EndReason.ProtocolError -> "protocol error"
        EndReason.MediaTimeout -> "media timeout"
        else -> "closing"
    }

    private fun onControlMessage(m: ControlMessage) {
        when (m) {
            is ControlMessage.Ping -> {
                val now = clock.nowNs()
                control?.send(ControlMessage.Pong(m.id, m.t0, now, now))
            }
            is ControlMessage.Pong -> clockSync.onPong(m.id, m.t0, m.t1, m.t2, clock.nowNs())
            is ControlMessage.Status -> {
                _status.value = m
                listener.onStatus(m)
            }
            is ControlMessage.ScreenStatus -> {
                if (!m.isActive && m.screenIndex in 1..DreamaProtocol.MAX_EXTRA_SCREENS_WIRE) {
                    media?.dropSecondaryScreen(m.screenIndex)
                }
                listener.onScreenStatus(m)
            }
            is ControlMessage.Bye -> {
                log.info("host said BYE(${m.reason}): ${m.message.take(120)}")
                end(if (m.reason == ByeReason.VERSION_MISMATCH) EndReason.VersionMismatch
                else EndReason.HostBye(m.reason, m.message), null)
            }
            is ControlMessage.StopStream -> {
                if (awaitingReplies) {
                    replies.trySend(m)
                } else {
                    end(EndReason.HostStopped(m.reason), ByeReason.NORMAL)
                }
            }
            is ControlMessage.HelloAck, is ControlMessage.PairReady, is ControlMessage.PairResult,
            is ControlMessage.StreamStarted -> routeReply(m)
            is ControlMessage.PairCommit, is ControlMessage.PairReveal -> {
                if (m.type == ControlType.PAIR_COMMIT_H || m.type == ControlType.PAIR_REVEAL_H) routeReply(m)
                else end(EndReason.ProtocolError("headset-only message from host"), ByeReason.PROTOCOL_ERROR)
            }
            else -> log.warn("ignoring headset-direction message type 0x${Integer.toHexString(m.type)} from host")
        }
    }

    private fun routeReply(m: ControlMessage) {
        if (!awaitingReplies || replies.trySend(m).isFailure) {
            end(EndReason.ProtocolError("unexpected type 0x${Integer.toHexString(m.type)}"), ByeReason.PROTOCOL_ERROR)
        }
    }

    private fun onControlClosed(cause: Throwable?) {
        val reason = when (cause) {
            null -> EndReason.ConnectionLost("closed")
            is ProtocolException -> EndReason.ProtocolError(cause.message ?: "framing")
            else -> EndReason.ConnectionLost(cause.message ?: cause.javaClass.simpleName)
        }
        end(reason, null)
    }

    private companion object {
        const val MEDIA_RECEIVE_BUFFER = 1 shl 20
        val MEDIA_FATAL = EndReason.ConnectionLost("media: fatal VM error")
    }

    /** The media thread: receive with a 2 ms timeout, tick the receiver at least every 2 ms. */
    private inner class MediaThread(
        private val socket: DatagramSocket,
        private val address: InetAddress,
        private val port: Int,
        config: MediaReceiverConfig,
        private val hostInfo: HostInfo,
        private val streamInfo: StreamInfo,
    ) : Thread("dreama-media") {
        private val running = AtomicBoolean(true)
        private val pendingResyncs = ConcurrentLinkedQueue<Int>()
        private val pendingDrops = ConcurrentLinkedQueue<Int>()

        fun requestResync(screenIndex: Int) {
            pendingResyncs.offer(screenIndex)
        }

        fun dropSecondaryScreen(screenIndex: Int) {
            pendingDrops.offer(screenIndex)
        }

        private val receiver = MediaReceiver(config, object : MediaOutput {
            override fun sendDatagram(datagram: ByteArray) {
                try {
                    socket.send(DatagramPacket(datagram, datagram.size, address, port))
                } catch (e: IOException) {
                    if (running.get()) log.warn("media send failed: ${e.message}")
                }
            }

            override fun sendControlKeyframeRequest(lastGoodFrameId: Long, requestId: Long) {
                control?.send(ControlMessage.RequestKeyframe(lastGoodFrameId, requestId))
            }

            override fun sendControlKeyframeRequestScreen(lastGoodFrameId: Long, requestId: Long, screenIndex: Int) {
                if (screenIndex == 0) {
                    control?.send(ControlMessage.RequestKeyframe(lastGoodFrameId, requestId))
                } else {
                    control?.send(ControlMessage.RequestKeyframeScreen(lastGoodFrameId, requestId, screenIndex))
                }
            }
        }, object : MediaListener {
            override fun onVideoFrame(unit: VideoAccessUnit) = listener.onVideoFrame(unit)
            override fun onDepthFrame(frame: DepthFrame) = listener.onDepthFrame(frame)
            override fun onAudioPacket(packet: AudioPacket) = listener.onAudioPacket(packet)
            override fun onStats(stats: StreamStats) {
                _stats.value = stats
                listener.onStats(stats)
            }
            override fun onLinkState(state: MediaLinkState) {
                when (state) {
                    MediaLinkState.LIVE -> setState(SessionState.Streaming(hostInfo, streamInfo))
                    MediaLinkState.STALLED -> setState(SessionState.Reconnecting(hostInfo, streamInfo))
                    MediaLinkState.FAILED -> {
                        running.set(false)
                        end(EndReason.MediaTimeout, ByeReason.NORMAL)
                    }
                    MediaLinkState.WAITING -> Unit
                }
            }
        }, clockSync, log, clock.nowNs())

        init {
            isDaemon = true
        }

        override fun run() {
            val buf = ByteArray(2048)
            val packet = DatagramPacket(buf, buf.size)
            try {
                socket.soTimeout = 2
                var lastTick = Long.MIN_VALUE
                while (running.get()) {
                    try {
                        packet.setData(buf, 0, buf.size)
                        socket.receive(packet)
                        receiver.onDatagram(buf, 0, packet.length, clock.nowNs())
                    } catch (_: SocketTimeoutException) {
                    }
                    while (true) {
                        val idx = pendingDrops.poll() ?: break
                        receiver.dropSecondaryScreen(idx)
                    }
                    while (true) {
                        val idx = pendingResyncs.poll() ?: break
                        receiver.requestResync(idx)
                    }
                    val now = clock.nowNs()
                    if (lastTick == Long.MIN_VALUE || now - lastTick >= 2 * NS_PER_MS) {
                        lastTick = now
                        receiver.tick(now)
                    }
                }
            } catch (e: SocketException) {
                if (running.get()) endQuietly(EndReason.ConnectionLost("media socket: ${e.message}"))
            } catch (e: VirtualMachineError) {
                // Out of memory and the like: drop the stream and its buffers rather than the whole app. No
                // string building here, it may need the memory that just ran out.
                if (running.get()) endQuietly(MEDIA_FATAL)
            } catch (e: Throwable) {
                // Anything else, a listener that threw included, ends the session; nothing escapes this thread.
                if (running.get()) endQuietly(EndReason.ConnectionLost("media: ${e.javaClass.simpleName}: ${e.message}"))
            } finally {
                try {
                    receiver.close()
                } catch (_: Throwable) {
                }
                socket.close()
            }
        }

        private fun endQuietly(reason: EndReason) {
            running.set(false)
            try {
                end(reason, ByeReason.NORMAL)
            } catch (_: Throwable) {
            }
        }

        fun shutdown() {
            running.set(false)
            socket.close()
        }
    }
}
