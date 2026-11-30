package com.limelight.local.dreamahost

import com.limelight.local.HostDepthSourceStatus
import java.util.Locale

/**
 * How long the renderer's live depth-gated ring may hold a frame for its own Mac depth (「深度对齐：逐帧」):
 * the usual depth-ready lag (median of the last [samples] lags, frame arrival to depth ready) plus one
 * frame, clamped to [one frame, [capNs]]. Until enough lags are in, two frames. A depth given up on for
 * lateness counts as at least the bound it missed (the native side censors it), so a run of late ones
 * pushes the bound up only through the median; one that will not come at all (the Mac dropped it) is not
 * a lag and is left out. Not thread-safe: drive it from one thread.
 */
class HoldBoundEstimator(
    frameNs: Long,
    private val samples: Int = 32,
    private val capNs: Long = 60 * NS_PER_MS,
    private val minSamples: Int = 8,
    private val logEveryNs: Long = 5 * NS_PER_S,
) {
    private val ring = LongArray(samples)
    private var count = 0
    private var next = 0
    private var lastLoggedNs = Long.MIN_VALUE
    private var lastLoggedBoundNs = -1L

    var frameNs: Long = frameNs
        set(value) {
            require(value > 0)
            field = value
        }

    init {
        require(frameNs > 0 && samples > 0 && capNs > 0)
    }

    fun add(lagNs: Long) {
        ring[next] = maxOf(0L, lagNs)
        next = (next + 1) % samples
        if (count < samples) count++
    }

    /** Median of the lags held, or null with fewer than [minSamples]. */
    fun medianLagNs(): Long? {
        if (count < minSamples) return null
        val sorted = ring.copyOf(count).also { it.sort() }
        return if (count % 2 == 1) sorted[count / 2] else (sorted[count / 2 - 1] + sorted[count / 2]) / 2
    }

    val boundNs: Long
        get() {
            val floor = frameNs
            val cap = maxOf(capNs, floor)
            val m = medianLagNs() ?: return (2 * frameNs).coerceIn(floor, cap)
            return (m + frameNs).coerceIn(floor, cap)
        }

    /**
     * A log line when the bound has changed (by 1 ms or more) since the last one, at most every [logEveryNs];
     * else null.
     */
    fun takeLogLine(nowNs: Long): String? {
        val b = boundNs
        if (lastLoggedBoundNs >= 0 && kotlin.math.abs(b - lastLoggedBoundNs) < NS_PER_MS) return null
        if (lastLoggedNs != Long.MIN_VALUE && nowNs - lastLoggedNs < logEveryNs) return null
        lastLoggedNs = nowNs
        lastLoggedBoundNs = b
        val m = medianLagNs()
        return String.format(Locale.ROOT, "depth hold bound %.1f ms (median depth lag %s, frame %.1f ms, %d lags)",
            b / 1e6, if (m == null) "n/a" else String.format(Locale.ROOT, "%.1f ms", m / 1e6), frameNs / 1e6, count)
    }
}

/**
 * The extra sound delay that keeps the Mac's audio with pictures held by the gated ring: the smoothed hold
 * rounded to [stepNs], at most [maxNs], changed at most once every [minIntervalNs] (each change is a short
 * silence or a dropped packet). Not thread-safe.
 */
class AudioDelayController(
    private val stepNs: Long = 10 * NS_PER_MS,
    private val maxNs: Long = 60 * NS_PER_MS,
    private val minIntervalNs: Long = 2 * NS_PER_S,
) {
    var appliedNs: Long = 0
        private set
    private var lastChangeNs = Long.MIN_VALUE

    init {
        require(stepNs > 0 && maxNs >= 0 && minIntervalNs >= 0)
    }

    /** The delay for a smoothed hold of [holdNs] at [nowNs]; returns the new delay when it changed, else null. */
    fun update(holdNs: Long, nowNs: Long): Long? {
        val want = ((maxOf(0L, holdNs) + stepNs / 2) / stepNs * stepNs).coerceAtMost(maxNs / stepNs * stepNs)
        if (want == appliedNs) return null
        if (lastChangeNs != Long.MIN_VALUE && nowNs - lastChangeNs < minIntervalNs) return null
        appliedNs = want
        lastChangeNs = nowNs
        return want
    }
}

/**
 * One 5 s window of the gated ring (XrRenderer.takeGatedDepthStats): of the frames presented, how many had
 * their own Mac depth ready on arrival or within one render tick (exact), had it after a hold (held), had
 * announced one that came too late (fallback, shown with the newest earlier depth) or carried none (between).
 */
