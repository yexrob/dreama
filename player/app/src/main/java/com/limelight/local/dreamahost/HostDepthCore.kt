package com.limelight.local.dreamahost

/**
 * The on-device model as [HostDepthCore] sees it: loaded on first use (on the depth thread), then run for
 * the frame staged in the current pair, writing its map into `out` (map size, larger = nearer).
 */
interface LocalDepthModel {
    /** Loads the model if it is not loaded yet; false when it cannot be. Called on the depth thread. */
    fun ensureLoaded(): Boolean
    fun run(out: FloatArray): Boolean
    val loaded: Boolean
}

/** Which source produced the last map. Read by the stats overlay. */
enum class DepthShown { NONE, MAC, DEVICE, CROSSFADE, DEVICE_LOADING }

/**
 * Picks and builds the depth map for the frame the renderer captured (spec "头显的深度回退"):
 *
 * - The frame is identified by its presentation time ([FramePtsMap]); its own depth (same frameId) is used
 *   when present. When the frame announced one (frameFlags.bit3) and it has been on screen for less than
 *   [waitNs], the depth thread waits for it; otherwise the newest depth with frameId ≤ the frame is used.
 *   Never a newer one.
 * - [HostDepthHealth] decides Mac vs on-device. The on-device model is loaded the first time it is needed;
 *   while it loads no map is produced, so the renderer keeps the last Mac map. Once loaded it stays loaded.
 * - Each switch crossfades over 400 ms ([DepthCrossfade]) from the first map the new source produces.
 *
 * - Live gated mode (逐帧): the renderer holds each frame that announced a depth until [depthState] says
 *   it is here, then asks for exactly that frame's map (`gated` = true): no wait, no older depth.
 *
 * All methods except the volatile setters, [onDepthFrame], [tickHealth], [frameNeedsDepth] and
 * [depthState] run on the depth thread. Health is shared under a lock: in gated mode the depth thread only
 * runs when a depth has come, so a silent Mac is noticed by [tickHealth] from a ticker instead.
 */
