package com.limelight.local

import android.content.SharedPreferences
import com.limelight.binding.video.XrShared
import com.limelight.local.stream.AndroidPrefsStore
import com.limelight.local.stream.PrefsStore
import kotlin.math.PI
import kotlin.math.roundToInt

/**
 * Persisted world-locked 3D passthrough volume ("透视键盘区") geometry in the
 * LOCAL/STAGE reference frame, stored independently per session kind (local
 * playback vs Dreama Host vs Moonlight streaming).
 */
data class PassthroughWindowConfig(
    val enabled: Boolean = false,
    val hasRegion: Boolean = false,
    val centerX: Float = 0.0f,
    val centerY: Float = -DEFAULT_DOWN_M,
    val centerZ: Float = -DEFAULT_FWD_M,
    val width: Float = DEFAULT_WIDTH_M,
    val depth: Float = DEFAULT_DEPTH_M,
    val boxHeight: Float = DEFAULT_BOX_HEIGHT_M,
    val yawRad: Float = 0.0f,
    val referenceFrame: String = FRAME_LOCAL,
) {
    fun sanitized(): PassthroughWindowConfig = copy(
        centerX = clampFinite(centerX, -MAX_XZ_M, MAX_XZ_M, 0.0f),
        centerY = clampFinite(centerY, -MAX_Y_M, MAX_Y_M, -DEFAULT_DOWN_M),
        centerZ = clampFinite(centerZ, -MAX_XZ_M, MAX_XZ_M, -DEFAULT_FWD_M),
        width = clampFinite(width, MIN_WIDTH_M, MAX_WIDTH_M, DEFAULT_WIDTH_M),
        depth = clampFinite(depth, MIN_DEPTH_M, MAX_DEPTH_M, DEFAULT_DEPTH_M),
        boxHeight = clampFinite(boxHeight, MIN_BOX_HEIGHT_M, MAX_BOX_HEIGHT_M, DEFAULT_BOX_HEIGHT_M),
        yawRad = wrapPi(if (yawRad.isFinite()) yawRad else 0.0f),
        referenceFrame = if (referenceFrame == FRAME_STAGE) FRAME_STAGE else FRAME_LOCAL,
    )

    companion object {
        const val DEFAULT_WIDTH_M = 0.60f
        const val DEFAULT_DEPTH_M = 0.30f
        const val DEFAULT_BOX_HEIGHT_M = XrShared.PT_WIN_BOX_HEIGHT_M
        const val DEFAULT_FWD_M = 0.45f
        const val DEFAULT_DOWN_M = 0.35f
        const val MIN_WIDTH_M = 0.14f
        const val MAX_WIDTH_M = 1.80f
        const val MIN_DEPTH_M = 0.10f
        const val MAX_DEPTH_M = 1.20f
        const val MIN_BOX_HEIGHT_M = XrShared.PT_WIN_BOX_HEIGHT_MIN_M
        const val MAX_BOX_HEIGHT_M = XrShared.PT_WIN_BOX_HEIGHT_MAX_M
        const val MAX_XZ_M = 20.0f
        const val MAX_Y_M = 5.0f
        const val FRAME_LOCAL = "LOCAL"
        const val FRAME_STAGE = "STAGE"
        const val CURRENT_VERSION = XrShared.PT_WIN_PREFS_VERSION
        const val LEGACY_DESK_HEIGHT_OFFSET_M = XrShared.PT_WIN_LEGACY_OFFSET_M

        private fun clampFinite(v: Float, lo: Float, hi: Float, fallback: Float): Float =
            if (v.isFinite()) v.coerceIn(lo, hi) else fallback

        private fun wrapPi(rad: Float): Float {
            val twoPi = (2.0 * PI).toFloat()
            val pi = PI.toFloat()
            var a = (rad + pi) % twoPi
            if (a < 0f) a += twoPi
            a -= pi
            if (a <= -pi) a += twoPi
            return a
        }
    }
}

