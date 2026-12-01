package com.limelight.local.dreamahost

import java.io.IOException
import java.nio.charset.StandardCharsets

/**
 * Low-level helpers and constants shared by the Dreama Host wire codecs
 * (docs/specs/dreama-host-protocol.md). All integers are big-endian.
 * Unsigned 32-bit fields are carried as [Long] so callers never see negative ids.
 */
object DreamaProtocol {
    const val MAGIC: Long = 0x44524D48L // "DRMH"
    const val VERSION: Int = 1
    const val MINOR_VERSION: Int = 1
    /** Wire limit for u8 extraScreens / screenIndex; actual runtime limit comes from Mac + xr_swapchain_budget. */
    const val MAX_EXTRA_SCREENS_WIRE: Int = 255
    const val SERVICE_TYPE: String = "_dreama-host._tcp"
    const val DEFAULT_CONTROL_PORT: Int = 48100
    const val ALPN: String = "dreama-host/1"

    const val MAX_CONTROL_LENGTH: Int = 65536
    const val MAX_STRING_BYTES: Int = 256
    const val MAX_TEXT_BYTES: Int = 4096

    const val MEDIA_VERSION: Int = 1
    const val MEDIA_HEADER_BYTES: Int = 16
    const val GCM_TAG_BYTES: Int = 16
    const val MAX_DATAGRAM_BYTES: Int = 1400
    const val MAX_MEDIA_PLAINTEXT: Int = MAX_DATAGRAM_BYTES - MEDIA_HEADER_BYTES - GCM_TAG_BYTES // 1368
    const val FRAGMENT_HEADER_BYTES: Int = 32
    const val MAX_FRAGMENT_DATA: Int = 1336
    const val REPLAY_WINDOW: Int = 1024

    /** Nonce direction prefix for datagrams sent by the Mac. */
    const val DIRECTION_HOST_TO_HEADSET: Int = 1
    /** Nonce direction prefix for datagrams sent by the headset. */
    const val DIRECTION_HEADSET_TO_HOST: Int = 2

    const val PAIR_ROUNDS: Int = 20
    /** PAIR_READY.digits: the PIN is always six decimal digits (000000–999999 < 2^20). UI and session share it. */
    const val PIN_DIGITS: Int = 6
    const val PAIR_NONCE_BYTES: Int = 16
    const val PAIR_COMMIT_BYTES: Int = 32
    const val MEDIA_KEY_BYTES: Int = 32
    const val FINGERPRINT_BYTES: Int = 32
}

/** A violation of the wire contract. On the control channel this maps to `BYE(reason=3)`. */
class ProtocolException(message: String) : IOException(message)

/** Bounds-checked big-endian reader over a byte range. Every overrun throws [ProtocolException]. */
class ByteReader(private val buf: ByteArray, offset: Int = 0, length: Int = buf.size - offset) {
    private var pos = offset
    private val end = offset + length

    init {
        require(offset >= 0 && length >= 0 && offset + length <= buf.size) { "range out of bounds" }
    }

    val remaining: Int get() = end - pos
    val position: Int get() = pos

    private fun need(n: Int) {
        if (n < 0 || end - pos < n) throw ProtocolException("truncated: need $n, have ${end - pos}")
    }

    fun u8(): Int {
        need(1)
        return buf[pos++].toInt() and 0xFF
    }

    fun u16(): Int {
        need(2)
        val v = ((buf[pos].toInt() and 0xFF) shl 8) or (buf[pos + 1].toInt() and 0xFF)
        pos += 2
        return v
    }

    fun i16(): Int = u16().toShort().toInt()

    fun u32(): Long {
        need(4)
        var v = 0L
        for (i in 0 until 4) v = (v shl 8) or (buf[pos + i].toLong() and 0xFF)
        pos += 4
        return v
    }

    fun i32(): Int = u32().toInt()

    /** u64 as a signed Long; counters and monotonic timestamps stay far below 2^63. */
    fun u64(): Long {
        need(8)
        var v = 0L
        for (i in 0 until 8) v = (v shl 8) or (buf[pos + i].toLong() and 0xFF)
        pos += 8
        return v
    }

    fun f32(): Float = java.lang.Float.intBitsToFloat(i32())

    fun bytes(n: Int): ByteArray {
        need(n)
        val out = buf.copyOfRange(pos, pos + n)
        pos += n
        return out
    }

    /** u16 length + raw bytes. */
    fun lengthPrefixed(maxBytes: Int = DreamaProtocol.MAX_CONTROL_LENGTH): ByteArray {
        val n = u16()
        if (n > maxBytes) throw ProtocolException("byte string too long: $n > $maxBytes")
        return bytes(n)
    }

    /** u16 length + UTF-8. Over-long strings are a protocol error; malformed UTF-8 is replaced. */
    fun string(maxBytes: Int = DreamaProtocol.MAX_STRING_BYTES): String {
        val raw = lengthPrefixed(maxBytes)
        return String(raw, StandardCharsets.UTF_8)
    }