data class GatedDepthWindow(
    val presented: Long,
    val exact: Long,
    val held: Long,
    val fallback: Long,
    val between: Long,
    val forced: Long,
    /** Hold of the held frames at the 50th / 95th percentile, ms (-1 with none held). */
    val holdP50Ms: Long,
    val holdP95Ms: Long,
    val holdMeanUs: Long,
    val holdSmoothedUs: Long,
    val boundUs: Long,
) {
    fun percent(n: Long): Double = if (presented > 0) n * 100.0 / presented else 0.0

    /** The `depth3d:` log line for the window. */
    fun logLine(): String = String.format(Locale.ROOT,
        "depth gated: %d frames, exact %.1f%% held %.1f%% fallback %.1f%% between %.1f%% (forced %d), " +
            "hold p50 %s p95 %s mean %.1f ms, smoothed %.1f ms, bound %.1f ms",
        presented, percent(exact), percent(held), percent(fallback), percent(between), forced,
        msOrNa(holdP50Ms), msOrNa(holdP95Ms), holdMeanUs / 1e3, holdSmoothedUs / 1e3, boundUs / 1e3)

    /** The overlay's line, e.g. `逐帧 82% · 等 9% · 回退 3% · 间 6% · 等待 p50 12 p95 21 ms`. */
    fun overlayLine(labels: Labels): String {
        val hold = if (holdP50Ms >= 0) " · ${labels.hold} p50 $holdP50Ms p95 $holdP95Ms ms" else ""
        return "${labels.exact} ${pct(exact)} · ${labels.held} ${pct(held)} · ${labels.fallback} ${pct(fallback)}" +
            " · ${labels.between} ${pct(between)}$hold"
    }

    private fun pct(n: Long) = String.format(Locale.ROOT, "%.0f%%", percent(n))

    /**
     * notInPlace / overCap / glFailed: the overlay's line when 逐帧 was asked for and the ring is not there
     * ([GatedRingCheck.Verdict] NOT_IN_PLACE, OVER_CAP, GL_FAILED); an empty one falls back to notInPlace.
     */
    data class Labels(val exact: String, val held: String, val fallback: String, val between: String,
                      val hold: String, val notInPlace: String = "", val overCap: String = "",
                      val glFailed: String = "") {
        /** The line for a ring that is not in place, or null when the verdict is not a failure. */
        fun ringLine(verdict: GatedRingCheck.Verdict): String? {
            val text = when (verdict) {
                GatedRingCheck.Verdict.NOT_IN_PLACE -> notInPlace
                GatedRingCheck.Verdict.OVER_CAP -> overCap.ifEmpty { notInPlace }
                GatedRingCheck.Verdict.GL_FAILED -> glFailed.ifEmpty { notInPlace }
                GatedRingCheck.Verdict.PENDING, GatedRingCheck.Verdict.ACTIVE -> return null
            }
            return text.ifEmpty { null }
        }
    }

    companion object {
        const val SIZE = 11

        private fun msOrNa(ms: Long) = if (ms < 0) "n/a" else "$ms ms"

        fun of(v: LongArray): GatedDepthWindow {
            require(v.size >= SIZE)
            return GatedDepthWindow(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10])
        }
    }
}

/**
 * Whether the gated ring should hold frames right now: 逐帧 chosen, Mac depth asked for and in use, and not
 * in the 400 ms crossfade (the ring drains during a switch so nothing skips or freezes).
 */
fun gatingWanted(mode: DreamaDepthAlign, macDepth: Boolean, source: HostDepthHealth.Source,
                 shown: DepthShown): Boolean =
    mode == DreamaDepthAlign.EXACT && macDepth && source == HostDepthHealth.Source.HOST &&
        shown != DepthShown.CROSSFADE

/**
 * Resolves the Dreama Host palette's depth-source display status. When 3D is on and Mac depth is
 * configured but [HostDepthCore] has not yet produced a map (null or [DepthShown.NONE] while still
 * targeting [HostDepthHealth.Source.HOST]), reports [HostDepthSourceStatus.WAITING_MAC] instead of
 * a misleading on-device loading state.
 */