/**
 * Per-session-kind persistence for [PassthroughWindowConfig].
 *
 * Uses strictly disjoint key prefixes so local playback, Dreama Host, and Moonlight
 * each remember their own desk region, box height, and toggle without overwriting
 * one another:
 * - [XrShared.SESSION_KIND_LOCAL_FILE] -> `vr_local_pt_window_*`
 * - [XrShared.SESSION_KIND_DREAMA_HOST] -> `vr_dreama_host_pt_window_*`
 * - [XrShared.SESSION_KIND_MOONLIGHT] -> `vr_moonlight_pt_window_*`
 *
 * Version 1 saved regions recorded raw `aimPose.y` (too high by ~6 cm above the
 * physical desk surface). On first read of a version < 2 region, [read] lowers
 * `centerY` once by [PassthroughWindowConfig.LEGACY_DESK_HEIGHT_OFFSET_M] and
 * persists `version = 2` so the migration never runs twice.
 */
object PassthroughWindowStore {
    const val PREFIX_LOCAL = "vr_local_pt_window_"
    const val PREFIX_DREAMA_HOST = "vr_dreama_host_pt_window_"
    const val PREFIX_MOONLIGHT = "vr_moonlight_pt_window_"

    private const val SUFFIX_ENABLED = "enabled"
    private const val SUFFIX_HAS_REGION = "has_region"
    private const val SUFFIX_CX_MM10 = "cx_mm10"
    private const val SUFFIX_CY_MM10 = "cy_mm10"
    private const val SUFFIX_CZ_MM10 = "cz_mm10"
    private const val SUFFIX_W_MM10 = "w_mm10"
    private const val SUFFIX_D_MM10 = "d_mm10"
    private const val SUFFIX_H_MM10 = "h_mm10"
    private const val SUFFIX_YAW_CDEG = "yaw_cdeg"
    private const val SUFFIX_FRAME = "frame"
    private const val SUFFIX_VERSION = "version"

    private const val MM10_PER_M = 10000.0f
    private const val CDEG_PER_RAD = (18000.0 / PI).toFloat()

    // Single shared lock serializing read/migration, save, and clear across all
    // callers (including distinct AndroidPrefsStore wrappers over the same
    // SharedPreferences) so concurrent first reads migrate a v1 region once.
    private val storeLock = Any()

    @JvmStatic
    fun keyPrefixForSessionKind(sessionKind: Int): String = when (sessionKind) {
        XrShared.SESSION_KIND_LOCAL_FILE -> PREFIX_LOCAL
        XrShared.SESSION_KIND_DREAMA_HOST -> PREFIX_DREAMA_HOST
        else -> PREFIX_MOONLIGHT
    }

    @JvmStatic
    fun read(store: PrefsStore, sessionKind: Int): PassthroughWindowConfig = synchronized(storeLock) {
        val p = keyPrefixForSessionKind(sessionKind)
        val hasRegion = store.getBoolean(p + SUFFIX_HAS_REGION, false)
        val enabled = store.getBoolean(p + SUFFIX_ENABLED, false)
        if (!hasRegion) {
            return@synchronized PassthroughWindowConfig(enabled = enabled, hasRegion = false)
        }
        val storedVersion = store.getInt(p + SUFFIX_VERSION, 1)
        val cx = store.getInt(p + SUFFIX_CX_MM10, 0) / MM10_PER_M
        var cy = store.getInt(
            p + SUFFIX_CY_MM10,
            (-PassthroughWindowConfig.DEFAULT_DOWN_M * MM10_PER_M).roundToInt(),
        ) / MM10_PER_M
        val cz = store.getInt(
            p + SUFFIX_CZ_MM10,
            (-PassthroughWindowConfig.DEFAULT_FWD_M * MM10_PER_M).roundToInt(),
        ) / MM10_PER_M
        val w = store.getInt(
            p + SUFFIX_W_MM10,
            (PassthroughWindowConfig.DEFAULT_WIDTH_M * MM10_PER_M).roundToInt(),
        ) / MM10_PER_M
        val d = store.getInt(
            p + SUFFIX_D_MM10,
            (PassthroughWindowConfig.DEFAULT_DEPTH_M * MM10_PER_M).roundToInt(),
        ) / MM10_PER_M
        val h = store.getInt(
            p + SUFFIX_H_MM10,
            (PassthroughWindowConfig.DEFAULT_BOX_HEIGHT_M * MM10_PER_M).roundToInt(),
        ) / MM10_PER_M
        val yawRad = store.getInt(p + SUFFIX_YAW_CDEG, 0) / CDEG_PER_RAD
        val frame = store.getString(p + SUFFIX_FRAME, PassthroughWindowConfig.FRAME_LOCAL)
            ?: PassthroughWindowConfig.FRAME_LOCAL
        val needsMigration = storedVersion < PassthroughWindowConfig.CURRENT_VERSION
        if (needsMigration) {
            cy -= PassthroughWindowConfig.LEGACY_DESK_HEIGHT_OFFSET_M
        }
        val config = PassthroughWindowConfig(
            enabled = enabled,
            hasRegion = true,
            centerX = cx,
            centerY = cy,
            centerZ = cz,
            width = w,
            depth = d,
            boxHeight = h,
            yawRad = yawRad,
            referenceFrame = frame,
        ).sanitized()
        if (needsMigration) {
            store.batchCommit { b ->
                b.putInt(p + SUFFIX_CY_MM10, (config.centerY * MM10_PER_M).roundToInt())
                b.putInt(p + SUFFIX_H_MM10, (config.boxHeight * MM10_PER_M).roundToInt())
                b.putInt(p + SUFFIX_VERSION, PassthroughWindowConfig.CURRENT_VERSION)
            }
        }
        config
    }

