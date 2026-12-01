package com.limelight.local.dreamahost

import javax.crypto.AEADBadTagException
import javax.crypto.Cipher
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

object MediaType {
    const val VIDEO = 0x01
    const val DEPTH = 0x02
    const val AUDIO = 0x03
    const val FEC = 0x04
    const val UDP_PONG = 0x05
    const val UDP_HELLO = 0x10
    const val NACK = 0x11
    const val FEEDBACK = 0x12
    const val KEYFRAME_REQUEST = 0x13
    const val UDP_PING = 0x14
    const val NACK_SCREEN = 0x15
    const val KEYFRAME_REQUEST_SCREEN = 0x16
}

/** A decrypted, authenticated, non-replayed media datagram. */
class MediaPacket(val type: Int, val counter: Long, val payload: ByteArray)

/** Why [MediaOpener.open] dropped a datagram (counted for diagnostics only). */
enum class MediaDrop { MALFORMED, WRONG_SESSION, REPLAY, AUTH_FAILED }

/**
 * 1024-packet sliding anti-replay window over u64 counters (counters start at 1).
 * [check] is side-effect free so it can run before decryption; [commit] runs after authentication.
 */
class ReplayWindow(private val size: Int = DreamaProtocol.REPLAY_WINDOW) {
    private val bits = LongArray((size + 63) / 64)
    private var highest = 0L

    fun check(counter: Long): Boolean {
        if (counter <= 0) return false
        if (counter > highest) return true
        val age = highest - counter
        if (age >= size) return false
        return !bit(counter)
    }

    fun commit(counter: Long) {
        if (counter > highest) {
            val shift = counter - highest
            if (shift >= size) {
                bits.fill(0)
            } else {
                var c = highest + 1
                while (c < counter) {
                    clear(c); c++
                }
            }
            highest = counter
        }
        set(counter)
    }

    private fun index(c: Long): Int = (c % size).toInt()
    private fun bit(c: Long): Boolean = (bits[index(c) ushr 6] ushr (index(c) and 63)) and 1L != 0L
    private fun set(c: Long) {
        bits[index(c) ushr 6] = bits[index(c) ushr 6] or (1L shl (index(c) and 63))
    }
    private fun clear(c: Long) {
        bits[index(c) ushr 6] = bits[index(c) ushr 6] and (1L shl (index(c) and 63)).inv()
    }
}

private fun nonce(direction: Int, counter: Long): ByteArray =
    ByteWriter(12).u32(direction.toLong()).u64(counter).toByteArray()

private fun aesKey(key: ByteArray): SecretKeySpec {
    require(key.size == DreamaProtocol.MEDIA_KEY_BYTES) { "media key must be 32 bytes" }
    return SecretKeySpec(key, "AES")
}

/**
 * Seals outgoing media datagrams: header ‖ AES-256-GCM(payload) ‖ tag, nonce = u32 direction ‖ u64 counter,
 * AAD = the 16-byte header. The counter starts at 1 and increments for every packet. Not thread-safe.
 */
class MediaSealer(key: ByteArray, private val sessionId: Long, private val direction: Int) {
    private val keySpec = aesKey(key)
    private val cipher: Cipher = Cipher.getInstance("AES/GCM/NoPadding")
    private var counter = 0L

    val lastCounter: Long get() = counter

    fun seal(type: Int, payload: ByteArray): ByteArray {
        require(payload.size <= DreamaProtocol.MAX_MEDIA_PLAINTEXT) { "media payload too large: ${payload.size}" }
        counter++
        return sealWithCounter(type, payload, counter)
    }