fun resolveHostDepthSourceStatus(
    stereoLive: Boolean,
    depthModelUnavailable: Boolean,
    macDepthConfigured: Boolean,
    coreSource: HostDepthHealth.Source?,
    coreShown: DepthShown?,
): HostDepthSourceStatus {
    if (!stereoLive || depthModelUnavailable) {
        return HostDepthSourceStatus.OFF
    }
    if (!macDepthConfigured) {
        return HostDepthSourceStatus.DEVICE
    }
    return when (coreShown) {
        DepthShown.MAC -> HostDepthSourceStatus.MAC
        DepthShown.CROSSFADE -> HostDepthSourceStatus.CROSSFADE
        DepthShown.DEVICE -> HostDepthSourceStatus.DEVICE
        DepthShown.DEVICE_LOADING -> HostDepthSourceStatus.DEVICE_LOADING
        DepthShown.NONE, null -> when (coreSource) {
            HostDepthHealth.Source.LOCAL -> HostDepthSourceStatus.DEVICE_LOADING
            HostDepthHealth.Source.HOST, null -> HostDepthSourceStatus.WAITING_MAC
        }
    }
}

/**
 * Resolves whether live frame-exact depth gating should be enabled. Keeps gating off whenever 3D is
 * off or depth is unavailable so 2D streaming does not hold frames waiting for unused depth maps.
 */
fun resolveHostDepthGating(
    align: DreamaDepthAlign,
    streamHasDepth: Boolean,
    stereoLive: Boolean,
    depthModelUnavailable: Boolean,
    coreSource: HostDepthHealth.Source?,
    coreShown: DepthShown?,
): Boolean {
    if (align != DreamaDepthAlign.EXACT || !streamHasDepth || !stereoLive || depthModelUnavailable) {
        return false
    }
    if (coreSource == null || coreShown == null) {
        return true
    }
    return gatingWanted(align, streamHasDepth, coreSource, coreShown)
}

/**
 * The on-device check that 逐帧 is really in place, on every gate step: the renderer's gated ring got its
 * memory at start (the start order: the gate goes into nativeInit, before initGl plans the ring) and is
 * presenting frames for their own depth. [step] takes XrRenderer.getGatedRingStatus's four numbers (state,
 * ring slots, in use, frames presented this session) and returns a line to log when the verdict changes:
 * once when the ring is seen holding frames, once (as an error) when it was asked for and is not there.
 * The player steps it only when 逐帧 was asked for, so a renderer that reads OFF (started without the
 * gate) is not in place too.
 */
class GatedRingCheck {
    enum class Verdict { PENDING, ACTIVE, NOT_IN_PLACE, OVER_CAP, GL_FAILED }

    class Line(val error: Boolean, val text: String)

    var verdict = Verdict.PENDING
        private set

    fun step(status: LongArray?): Line? {
        if (status == null || status.size < STATUS_SIZE) return null
        val state = status[0].toInt()
        val slots = status[1]
        val presented = status[3]
        val next = when {
            state == STATE_OFF || state == STATE_MISSING -> Verdict.NOT_IN_PLACE
            state == STATE_OVER_CAP -> Verdict.OVER_CAP
            state == STATE_GL_FAILED -> Verdict.GL_FAILED
            state == STATE_ACTIVE && presented > 0 -> Verdict.ACTIVE
            else -> return null
        }
        if (next == verdict) return null
        verdict = next
        return when (next) {
            Verdict.ACTIVE -> Line(false,
                "depth gated ring active on the headset: $slots slots, $presented frames presented so far")
            Verdict.NOT_IN_PLACE -> Line(true, if (state == STATE_OFF) {
                "depth gated ring NOT in place: asked for, but the renderer was started without the gate " +
                    "(state off); frames are shown without waiting for their depth"
            } else {
                "depth gated ring NOT in place: asked for, but the renderer planned no ring memory " +
                    "(start order); frames are shown without waiting for their depth"
            })
            Verdict.OVER_CAP -> Line(true,
                "depth gated ring NOT in place: the stream is too large for the ring's VRAM cap " +
                    "($slots slots); frames are shown without waiting for their depth")
            Verdict.GL_FAILED -> Line(true,
                "depth gated ring NOT in place: planned, but its GL textures, programs or buffers " +
                    "could not be made; frames are shown without waiting for their depth")
            Verdict.PENDING -> null
        }
    }

    /** Whether 逐帧 was asked for and cannot be in place (for the stats overlay). */
    val failed: Boolean
        get() = verdict == Verdict.NOT_IN_PLACE || verdict == Verdict.OVER_CAP || verdict == Verdict.GL_FAILED

    companion object {
        const val STATUS_SIZE = 4

        // XrRenderer.GATED_RING_* (xr_depthalign.h DEPTH_ALIGN_GATED_STATE_*)
        const val STATE_OFF = 0
        const val STATE_ACTIVE = 3
        const val STATE_MISSING = 4
        const val STATE_OVER_CAP = 5
        const val STATE_GL_FAILED = 6
    }
}