    @JvmStatic
    fun readFromPrefs(prefs: SharedPreferences, sessionKind: Int): PassthroughWindowConfig =
        read(AndroidPrefsStore(prefs), sessionKind)

    @JvmStatic
    fun save(store: PrefsStore, sessionKind: Int, config: PassthroughWindowConfig) {
        synchronized(storeLock) {
            val p = keyPrefixForSessionKind(sessionKind)
            val s = config.sanitized()
            store.batch { b ->
                b.putInt(p + SUFFIX_VERSION, PassthroughWindowConfig.CURRENT_VERSION)
                b.putBoolean(p + SUFFIX_ENABLED, s.enabled)
                b.putBoolean(p + SUFFIX_HAS_REGION, s.hasRegion)
                if (s.hasRegion) {
                    b.putInt(p + SUFFIX_CX_MM10, (s.centerX * MM10_PER_M).roundToInt())
                    b.putInt(p + SUFFIX_CY_MM10, (s.centerY * MM10_PER_M).roundToInt())
                    b.putInt(p + SUFFIX_CZ_MM10, (s.centerZ * MM10_PER_M).roundToInt())
                    b.putInt(p + SUFFIX_W_MM10, (s.width * MM10_PER_M).roundToInt())
                    b.putInt(p + SUFFIX_D_MM10, (s.depth * MM10_PER_M).roundToInt())
                    b.putInt(p + SUFFIX_H_MM10, (s.boxHeight * MM10_PER_M).roundToInt())
                    b.putInt(p + SUFFIX_YAW_CDEG, (s.yawRad * CDEG_PER_RAD).roundToInt())
                    b.putString(p + SUFFIX_FRAME, s.referenceFrame)
                }
            }
        }
    }

    @JvmStatic
    fun saveToPrefs(prefs: SharedPreferences, sessionKind: Int, config: PassthroughWindowConfig) {
        save(AndroidPrefsStore(prefs), sessionKind, config)
    }

    @JvmStatic
    fun clear(store: PrefsStore, sessionKind: Int) {
        synchronized(storeLock) {
            val p = keyPrefixForSessionKind(sessionKind)
            store.batch { b ->
                b.remove(p + SUFFIX_VERSION)
                b.remove(p + SUFFIX_ENABLED)
                b.remove(p + SUFFIX_HAS_REGION)
                b.remove(p + SUFFIX_CX_MM10)
                b.remove(p + SUFFIX_CY_MM10)
                b.remove(p + SUFFIX_CZ_MM10)
                b.remove(p + SUFFIX_W_MM10)
                b.remove(p + SUFFIX_D_MM10)
                b.remove(p + SUFFIX_H_MM10)
                b.remove(p + SUFFIX_YAW_CDEG)
                b.remove(p + SUFFIX_FRAME)
            }
        }
    }
}