    /** Explicit counter; used by test vectors and by tests that replay or reorder. */
    fun sealWithCounter(type: Int, payload: ByteArray, counter: Long): ByteArray {
        val header = ByteWriter(16).u8(DreamaProtocol.MEDIA_VERSION).u8(type).u16(0).u32(sessionId).u64(counter)
            .toByteArray()
        cipher.init(Cipher.ENCRYPT_MODE, keySpec, GCMParameterSpec(128, nonce(direction, counter)))
        cipher.updateAAD(header)
        val ct = cipher.doFinal(payload)
        val out = ByteArray(16 + ct.size)
        System.arraycopy(header, 0, out, 0, 16)
        System.arraycopy(ct, 0, out, 16, ct.size)
        return out
    }
}

/**
 * Opens incoming media datagrams. Checks version and sessionId before any decryption, rejects datagrams
 * over 1400 bytes, authenticates, then applies the replay window. Not thread-safe.
 */
class MediaOpener(key: ByteArray, private val sessionId: Long, private val direction: Int) {
    private val keySpec = aesKey(key)
    private val cipher: Cipher = Cipher.getInstance("AES/GCM/NoPadding")
    private val replay = ReplayWindow()

    var lastDrop: MediaDrop? = null
        private set
    var dropCount = 0L
        private set

    fun open(buf: ByteArray, off: Int, len: Int): MediaPacket? {
        if (len < DreamaProtocol.MEDIA_HEADER_BYTES + DreamaProtocol.GCM_TAG_BYTES ||
            len > DreamaProtocol.MAX_DATAGRAM_BYTES
        ) return drop(MediaDrop.MALFORMED)
        val r = ByteReader(buf, off, DreamaProtocol.MEDIA_HEADER_BYTES)
        val version = r.u8()
        val type = r.u8()
        r.u16() // flags: 0 in v1, ignored on receipt
        val sid = r.u32()
        val counter = r.u64()
        if (version != DreamaProtocol.MEDIA_VERSION) return drop(MediaDrop.MALFORMED)
        if (sid != sessionId) return drop(MediaDrop.WRONG_SESSION)
        if (!replay.check(counter)) return drop(MediaDrop.REPLAY)
        val plain = try {
            cipher.init(Cipher.DECRYPT_MODE, keySpec, GCMParameterSpec(128, nonce(direction, counter)))
            cipher.updateAAD(buf, off, DreamaProtocol.MEDIA_HEADER_BYTES)
            cipher.doFinal(buf, off + DreamaProtocol.MEDIA_HEADER_BYTES, len - DreamaProtocol.MEDIA_HEADER_BYTES)
        } catch (_: AEADBadTagException) {
            return drop(MediaDrop.AUTH_FAILED)
        } catch (_: java.security.GeneralSecurityException) {
            return drop(MediaDrop.AUTH_FAILED)
        }
        replay.commit(counter)
        lastDrop = null
        return MediaPacket(type, counter, plain)
    }

    private fun drop(reason: MediaDrop): MediaPacket? {
        lastDrop = reason
        dropCount++
        return null
    }
}

// ---------------------------------------------------------------------------------------------
// Payload codecs
// ---------------------------------------------------------------------------------------------

