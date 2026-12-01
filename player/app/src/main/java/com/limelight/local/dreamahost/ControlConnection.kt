package com.limelight.local.dreamahost

import java.io.IOException
import java.net.SocketTimeoutException
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference

/**
 * The control channel after the TLS handshake: one reader thread (frames → [onMessage]) and one writer
 * thread (bounded queue, pointer moves coalesced to ≤ 120/s, PING every second).
 *
 * [onMessage] and [onClosed] run on the reader thread. [onClosed] fires exactly once with the cause
 * (null for a local close).
 */
class ControlConnection(
    private val tls: TlsConnection,
    private val clock: MonotonicClock,
    private val clockSync: ClockSync,
    private val log: DreamaLog,
    private val onMessage: (ControlMessage) -> Unit,
    private val onClosed: (Throwable?) -> Unit,
    queueCapacity: Int = 256,
    private val pingIntervalNs: Long = NS_PER_S,
    private val pointerIntervalNs: Long = NS_PER_S / 120,
    private val peerSilenceLimitNs: Long = 10 * NS_PER_S,
) {
    private val queue = ArrayBlockingQueue<ControlMessage>(queueCapacity)
    private val pendingPointer = AtomicReference<ControlMessage?>(null)
    private val sendLock = Any()
    private val closing = AtomicBoolean(false)
    private val closedOnce = AtomicBoolean(false)
    @Volatile private var closeDeadlineNs = Long.MAX_VALUE
    @Volatile private var lastReceivedNs = clock.nowNs()
    @Volatile private var failure: Throwable? = null
    private var reader: Thread? = null
    private var writer: Thread? = null

    fun start() {
        tls.socket.soTimeout = 1000
        reader = Thread(::readLoop, "dreama-control-rx").apply { isDaemon = true; start() }
        writer = Thread(::writeLoop, "dreama-control-tx").apply { isDaemon = true; start() }
    }

    /**
     * Queues [msg]; returns false when the connection is closing or the queue is full.
     *
     * Ordering: at most one pointer move is pending outside the queue, and it is always logically *after*
     * everything queued (any other message first moves it into the queue), so the writer drains the queue
     * before sending it. Consecutive absolute moves replace each other, consecutive relative moves add up;
     * an absolute and a relative move never merge.
     */
    fun send(msg: ControlMessage): Boolean = synchronized(sendLock) {
        if (closing.get()) return false
        if (msg is ControlMessage.PointerMove || msg is ControlMessage.PointerMoveScreen ||
            msg is ControlMessage.PointerMoveRel
        ) return sendPointer(msg)
        // A coalesced pointer move must reach the Mac before a click or key that follows it.
        pendingPointer.getAndSet(null)?.let { queue.offer(it) }
        val ok = queue.offer(msg)
        if (!ok) log.warn("control queue full; dropped type 0x${Integer.toHexString(msg.type)}")
        ok
    }

    /** Called under [sendLock]; the writer may concurrently take the pending move with getAndSet. */
    private fun sendPointer(msg: ControlMessage): Boolean {
        val prev = pendingPointer.get()
        if (msg is ControlMessage.PointerMoveRel && prev is ControlMessage.PointerMoveRel) {
            val merged = ControlMessage.PointerMoveRel(
                (prev.dx + msg.dx).coerceIn(Short.MIN_VALUE.toInt(), Short.MAX_VALUE.toInt()),
                (prev.dy + msg.dy).coerceIn(Short.MIN_VALUE.toInt(), Short.MAX_VALUE.toInt()),
            )
            // If the writer took prev meanwhile, prev is on the wire and msg alone is pending.
            if (!pendingPointer.compareAndSet(prev, merged)) pendingPointer.set(msg)
            return true
        }
        if (prev != null && prev.javaClass != msg.javaClass) {
            // Different kinds keep their order: the older one goes through the queue.
            pendingPointer.getAndSet(null)?.let { if (!queue.offer(it)) return false }
        }
        pendingPointer.set(msg)
        return true
    }

    /**
     * Sends [farewell] (e.g. STOP_STREAM, BYE) after dropping queued messages, then closes. Never blocks; a stuck socket is
     * force-closed within about a second by the reader thread.
     */
    fun close(farewell: List<ControlMessage> = emptyList()) {
        synchronized(sendLock) {
            if (!closing.compareAndSet(false, true)) return
            queue.clear()
            pendingPointer.set(null)
            for (m in farewell) queue.offer(m)
            queue.offer(CLOSE_MARKER)
        }
        closeDeadlineNs = clock.nowNs() + NS_PER_S
    }

    val isOpen: Boolean get() = !closing.get()

    val remoteAddress: java.net.InetAddress get() = tls.socket.inetAddress

    private fun readLoop() {
        val decoder = ControlFrameDecoder()
        val buf = ByteArray(16 * 1024)
        val input = tls.socket.inputStream
        try {
            while (true) {
                val n = try {
                    input.read(buf)
                } catch (_: SocketTimeoutException) {
                    val now = clock.nowNs()
                    if (closing.get() && now >= closeDeadlineNs) break
                    if (!closing.get() && now - lastReceivedNs > peerSilenceLimitNs) {
                        throw IOException("control channel silent for ${(now - lastReceivedNs) / NS_PER_MS} ms")
                    }
                    continue
                }
                if (n < 0) {
                    if (closing.get()) break
                    throw IOException("control channel closed by peer")
                }
                lastReceivedNs = clock.nowNs()
                val messages = try {
                    decoder.feed(buf, 0, n)
                } catch (e: ProtocolException) {
                    close(listOf(ControlMessage.Bye(ByeReason.PROTOCOL_ERROR, "framing error")))
                    throw e
                }
                for (m in messages) {
                    if (m is ControlMessage.Unknown) continue
                    onMessage(m)
                }
            }
        } catch (e: Throwable) {
            if (!closing.get() || e is ProtocolException) failure = e
        } finally {
            // Give the writer a moment to put a queued BYE on the wire before the socket goes away.
            if (closing.get()) writer?.join(500)
            closeSocket()
            writer?.interrupt()
            if (closedOnce.compareAndSet(false, true)) onClosed(failure)
        }
    }

    private fun writeLoop() {
        val out = tls.socket.outputStream
        var lastPingNs = Long.MIN_VALUE
        var lastPointerNs = Long.MIN_VALUE
        try {
            while (true) {
                val now = clock.nowNs()
                if (!closing.get() && (lastPingNs == Long.MIN_VALUE || now - lastPingNs >= pingIntervalNs)) {
                    lastPingNs = now
                    val id = clockSync.newPing(now)
                    out.write(ControlCodec.frame(ControlMessage.Ping(id, now)))
                }
                // Queued messages precede the pending pointer move (see send), so drain them first.
                var msg = queue.poll()
                if (msg == null) {
                    if (pendingPointer.get() != null &&
                        (lastPointerNs == Long.MIN_VALUE || now - lastPointerNs >= pointerIntervalNs)) {
                        val pointer = pendingPointer.getAndSet(null)
                        if (pointer != null) {
                            lastPointerNs = now
                            out.write(ControlCodec.frame(pointer))
                            continue
                        }
                    }
                    val waitNs = if (pendingPointer.get() != null) {
                        pointerIntervalNs - (now - lastPointerNs)
                    } else {
                        pingIntervalNs - (now - lastPingNs)
                    }
                    msg = queue.poll(waitNs.coerceIn(NS_PER_MS, pingIntervalNs), TimeUnit.NANOSECONDS) ?: continue
                }
                if (msg === CLOSE_MARKER) break
                out.write(ControlCodec.frame(msg))
                if (msg is ControlMessage.Bye) {
                    out.flush(); break
                }
            }
            out.flush()
        } catch (_: InterruptedException) {
        } catch (e: IOException) {
            if (!closing.get()) {
                failure = e
                log.warn("control write failed: ${e.message}")
            }
        } finally {
            closeSocket()
        }
    }

    private fun closeSocket() {
        try {
            tls.socket.close()
        } catch (_: IOException) {
        }
    }

    /** Waits for both threads (tests and orderly teardown). */
    fun join(timeoutMs: Long) {
        reader?.join(timeoutMs)
        writer?.join(timeoutMs)
    }

    private companion object {
        val CLOSE_MARKER = ControlMessage.PairDone(0xFF)
    }
}