class HostDepthCore(
    val mapWidth: Int,
    val mapHeight: Int,
    private val ptsMap: FramePtsMap,
    private val frames: VideoFrameLog,
    val ring: DepthFrameRing = DepthFrameRing(),
    private val health: HostDepthHealth = HostDepthHealth(),
    private val clock: MonotonicClock = MonotonicClock.SYSTEM,
    private val waitNs: Long = 20 * NS_PER_MS,
    private val sleepNs: (Long) -> Unit = { ns -> Thread.sleep(ns / NS_PER_MS, (ns % NS_PER_MS).toInt()) },
) {
    init {
        require(mapWidth > 0 && mapHeight > 0)
    }

    // Set from other threads, applied to [health] at the next estimate.
    @Volatile var depthRequested: Boolean = true
    @Volatile var connected: Boolean = true
    @Volatile var hostModelAvailable: Boolean = true
    @Volatile var cancelled: () -> Boolean = { false }

    @Volatile var shown: DepthShown = DepthShown.NONE
        private set
    @Volatile var lastEstimateNs: Long = 0
        private set
    /** Displayed frameId minus the depth's frameId for the last Mac map (0 = exact). */
    @Volatile var lastHostLagFrames: Long = -1
        private set
    @Volatile var lastBuildMs: Float = 0f
        private set
    val source: HostDepthHealth.Source get() = synchronized(healthLock) { health.source }

    private val healthLock = Any()
    private var appliedRequested: Boolean? = null
    private var appliedConnected = true
    private val crossfade = DepthCrossfade()
    @Volatile private var fadePending = false
    @Volatile private var fadeFromSource: HostDepthHealth.Source? = null
    private var lastHostFrameId = Long.MIN_VALUE
    private var lastOutValid = false

    private val hostMap = FloatArray(mapWidth * mapHeight)
    private val localMap = FloatArray(mapWidth * mapHeight)
    private val lastOut = FloatArray(mapWidth * mapHeight)
    private val lut = FloatArray(256)

    /** Media thread: a Mac depth frame arrived. */
    fun onDepthFrame(frame: DepthFrame) {
        if (frame.width <= 0 || frame.height <= 0 || frame.q.size != frame.width * frame.height) {
            return
        }
        ring.put(frame)
        lastDepthArrivalNs = frame.receivedAtNs
    }

    @Volatile private var lastDepthArrivalNs: Long = ring.newest()?.receivedAtNs ?: Long.MIN_VALUE

    /** Drops Mac depth from an earlier stream (reconnect); the health state carries on. */
    fun resetStream() {
        ring.clear()
        lastDepthArrivalNs = Long.MIN_VALUE
    }

    /**
     * Builds the map for the frame presented at [ptsUs] into [out] (map size). Returns false when there is
     * no new map (the renderer then keeps the one it has).
     */
    fun estimate(ptsUs: Long, out: FloatArray, local: LocalDepthModel, gated: Boolean = false): Boolean {
        if (out.size != mapWidth * mapHeight) return false
        val start = clock.nowNs()
        lastEstimateNs = start
        val src = tickHealth(start)

        val ok = when (src) {
            HostDepthHealth.Source.HOST -> if (gated) buildHostExact(ptsUs, out, local)
            else buildHost(ptsUs, out, local)
            HostDepthHealth.Source.LOCAL -> buildLocal(ptsUs, out, local)
        }
        if (ok) {
            System.arraycopy(out, 0, lastOut, 0, out.size)
            lastOutValid = true
        }
        lastBuildMs = (clock.nowNs() - start) / 1e6f
        return ok
    }

    /**
     * Re-evaluates Mac depth health at [now] (any thread) and returns the source to use. A switch starts the
     * 400 ms crossfade on the new source's first map.
     */
    fun tickHealth(now: Long = clock.nowNs()): HostDepthHealth.Source = synchronized(healthLock) {
        val before = health.source
        applyFlags(now)
        val arrival = lastDepthArrivalNs
        if (arrival != Long.MIN_VALUE) health.onDepthFrame(arrival)
        health.onStatus(hostModelAvailable)
        // A disconnect switches inside applyFlags; it fades like any other switch.
        val switched = health.tick(now) ?: health.source.takeIf { it != before }
        if (switched != null) {
            fadeFromSource = if (switched == HostDepthHealth.Source.HOST) HostDepthHealth.Source.LOCAL
            else HostDepthHealth.Source.HOST
            fadePending = true
        }
        health.source
    }

    /** Render thread, for the gate: whether the frame at [ptsUs] announced a Mac depth (frameFlags.bit3). */
    fun frameNeedsDepth(ptsUs: Long): Boolean {
        val id = ptsMap.frameIdOf(ptsUs) ?: return false
        return frames.get(id)?.expectsDepth == true
    }

    /**
     * Render thread, for the gate: whether that frame's own Mac depth is here ([GATE_READY]), may still
     * come ([GATE_PENDING]) or will not be used ([GATE_GONE]: on-device depth, unknown frame).
     */
    fun depthState(ptsUs: Long): Int {
        if (source != HostDepthHealth.Source.HOST) return GATE_GONE
        val id = ptsMap.frameIdOf(ptsUs) ?: return GATE_GONE
        return if (ring.exact(id) != null) GATE_READY else GATE_PENDING
    }

    /** Gated: exactly this frame's own depth, or nothing (the renderer then falls back on its own rules). */
    private fun buildHostExact(ptsUs: Long, out: FloatArray, local: LocalDepthModel): Boolean {
        val id = ptsMap.frameIdOf(ptsUs) ?: return false
        val frame = ring.exact(id) ?: return false
        record(id, frame)
        val fading = fadeActive()
        if (!fillFrom(frame, hostMap)) return false
        lastHostFrameId = frame.frameId
        if (fading && fadeFromSource == HostDepthHealth.Source.LOCAL) {
            val from = if (local.loaded && local.run(localMap)) localMap else lastOutOrNull()
            if (from != null && blend(from, hostMap, out)) {
                shown = DepthShown.CROSSFADE
                return true
            }
        }
        System.arraycopy(hostMap, 0, out, 0, out.size)
        shown = DepthShown.MAC
        return true
    }

    private fun applyFlags(now: Long) {
        val req = depthRequested
        if (appliedRequested != req) {
            appliedRequested = req
            health.setDepthRequested(req, now)
        }
        val conn = connected
        if (conn != appliedConnected) {
            appliedConnected = conn
            if (conn) health.onConnected() else health.onDisconnected(now)
        }
    }

    private fun buildHost(ptsUs: Long, out: FloatArray, local: LocalDepthModel): Boolean {
        val frame = pickHost(ptsUs) ?: return false
        val fading = fadeActive()
        if (!fading && frame.frameId == lastHostFrameId) {
            // Same map as last time: nothing new to upload.
            return false
        }
        if (!fillFrom(frame, hostMap)) return false
        lastHostFrameId = frame.frameId
        if (fading && fadeFromSource == HostDepthHealth.Source.LOCAL) {
            val from = if (local.loaded && local.run(localMap)) localMap else lastOutOrNull()
            if (from != null && blend(from, hostMap, out)) {
                shown = DepthShown.CROSSFADE
                return true
            }
        }
        System.arraycopy(hostMap, 0, out, 0, out.size)
        shown = DepthShown.MAC
        return true
    }

    private fun buildLocal(ptsUs: Long, out: FloatArray, local: LocalDepthModel): Boolean {
        if (!local.loaded) {
            shown = DepthShown.DEVICE_LOADING
            if (!local.ensureLoaded()) return false
            // Loading took a while: the frame in this pair is stale but still a valid picture.
        }
        if (!local.run(localMap)) return false
        if (fadeActive() && fadeFromSource == HostDepthHealth.Source.HOST) {
            val frame = pickHostNoWait(ptsUs)
            val from = if (frame != null && fillFrom(frame, hostMap)) {
                hostMap
            } else {
                lastOutOrNull()
            }
            if (from != null && blend(from, localMap, out)) {
                shown = DepthShown.CROSSFADE
                return true
            }
        }
        System.arraycopy(localMap, 0, out, 0, out.size)
        shown = DepthShown.DEVICE
        return true
    }

    private fun lastOutOrNull(): FloatArray? = if (lastOutValid) lastOut.copyOf() else null

    /** True while a fade is due or running; starts the 400 ms clock on the new source's first map. */
    private fun fadeActive(): Boolean {
        val now = clock.nowNs()
        if (fadePending) {
            fadePending = false
            if (!lastOutValid) return false
            crossfade.start(now)
            return true
        }
        return crossfade.alpha(now) != null
    }

    private fun blend(from: FloatArray, to: FloatArray, out: FloatArray): Boolean {
        val alpha = crossfade.alpha(clock.nowNs()) ?: return false
        DepthCrossfade.blend(from, DepthRange.ofFloats(from), to, DepthRange.ofFloats(to), alpha, out)
        return true
    }

    /** The Mac depth for the frame at [ptsUs], waiting up to [waitNs] for its own depth. */
    fun pickHost(ptsUs: Long): DepthFrame? {
        val id = ptsMap.frameIdOf(ptsUs) ?: return null
        ring.exact(id)?.let { return record(id, it) }
        val entry = frames.get(id)
        if (entry != null && entry.expectsDepth) {
            while (!cancelled()) {
                val now = clock.nowNs()
                if (!ring.shouldWait(id, true, entry.shownNs, now, waitNs)) break
                sleepNs(minOf(NS_PER_MS, waitNs - (now - entry.shownNs)).coerceAtLeast(100_000))
            }
        }
        val f = ring.select(id) ?: return null
        return record(id, f)
    }

    private fun pickHostNoWait(ptsUs: Long): DepthFrame? {
        val id = ptsMap.frameIdOf(ptsUs) ?: return ring.newest()
        return ring.select(id)
    }

    private fun record(displayed: Long, f: DepthFrame): DepthFrame {
        lastHostLagFrames = displayed - f.frameId
        return f
    }

    /** Dequantises [frame] and resamples it (bilinear, pixel centres) to the map size. */
    fun fillFrom(frame: DepthFrame, out: FloatArray): Boolean {
        if (out.size != mapWidth * mapHeight) return false
        if (frame.width <= 0 || frame.height <= 0 || frame.q.size != frame.width * frame.height) return false
        resample(frame, mapWidth, mapHeight, out, lut)
        return true
    }

    companion object {
        /** [depthState] values, the same as XrRenderer.LiveDepthGate's. */
        const val GATE_READY = 0
        const val GATE_PENDING = 1
        const val GATE_GONE = 2

        fun resample(frame: DepthFrame, outW: Int, outH: Int, out: FloatArray, lut: FloatArray = FloatArray(256)) {
            require(out.size == outW * outH)
            val w = frame.width
            val h = frame.height
            require(w > 0 && h > 0 && frame.q.size == w * h)
            val lo = frame.lo
            val scale = (frame.hi - frame.lo) / 255f
            for (i in 0 until 256) lut[i] = lo + scale * i
            val q = frame.q
            if (w == outW && h == outH) {
                for (i in out.indices) out[i] = lut[q[i].toInt() and 0xFF]
                return
            }
            val sx = w.toFloat() / outW
            val sy = h.toFloat() / outH
            for (y in 0 until outH) {
                val fy = ((y + 0.5f) * sy - 0.5f).coerceIn(0f, (h - 1).toFloat())
                val y0 = fy.toInt()
                val y1 = minOf(y0 + 1, h - 1)
                val wy = fy - y0
                val r0 = y0 * w
                val r1 = y1 * w
                val o = y * outW
                for (x in 0 until outW) {
                    val fx = ((x + 0.5f) * sx - 0.5f).coerceIn(0f, (w - 1).toFloat())
                    val x0 = fx.toInt()
                    val x1 = minOf(x0 + 1, w - 1)
                    val wx = fx - x0
                    val a = lut[q[r0 + x0].toInt() and 0xFF]
                    val b = lut[q[r0 + x1].toInt() and 0xFF]
                    val c = lut[q[r1 + x0].toInt() and 0xFF]
                    val d = lut[q[r1 + x1].toInt() and 0xFF]
                    val top = a + (b - a) * wx
                    val bot = c + (d - c) * wx
                    out[o + x] = top + (bot - top) * wy
                }
            }
        }
    }
}