/** The 32-byte header that precedes every VIDEO and DEPTH fragment, plus its data. */
class Fragment(
    val streamSeq: Long,
    val frameId: Long,
    val fragIndex: Int,
    val fragCount: Int,
    val frameFlags: Int,
    val captureTimeNs: Long,
    val hostDelayUs: Long,
    val frameSize: Long,
    val data: ByteArray,
    val dataOffset: Int,
    val dataLength: Int,
    val screenIndex: Int = 0,
) {
    val isKeyframe get() = frameFlags and FLAG_KEYFRAME != 0
    val isRetransmit get() = frameFlags and FLAG_RETRANSMIT != 0
    val hasParameterSets get() = frameFlags and FLAG_PARAMETER_SETS != 0
    val expectsDepth get() = frameFlags and FLAG_HAS_DEPTH != 0

    /** Bytes per fragment except the last: ceil(frameSize / fragCount). */
    val chunkSize: Long get() = (frameSize + fragCount - 1) / fragCount

    fun encode(): ByteArray = ByteWriter(DreamaProtocol.FRAGMENT_HEADER_BYTES + dataLength)
        .u32(streamSeq).u32(frameId).u16(fragIndex).u16(fragCount).u8(frameFlags).u8(screenIndex).u16(0)
        .u64(captureTimeNs).u32(hostDelayUs).u32(frameSize).raw(data, dataOffset, dataLength)
        .toByteArray()

    companion object {
        const val FLAG_KEYFRAME = 1
        const val FLAG_RETRANSMIT = 2
        const val FLAG_PARAMETER_SETS = 4
        const val FLAG_HAS_DEPTH = 8

        /**
         * Parses and validates a fragment. Rejects: fragCount 0, fragIndex ≥ fragCount, data over 1336 bytes,
         * empty fragments, and data sizes that contradict `ceil(frameSize / fragCount)` (non-last) or the
         * remainder (last).
         */
        fun decode(payload: ByteArray): Fragment {
            val r = ByteReader(payload)
            val seq = r.u32()
            val frameId = r.u32()
            val index = r.u16()
            val count = r.u16()
            val flags = r.u8()
            val screenIndex = r.u8(); r.u16()
            val capture = r.u64()
            val hostDelay = r.u32()
            val size = r.u32()
            val dataLen = r.remaining
            if (count == 0 || index >= count) throw ProtocolException("bad fragment index $index/$count")
            if (dataLen > DreamaProtocol.MAX_FRAGMENT_DATA) throw ProtocolException("fragment data $dataLen")
            val chunk = (size + count - 1) / count
            val expected = if (index < count - 1) chunk else size - chunk * (count - 1)
            if (expected <= 0 || expected > DreamaProtocol.MAX_FRAGMENT_DATA || dataLen.toLong() != expected) {
                throw ProtocolException("fragment size $dataLen != $expected (frame $size in $count)")
            }
            return Fragment(seq, frameId, index, count, flags, capture, hostDelay, size, payload, r.position, dataLen,
                screenIndex)
        }
    }
}

class AudioPayload(val streamSeq: Long, val captureTimeNs: Long, val samples: Int, val data: ByteArray) {
    fun encode(): ByteArray = ByteWriter(14 + data.size).u32(streamSeq).u64(captureTimeNs).u16(samples).raw(data)
        .toByteArray()

    companion object {
        fun decode(p: ByteArray): AudioPayload {
            val r = ByteReader(p)
            return AudioPayload(r.u32(), r.u64(), r.u16(), r.rest())
        }
    }
}

object UdpHello {
    fun encode(sessionId: Long): ByteArray = ByteWriter(4).u32(sessionId).toByteArray()
    fun decode(p: ByteArray): Long = ByteReader(p).u32()
}

/** One missing range `firstSeq .. firstSeq + n − 1`. */
data class NackRange(val firstSeq: Long, val n: Int)

class NackPayload(val stream: Int, val ranges: List<NackRange>, val screenIndex: Int = 0) {
    init {
        require(stream == STREAM_VIDEO || stream == STREAM_DEPTH)
        require(ranges.size in 1..MAX_RANGES) { "NACK needs 1..64 ranges" }
    }

    /** v1 NACK payload (screen 0). */
    fun encode(): ByteArray {
        val w = ByteWriter(2 + ranges.size * 6).u8(stream).u8(ranges.size)
        for (r in ranges) w.u32(r.firstSeq).u16(r.n)
        return w.toByteArray()
    }

    /** v1.1 NACK_SCREEN payload (carries screenIndex). */
    fun encodeWithScreen(): ByteArray {
        val w = ByteWriter(3 + ranges.size * 6).u8(stream).u8(screenIndex).u8(ranges.size)
        for (r in ranges) w.u32(r.firstSeq).u16(r.n)
        return w.toByteArray()
    }