    fun skip(n: Int) {
        need(n)
        pos += n
    }

    fun rest(): ByteArray = bytes(remaining)
}

/** Growable big-endian writer. */
class ByteWriter(initialCapacity: Int = 64) {
    private var buf = ByteArray(initialCapacity.coerceAtLeast(16))
    private var len = 0

    val size: Int get() = len

    private fun ensure(n: Int) {
        if (len + n <= buf.size) return
        var cap = buf.size * 2
        while (cap < len + n) cap *= 2
        buf = buf.copyOf(cap)
    }

    fun u8(v: Int): ByteWriter {
        require(v in 0..0xFF) { "u8 out of range: $v" }
        ensure(1); buf[len++] = v.toByte(); return this
    }

    fun u16(v: Int): ByteWriter {
        require(v in 0..0xFFFF) { "u16 out of range: $v" }
        ensure(2)
        buf[len++] = (v ushr 8).toByte(); buf[len++] = v.toByte()
        return this
    }

    fun i16(v: Int): ByteWriter {
        require(v in Short.MIN_VALUE..Short.MAX_VALUE) { "i16 out of range: $v" }
        return u16(v and 0xFFFF)
    }

    fun u32(v: Long): ByteWriter {
        require(v in 0..0xFFFF_FFFFL) { "u32 out of range: $v" }
        ensure(4)
        for (shift in intArrayOf(24, 16, 8, 0)) buf[len++] = (v ushr shift).toByte()
        return this
    }

    fun i32(v: Int): ByteWriter = u32(v.toLong() and 0xFFFF_FFFFL)

    fun u64(v: Long): ByteWriter {
        ensure(8)
        for (shift in 56 downTo 0 step 8) buf[len++] = (v ushr shift).toByte()
        return this
    }

    fun f32(v: Float): ByteWriter = i32(java.lang.Float.floatToRawIntBits(v))

    fun raw(b: ByteArray, off: Int = 0, n: Int = b.size - off): ByteWriter {
        ensure(n); System.arraycopy(b, off, buf, len, n); len += n; return this
    }

    fun lengthPrefixed(b: ByteArray): ByteWriter {
        u16(b.size); return raw(b)
    }

    /** Writes a u16-length UTF-8 string; throws if it exceeds [maxBytes] (callers truncate first). */
    fun string(s: String, maxBytes: Int = DreamaProtocol.MAX_STRING_BYTES): ByteWriter {
        val b = s.toByteArray(StandardCharsets.UTF_8)
        require(b.size <= maxBytes) { "string too long: ${b.size} > $maxBytes" }
        return lengthPrefixed(b)
    }

    fun toByteArray(): ByteArray = buf.copyOf(len)
}

internal object Utf8 {
    /** Truncates [s] to at most [maxBytes] UTF-8 bytes without splitting a code point. */
    fun truncate(s: String, maxBytes: Int): String = split(s, maxBytes).firstOrNull() ?: ""

    /** Splits [s] into chunks of at most [maxBytes] UTF-8 bytes on code point boundaries. */
    fun split(s: String, maxBytes: Int): List<String> {
        require(maxBytes >= 4)
        val out = ArrayList<String>()
        val sb = StringBuilder()
        var bytes = 0
        var i = 0
        while (i < s.length) {
            val cp = s.codePointAt(i)
            val n = Character.charCount(cp)
            val cpBytes = when {
                cp < 0x80 -> 1
                cp < 0x800 -> 2
                cp < 0x10000 -> 3
                else -> 4
            }
            if (bytes + cpBytes > maxBytes) {
                out.add(sb.toString()); sb.setLength(0); bytes = 0
            }
            sb.appendCodePoint(cp)
            bytes += cpBytes
            i += n
        }
        if (sb.isNotEmpty()) out.add(sb.toString())
        return out
    }
}

/** Lower-case hex helpers; fingerprints are logged with their first 16 hex characters only. */
object Hex {
    private val DIGITS = "0123456789abcdef".toCharArray()

    fun encode(b: ByteArray): String {
        val sb = StringBuilder(b.size * 2)
        for (x in b) {
            sb.append(DIGITS[(x.toInt() ushr 4) and 0xF]); sb.append(DIGITS[x.toInt() and 0xF])
        }
        return sb.toString()
    }

    fun decode(s: String): ByteArray {
        val clean = s.filter { !it.isWhitespace() }
        require(clean.length % 2 == 0) { "odd hex length" }
        return ByteArray(clean.length / 2) { i ->
            ((Character.digit(clean[2 * i], 16) shl 4) or Character.digit(clean[2 * i + 1], 16)).toByte()
        }
    }

    fun shortFingerprint(fp: ByteArray): String = encode(fp).take(16)
}
