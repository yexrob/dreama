package com.limelight.local.dreamahost.app

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.view.Surface
import com.limelight.LimeLog
import com.limelight.local.dreamahost.AnnexB
import com.limelight.local.dreamahost.CodecInputSlots
import com.limelight.local.dreamahost.FramePtsMap
import com.limelight.local.dreamahost.VideoAccessUnit
import com.limelight.local.dreamahost.VideoFrameLog
import java.nio.ByteBuffer
import java.util.Locale
import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

/**
 * The Mac's picture: Annex B access units into a MediaCodec decoder that draws into the renderer's input
 * surface.
 *
 * - The codec runs asynchronously; its callbacks live on their own thread. [feed] is called on the session's
 *   media thread and never waits: it takes an input buffer the codec has already offered, or drops the
 *   frame, waits for the next keyframe and asks for one ([onNeedKeyframe]).
 * - The decoder is (re)started from the parameter sets of an IDR frame, so a size or codec change restarts it.
 * - Every frame gets presentationTimeUs from [ptsMap]; the output side tells the renderer that time just
 *   before releasing the buffer to the surface, so the render thread maps the latched picture back to its
 *   frameId exactly (FrameMetadataMatcher pass 2: surface timestamp = pts × 1000).
 */
class HostVideoDecoder(
    private val surface: Surface,
    private val hevc: Boolean,
    private val ptsMap: FramePtsMap,
    private val frames: VideoFrameLog,
    private val onFrameShown: (presentationTimeUs: Long, releaseNs: Long) -> Unit,
    private val onNeedKeyframe: () -> Unit,
    private val onPictureSize: (Int, Int) -> Unit = { _, _ -> },
    private val tagLabel: String = "primary",
    private val onStartFailed: ((Exception) -> Unit)? = null,
) {
    private val mime = if (hevc) MediaFormat.MIMETYPE_VIDEO_HEVC else MediaFormat.MIMETYPE_VIDEO_AVC
    private val callbackThread = HandlerThread("dreama-host-decode-$tagLabel").apply { start() }
    private val handler = Handler(callbackThread.looper)
    private val lock = ReentrantLock()

    // Under lock
    private var codec: MediaCodec? = null
    private var config: AnnexB.ParameterSets? = null
    @Volatile private var generation = 0
    private var restarts = 0
    @Volatile private var closed = false

    // Input buffer indices of the current codec only; an index never carries over to a restarted codec.
    private val freeInputs = CodecInputSlots()
    // Under lock: units held while a just-started codec has no input buffer yet
    private val starting = ArrayDeque<VideoAccessUnit>()
    private var startedAtFrames = -1L
    @Volatile private var failedGeneration = -1
    @Volatile private var failedError: Exception? = null
    @Volatile private var needKeyframe = true
    private var width = 1920
    private var height = 1080

    val queued = AtomicLong()
    val dropped = AtomicLong()
    val rendered = AtomicLong()
    @Volatile var codecName: String = ""
        private set

    fun setStreamSize(w: Int, h: Int) {
        if (w > 0 && h > 0) {
            width = w
            height = h
        }
    }

    /** Media thread: one access unit. Never waits for the codec. */
    fun feed(unit: VideoAccessUnit) {
        if (closed) return
        lock.withLock {
            if (closed) return
            if (failedGeneration == generation && codec != null) failedLocked("codec", failedError)
            if (unit.keyframe && unit.hasParameterSets) {
                val ps = AnnexB.parameterSets(unit.data, hevc)
                if (ps != null && (codec == null || !ps.sameAs(config))) {
                    stopLocked()
                    restarts = 0
                    startLocked(ps)
                }
            }
            val mc = codec
            if (mc == null) {
                dropped.incrementAndGet()
                return
            }
            if (needKeyframe && !unit.keyframe && starting.isEmpty()) {
                dropped.incrementAndGet()
                return
            }
            // Just after a start the codec has not offered its input buffers yet: hold the first few units
            // (the keyframe that started it and what follows) instead of dropping them.
            if (starting.isNotEmpty() || (freeInputs.isEmpty() && startedAtFrames == queued.get())) {
                if (starting.size >= START_HOLD) {
                    starting.clear()
                    dropLocked(unit)
                    return
                }
                starting.addLast(unit)
                while (starting.isNotEmpty() && freeInputs.isNotEmpty()) {
                    if (!queueLocked(mc, starting.removeFirst())) {
                        starting.clear()
                        return
                    }
                }
                return
            }
            queueLocked(mc, unit)
        }
    }

    /** Queues [unit] into a free input buffer, or drops it; false when the codec failed. */
    private fun queueLocked(mc: MediaCodec, unit: VideoAccessUnit): Boolean {
        if (needKeyframe && !unit.keyframe) {
            dropped.incrementAndGet()
            return true
        }
        val index = freeInputs.poll()
        if (index == null) {
            // The decoder is behind: drop rather than wait, and restart from the next keyframe.
            dropLocked(unit)
            return true
        }
        try {
            val buf = mc.getInputBuffer(index)
            val pts = ptsMap.ptsUs(unit.frameId)
            if (buf == null || unit.data.size > buf.capacity()) {
                mc.queueInputBuffer(index, 0, 0, pts, 0)
                dropLocked(unit)
                return true
            }
            buf.clear()
            buf.put(unit.data)
            frames.onQueued(unit.frameId, unit.hasDepth, System.nanoTime())
            mc.queueInputBuffer(index, 0, unit.data.size, pts,
                if (unit.keyframe) MediaCodec.BUFFER_FLAG_KEY_FRAME else 0)
            queued.incrementAndGet()
            if (unit.keyframe) needKeyframe = false
            return true
        } catch (e: IllegalStateException) {
            failedLocked("queue", e)
            return false
        }
    }

    private fun dropLocked(unit: VideoAccessUnit) {
        dropped.incrementAndGet()
        if (!needKeyframe || unit.keyframe) {
            needKeyframe = true
            onNeedKeyframe()
        }
    }

    /** Drops the decoder; the next IDR with parameter sets starts a new one (reconnect). */
    fun reset() {
        lock.withLock {
            stopLocked()
            needKeyframe = true
        }
    }

    fun release() {
        closed = true
        lock.withLock {
            stopLocked()
        }
        callbackThread.quitSafely()
    }

    private fun startLocked(ps: AnnexB.ParameterSets) {
        val f = MediaFormat.createVideoFormat(mime, width, height)
        f.setByteBuffer("csd-0", ByteBuffer.wrap(ps.csd0))
        ps.csd1?.let { f.setByteBuffer("csd-1", ByteBuffer.wrap(it)) }
        f.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, MAX_INPUT)
        f.setInteger(MediaFormat.KEY_PRIORITY, 0)
        var mc: MediaCodec? = null
        val gen = ++generation
        freeInputs.restart(gen)
        try {
            mc = MediaCodec.createDecoderByType(mime)
            if (Build.VERSION.SDK_INT >= 30 && lowLatency(mc)) {
                f.setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
            }
            mc.setCallback(Callback(gen), handler)
            mc.configure(f, surface, null, 0)
            mc.start()
        } catch (e: Exception) {
            LimeLog.severe("depth3d: dreama-host: decoder[$tagLabel] $mime ${width}x$height did not start: $e")
            mc?.release()
            // Anything the released codec offered before it failed is not ours to use.
            freeInputs.restart(++generation)
            onStartFailed?.invoke(e)
            return
        }
        codecName = mc.name
        startedAtFrames = queued.get()
        LimeLog.info("depth3d: dreama-host: decoder[$tagLabel] ${mc.name} for $mime ${width}x$height")
        codec = mc
        config = ps
        needKeyframe = true
    }

    private fun lowLatency(mc: MediaCodec): Boolean = try {
        mc.codecInfo.getCapabilitiesForType(mime)
            .isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency)
    } catch (_: RuntimeException) {
        false
    }

    private fun stopLocked() {
        val mc = codec ?: return
        freeInputs.restart(++generation)
        codec = null
        config = null
        starting.clear()
        try {
            mc.stop()
        } catch (_: RuntimeException) {
        }
        mc.release()
        LimeLog.info("depth3d: dreama-host: decoder[$tagLabel] stopped after ${queued.get()} frames, ${dropped.get()} dropped")
    }

    private fun failedLocked(where: String, e: Exception?) {
        LimeLog.warning("depth3d: dreama-host: decoder[$tagLabel] failed ($where): $e")
        val ps = config
        stopLocked()
        if (ps != null && restarts++ < MAX_RESTARTS) {
            startLocked(ps)
        } else if (ps != null) {
            onStartFailed?.invoke(e ?: IllegalStateException("decoder[$tagLabel] failed after $MAX_RESTARTS restarts"))
        }
        needKeyframe = true
        onNeedKeyframe()
    }

    private inner class Callback(private val gen: Int) : MediaCodec.Callback() {
        private fun current() = generation == gen && !closed

        override fun onInputBufferAvailable(mc: MediaCodec, index: Int) {
            // offer() re-checks the generation under the slots' lock: a stop/start that ran since current()
            // (on the media thread) makes it refuse the old codec's index.
            if (!current() || !freeInputs.offer(gen, index)) return
            // Units held at start go in as soon as buffers appear (the screen may be still, so no next feed
            // may come for a while). Only tryLock: stop() runs under the lock and must not wait for us.
            if (starting.isNotEmpty() && lock.tryLock()) {
                try {
                    val c = codec
                    if (current() && c != null) {
                        while (starting.isNotEmpty() && freeInputs.isNotEmpty()) {
                            if (!queueLocked(c, starting.removeFirst())) {
                                starting.clear()
                                break
                            }
                        }
                    }
                } finally {
                    lock.unlock()
                }
            }
        }

        override fun onOutputBufferAvailable(mc: MediaCodec, index: Int, info: MediaCodec.BufferInfo) {
            if (!current()) return
            try {
                val render = (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM) == 0
                if (render) {
                    val now = System.nanoTime()
                    ptsMap.frameIdOf(info.presentationTimeUs)?.let { frames.onShown(it, now) }
                    onFrameShown(info.presentationTimeUs, now)
                    rendered.incrementAndGet()
                }
                mc.releaseOutputBuffer(index, render)
            } catch (e: IllegalStateException) {
                // Stopped under us; the next start gets fresh buffers.
            }
        }

        override fun onError(mc: MediaCodec, e: MediaCodec.CodecException) {
            // Handled on the media thread's next feed: never take the lock here, since stop() runs under it.
            if (current()) {
                failedError = e
                failedGeneration = gen
            }
        }

        override fun onOutputFormatChanged(mc: MediaCodec, format: MediaFormat) {
            if (!current()) return
            var w = format.getInteger(MediaFormat.KEY_WIDTH)
            var h = format.getInteger(MediaFormat.KEY_HEIGHT)
            if (format.containsKey("crop-left") && format.containsKey("crop-right")) {
                w = format.getInteger("crop-right") - format.getInteger("crop-left") + 1
            }
            if (format.containsKey("crop-top") && format.containsKey("crop-bottom")) {
                h = format.getInteger("crop-bottom") - format.getInteger("crop-top") + 1
            }
            LimeLog.info("depth3d: dreama-host: picture ${w}x$h")
            onPictureSize(w, h)
        }
    }

    companion object {
        private const val MAX_INPUT = 4 * 1024 * 1024
        private const val MAX_RESTARTS = 3
        private const val START_HOLD = 4

        /** Which decoders this headset has (hardware video, any audio). */
        fun probe(): com.limelight.local.dreamahost.DecoderSupport {
            var hevc = false
            var h264 = false
            var opus = false
            var aac = false
            try {
                for (info in MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos) {
                    if (info.isEncoder) continue
                    val name = info.name.lowercase(Locale.ROOT)
                    val software = name.startsWith("omx.google.") || name.startsWith("c2.android.")
                    for (type in info.supportedTypes) {
                        when {
                            type.equals(MediaFormat.MIMETYPE_VIDEO_HEVC, true) && !software -> hevc = true
                            type.equals(MediaFormat.MIMETYPE_VIDEO_AVC, true) && !software -> h264 = true
                            type.equals(MediaFormat.MIMETYPE_AUDIO_OPUS, true) -> opus = true
                            type.equals(MediaFormat.MIMETYPE_AUDIO_AAC, true) -> aac = true
                        }
                    }
                }
            } catch (e: RuntimeException) {
                LimeLog.warning("depth3d: dreama-host: codec list: $e")
                return com.limelight.local.dreamahost.DecoderSupport(hevc = true, h264 = true, opus = false,
                    aacLc = true, aacEld = false)
            }
            // AAC-ELD needs the platform decoder's ELD profile; offer LC only to stay on the safe side.
            return com.limelight.local.dreamahost.DecoderSupport(hevc, h264, opus, aacLc = aac, aacEld = false)
        }
    }
}