    companion object {
        const val STREAM_VIDEO = 1
        const val STREAM_DEPTH = 2
        const val MAX_RANGES = 64

        fun decode(p: ByteArray): NackPayload {
            val r = ByteReader(p)
            val stream = r.u8()
            val count = r.u8()
            if (count !in 1..MAX_RANGES) throw ProtocolException("NACK count $count")
            if (stream != STREAM_VIDEO && stream != STREAM_DEPTH) throw ProtocolException("NACK stream $stream")
            return NackPayload(stream, List(count) { NackRange(r.u32(), r.u16()) })
        }

        fun decodeWithScreen(p: ByteArray): NackPayload {
            val r = ByteReader(p)
            val stream = r.u8()
            val screenIndex = r.u8()
            val count = r.u8()
            if (count !in 1..MAX_RANGES) throw ProtocolException("NACK_SCREEN count $count")
            if (stream != STREAM_VIDEO && stream != STREAM_DEPTH) throw ProtocolException("NACK_SCREEN stream $stream")
            return NackPayload(stream, List(count) { NackRange(r.u32(), r.u16()) }, screenIndex)
        }
    }
}

data class FeedbackPayload(
    val highestVideoSeq: Long,
    val videoReceived: Long,
    val videoLost: Long,
    val lastDecodedFrameId: Long,
    val framesDropped: Long,
    val queueDelayUs: Int,
    val receiveKbps: Long,
) {
    fun encode(): ByteArray = ByteWriter(32)
        .u32(highestVideoSeq and MASK32).u32(videoReceived and MASK32).u32(videoLost and MASK32)
        .u32(lastDecodedFrameId and MASK32).u32(framesDropped and MASK32).i32(queueDelayUs)
        .u32(receiveKbps.coerceIn(0, MASK32)).u32(0)
        .toByteArray()

    companion object {
        private const val MASK32 = 0xFFFF_FFFFL

        fun decode(p: ByteArray): FeedbackPayload {
            if (p.size < 32) throw ProtocolException("FEEDBACK ${p.size} < 32")
            val r = ByteReader(p)
            return FeedbackPayload(r.u32(), r.u32(), r.u32(), r.u32(), r.u32(), r.i32(), r.u32())
        }
    }
}

data class KeyframeRequestPayload(val lastGoodFrameId: Long, val requestId: Long, val screenIndex: Int = 0) {
    /** v1 KEYFRAME_REQUEST payload (screen 0). */
    fun encode(): ByteArray = ByteWriter(8).u32(lastGoodFrameId).u32(requestId).toByteArray()

    /** v1.1 KEYFRAME_REQUEST_SCREEN payload (carries screenIndex). */
    fun encodeWithScreen(): ByteArray = ByteWriter(9).u32(lastGoodFrameId).u32(requestId).u8(screenIndex).toByteArray()

    companion object {
        fun decode(p: ByteArray): KeyframeRequestPayload {
            val r = ByteReader(p)
            return KeyframeRequestPayload(r.u32(), r.u32())
        }

        fun decodeWithScreen(p: ByteArray): KeyframeRequestPayload {
            val r = ByteReader(p)
            return KeyframeRequestPayload(r.u32(), r.u32(), r.u8())
        }
    }
}

/** UDP_PING / UDP_PONG share their layouts with control PING / PONG. */
object UdpPingCodec {
    fun encodePing(id: Long, t0: Long): ByteArray = ByteWriter(12).u32(id).u64(t0).toByteArray()

    fun decodePing(p: ByteArray): ControlMessage.Ping {
        val r = ByteReader(p)
        return ControlMessage.Ping(r.u32(), r.u64())
    }

    fun encodePong(id: Long, t0: Long, t1: Long, t2: Long): ByteArray =
        ByteWriter(28).u32(id).u64(t0).u64(t1).u64(t2).toByteArray()

    fun decodePong(p: ByteArray): ControlMessage.Pong {
        val r = ByteReader(p)
        return ControlMessage.Pong(r.u32(), r.u64(), r.u64(), r.u64())
    }
}
