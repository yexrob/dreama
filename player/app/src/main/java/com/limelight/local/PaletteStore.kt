package com.limelight.local

import android.content.Context
import com.limelight.binding.video.EnvironmentIds
import com.limelight.binding.video.ScreenReadout
import com.limelight.headset.HeadsetProfile
import com.limelight.local.danmaku.DanmakuBackingMode
import com.limelight.local.danmaku.DanmakuCurvatureMode
import com.limelight.local.danmaku.DanmakuDensity
import com.limelight.local.danmaku.DanmakuDepthMath
import com.limelight.local.danmaku.DanmakuPosition
import com.limelight.local.danmaku.DanmakuSettings
import com.limelight.local.stream.AndroidPrefsStore
import com.limelight.local.stream.DepthStrength
import com.limelight.local.stream.LocalScreenDims
import com.limelight.local.stream.PrefsStore
import com.limelight.local.stream.StreamSettingsMapper
import com.limelight.local.stream.VrEnvironmentPreset
import com.limelight.local.subtitle.SubtitleBackgroundMode
import com.limelight.local.subtitle.SubtitleDefaultLang
import com.limelight.local.subtitle.SubtitlePosition
import com.limelight.local.subtitle.SubtitleSettings
import com.limelight.preferences.PreferenceConfiguration
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * Persistence boundary for the VR Quick Palette (ux-spec.md §6.3):
 * - **Per-video overrides** (3D 强度, 3D 片源, 字幕轨, 音轨 + 「只改这部片子」 notice flag)
 *   are isolated per `videoKey` inside `depth3d_video_overrides`.
 * - **Global settings** (漂浮感, 层次, 屏幕大小/距离/曲度/环境, 弹幕偏好, 字幕字号/缩放/位置,
 *   调色板左右手) live in default SharedPreferences and stay in sync with 2D Settings.
 *
 * Uses [PrefsStore] so 100% of persistence & isolation logic is verified on JVM without Robolectric.
 */
object PaletteStore {
    const val VIDEO_OVERRIDES_PREFS = "depth3d_video_overrides"

    // Global palette-only keys (screen/3D/env/hand keys reuse PreferenceConfiguration constants)
    const val KEY_FLOAT_AUTO = "vr_palette_float_auto"
    const val KEY_FLOAT_AUTO_OFFSET = "vr_palette_float_auto_offset"
    const val KEY_FLOAT_FIXED_STEPS = "vr_palette_float_fixed_steps"
    const val KEY_FLOAT_PCT = "vr_palette_float_pct"
    const val KEY_DEPTH_LAYER = "vr_palette_depth_layer"
    const val KEY_DEPTH_LAYER_MIGRATED_V1 = "vr_depth_layer_migrated_v1"
    const val KEY_LAST_ROOM_ENV_ID = "vr_palette_last_room_env_id"

    const val KEY_DANMAKU_ON = "vr_danmaku_on"
    const val KEY_DANMAKU_AREA = "vr_danmaku_area"
    const val KEY_DANMAKU_OPACITY = "vr_danmaku_opacity"
    const val KEY_DANMAKU_SIZE = "vr_danmaku_size"
    const val KEY_DANMAKU_SPEED = "vr_danmaku_speed"
    const val KEY_DANMAKU_BLOCK_MASK = "vr_danmaku_block_mask"
    const val KEY_DANMAKU_DENSITY = "vr_danmaku_density"
    const val KEY_DANMAKU_MERGE_DUPLICATES = "vr_danmaku_merge_duplicates"
    const val KEY_DANMAKU_CURVE_MODE = "vr_danmaku_curve_mode"
    const val KEY_DANMAKU_CUSTOM_CURVE_PCT = "vr_danmaku_custom_curve_pct"
    // G5a §6.13 cross-screen danmaku zone per-position settings & migration keys
    const val KEY_DANMAKU_POSITION = "vr_danmaku_position"
    const val KEY_DM_CROSS_OVERHANG_TENTHS = "vr_dm_cross_overhang_tenths"
    const val KEY_DM_ABOVE_OVERHANG_TENTHS = "vr_dm_above_overhang_tenths"
    const val KEY_DM_ABOVE_GAP_TENTHS = "vr_dm_above_gap_tenths"
    const val KEY_DM_ABOVE_ROWS = "vr_dm_above_rows"
    const val KEY_DM_BELOW_OVERHANG_TENTHS = "vr_dm_below_overhang_tenths"
    const val KEY_DM_BELOW_GAP_TENTHS = "vr_dm_below_gap_tenths"
    const val KEY_DM_BELOW_ROWS = "vr_dm_below_rows"
    const val KEY_DM_SURROUND_MANUAL = "vr_dm_surround_manual"
    const val KEY_DM_SURROUND_AZ_OFFSET_TENTHS = "vr_dm_surround_az_offset_tenths"
    const val KEY_DM_SURROUND_ELEV_TENTHS = "vr_dm_surround_elev_tenths"
    const val KEY_DM_SURROUND_RADIUS_CM = "vr_dm_surround_radius_cm"
    const val KEY_DANMAKU_BACKING_MODE = "vr_danmaku_backing_mode"
    const val KEY_DANMAKU_SHADOW_ON = "vr_danmaku_shadow_on"
    const val KEY_DEBUG_LIFT_INSIDE_CAP = "vr_debug_lift_inside_cap"
    const val KEY_DMZONE_MIGRATED_V1 = "vr_dmzone_migrated_v1"
    const val KEY_DMZONE_MIGRATED_V2 = "vr_dmzone_migrated_v2"
    const val KEY_DMZONE_MIGRATION_TOAST_PENDING = "vr_dmzone_migration_toast_pending"
    const val KEY_DMZONE_HOVER_HINT_COUNT = "vr_dmzone_hover_hint_count"
    const val KEY_LEGACY_DANMAKU_MODE = "vr_danmaku_mode"
    const val MAX_DMZONE_HOVER_HINTS = 3

    // Left-handed discovery hint counter
    const val KEY_HINT_LEFT_HAND_DISCOVERY_SHOWN = "vr_palette_hint_left_hand_discovery_shown"

    const val KEY_SUB_TEXT_SIZE = "vr_sub_text_size"
    const val KEY_SUB_BITMAP_SCALE = "vr_sub_bitmap_scale"
    const val KEY_SUB_POS_TENTHS = "vr_sub_pos_tenths"
    const val KEY_SUB_POSITION = "vr_sub_position"
    const val KEY_SUB_POS_MIGRATED_V1 = "vr_sub_pos_migrated_v1"
    const val KEY_SUB_BACKGROUND = "vr_sub_background"
    const val KEY_SUB_CURVE_MODE = "vr_sub_curve_mode"
    const val KEY_SUB_CUSTOM_CURVE_PCT = "vr_sub_custom_curve_pct"
    const val KEY_SUB_DEFAULT_LANG = "vr_sub_default_lang"
    // The 巨幕 preset and the size / distance it replaced (GlobalPaletteSettings.screenGiant)
    const val KEY_SCREEN_GIANT = "vr_palette_screen_giant"
    const val KEY_GIANT_PREV_FOV_TENTHS = "vr_palette_giant_prev_fov_tenths"
    const val KEY_GIANT_PREV_DIST_CM = "vr_palette_giant_prev_dist_cm"
    // ...and the nominal width it replaced, in millimetres (none: the width those make)
    const val KEY_GIANT_PREV_NOMINAL_MM = "vr_palette_giant_prev_nominal_mm"
    // The 3D tab's 显示方式 round the viewer (GlobalPaletteSettings.immersiveOwnPass)
    const val KEY_IMMERSIVE_OWN_PASS = "vr_palette_immersive_own_pass"

    @JvmStatic
    fun defaultGlobalStore(context: Context): PrefsStore = AndroidPrefsStore.defaultPrefs(context)

    @JvmStatic
    fun defaultVideoStore(context: Context): PrefsStore =
        AndroidPrefsStore.namedPrefs(context, VIDEO_OVERRIDES_PREFS)

    /** Builds a deterministic per-video key from source/item IDs or fallback URI. */
    @JvmStatic
    fun videoKey(sourceId: String?, itemId: String?, uriString: String?): String {
        val s = sourceId?.trim().orEmpty()
        val i = itemId?.trim().orEmpty()
        if (s.isNotEmpty() && i.isNotEmpty()) {
            return "$s:$i"
        }
        val u = uriString?.trim().orEmpty()
        return if (u.isNotEmpty()) "uri:$u" else "anonymous"
    }

    /**
     * One-time danmaku zone migrations:
     * - V1 (pre-G5a): initializes floatPct & danmakuPosition to ABOVE for legacy installs.
     * - V2 (F3): resets existing installs that stored CROSS or INSIDE to ABOVE once;
     *   after V2 is stamped, user choices (including CROSS / INSIDE) are always respected.
     */
    @JvmStatic
    fun migrateDanmakuZoneIfNeeded(store: PrefsStore) {
        if (!store.getBoolean(KEY_DMZONE_MIGRATED_V1, false)) {
            val hasPreG5aPrefs = store.contains(KEY_DANMAKU_ON)
                || store.contains(KEY_FLOAT_AUTO)
                || store.contains(KEY_FLOAT_FIXED_STEPS)
                || store.contains(KEY_DANMAKU_AREA)
                || store.contains(KEY_LEGACY_DANMAKU_MODE)
            store.batch { b ->
                b.putBoolean(KEY_DMZONE_MIGRATED_V1, true)
                if (hasPreG5aPrefs) {
                    if (!store.contains(KEY_FLOAT_PCT)) {
                        b.putInt(KEY_FLOAT_PCT, DanmakuSettings.DEFAULT_FLOAT_PCT)
                    }
                    if (!store.contains(KEY_DANMAKU_POSITION)) {
                        b.putInt(KEY_DANMAKU_POSITION, DanmakuPosition.ABOVE.ordinal)
                    }
                    b.putBoolean(KEY_DMZONE_MIGRATION_TOAST_PENDING, true)
                }
            }
        }
        if (!store.getBoolean(KEY_DMZONE_MIGRATED_V2, false)) {
            val storedPos = if (store.contains(KEY_DANMAKU_POSITION)) {
                DanmakuPosition.fromOrdinal(store.getInt(KEY_DANMAKU_POSITION, DanmakuPosition.ABOVE.ordinal))
            } else null
            val oldStripOverhangTenths = 40
            val newStripOverhangTenths = (DanmakuSettings.DEFAULT_STRIP_OVERHANG_DEG * 10f).roundToInt()
            val resetAboveOverhang = store.getInt(KEY_DM_ABOVE_OVERHANG_TENTHS, -1) == oldStripOverhangTenths
            val resetBelowOverhang = store.getInt(KEY_DM_BELOW_OVERHANG_TENTHS, -1) == oldStripOverhangTenths
            store.batch { b ->
                b.putBoolean(KEY_DMZONE_MIGRATED_V2, true)
                if (storedPos == DanmakuPosition.CROSS || storedPos == DanmakuPosition.INSIDE) {
                    b.putInt(KEY_DANMAKU_POSITION, DanmakuPosition.ABOVE.ordinal)
                }
                // A4: Reset stored pre-F3 default strip overhang (4.0 deg = 40 tenths) to new default (10.0 deg = 100 tenths)
                if (resetAboveOverhang) {
                    b.putInt(KEY_DM_ABOVE_OVERHANG_TENTHS, newStripOverhangTenths)
                }
                if (resetBelowOverhang) {
                    b.putInt(KEY_DM_BELOW_OVERHANG_TENTHS, newStripOverhangTenths)
                }
            }
        }
    }

    @JvmStatic
    fun consumeDanmakuMigrationToastPending(store: PrefsStore): Boolean {
        migrateDanmakuZoneIfNeeded(store)
        if (!store.getBoolean(KEY_DMZONE_MIGRATION_TOAST_PENDING, false)) return false
        store.putBoolean(KEY_DMZONE_MIGRATION_TOAST_PENDING, false)
        return true
    }

    @JvmStatic
    fun consumeDanmakuHoverHintAllowed(store: PrefsStore): Boolean {
        val count = store.getInt(KEY_DMZONE_HOVER_HINT_COUNT, 0)
        if (count >= MAX_DMZONE_HOVER_HINTS) return false
        store.putInt(KEY_DMZONE_HOVER_HINT_COUNT, count + 1)
        return true
    }

    /** A8: Reads palette hidden state from the new key (default false = shown; ignores legacy raise-to-show key). */
    @JvmStatic
    fun isPaletteHidden(store: PrefsStore): Boolean = store.getBoolean(
        PreferenceConfiguration.VR_PALETTE_HIDDEN_PREF_STRING,
        PreferenceConfiguration.DEFAULT_VR_PALETTE_HIDDEN,
    )

    /** A8: Persists palette hidden state under the new preference key. */
    @JvmStatic
    fun setPaletteHidden(store: PrefsStore, hidden: Boolean) {
        store.putBoolean(PreferenceConfiguration.VR_PALETTE_HIDDEN_PREF_STRING, hidden)
    }

    /** F1/A8: Returns whether palette is shown (inverse of [isPaletteHidden]). */
    @JvmStatic
    fun isRaiseToShowEnabled(store: PrefsStore): Boolean = !isPaletteHidden(store)

    /** F1/A8: Persists palette visibility toggle when toggled via long-press ≡ in playback. */
    @JvmStatic
    fun setRaiseToShowEnabled(store: PrefsStore, enabled: Boolean) {
        setPaletteHidden(store, !enabled)
    }

    /** §6.3: Left-handed discovery hint (1x ever after 3x mount-hand trigger in 3s). */
    @JvmStatic
    fun consumeLeftHandDiscoveryHint(store: PrefsStore): Boolean {
        if (store.getBoolean(KEY_HINT_LEFT_HAND_DISCOVERY_SHOWN, false)) return false
        store.putBoolean(KEY_HINT_LEFT_HAND_DISCOVERY_SHOWN, true)
        return true
    }

    @JvmStatic
    fun resetDanmakuZoneDefaults(g: GlobalPaletteSettings): GlobalPaletteSettings = g.copy(
        danmakuPosition = DanmakuPosition.ABOVE,
        dmCrossOverhangDeg = DanmakuSettings.DEFAULT_CROSS_OVERHANG_DEG,
        dmAboveOverhangDeg = DanmakuSettings.DEFAULT_STRIP_OVERHANG_DEG,
        dmAboveGapDeg = DanmakuSettings.DEFAULT_STRIP_GAP_DEG,
        dmAboveRows = DanmakuSettings.DEFAULT_STRIP_ROWS,
        dmBelowOverhangDeg = DanmakuSettings.DEFAULT_STRIP_OVERHANG_DEG,
        dmBelowGapDeg = DanmakuSettings.DEFAULT_STRIP_GAP_DEG,
        dmBelowRows = DanmakuSettings.DEFAULT_STRIP_ROWS,
        dmSurroundManual = false,
        dmSurroundAzOffsetDeg = 0.0f,
        dmSurroundElevDeg = DanmakuDepthMath.SURROUND_DEFAULT_CENTER_DEG,
        dmSurroundRadiusM = DanmakuDepthMath.SURROUND_RADIUS_MAX_M,
    )

    /**
     * One-time migration for subtitle position: migrates existing installs to [SubtitlePosition.BELOW]
     * (屏幕下方) once; afterwards explicit user switches to [SubtitlePosition.INSIDE] (画面内) persist.
     */
    @JvmStatic
    fun migrateSubtitlePositionIfNeeded(store: PrefsStore) {
        if (!store.getBoolean(KEY_SUB_POS_MIGRATED_V1, false)) {
            store.batch { b ->
                b.putBoolean(KEY_SUB_POS_MIGRATED_V1, true)
                b.putInt(KEY_SUB_POSITION, SubtitlePosition.BELOW.ordinal)
            }
        }
    }

    /**
     * One-time migration for depth layer default (MEDIUM -> OFF):
     * if a stored depth layer equals [DepthLayerLevel.MEDIUM] and the migration flag is unset,
     * resets it to [DepthLayerLevel.OFF] and stamps the flag (stamped on fresh installs too).
     * Existing SHALLOW/DEEP values and subsequent explicit user choices of MEDIUM are preserved.
     */
    @JvmStatic
    fun migrateDepthLayerIfNeeded(store: PrefsStore) {
        if (!store.getBoolean(KEY_DEPTH_LAYER_MIGRATED_V1, false)) {
            val resetMedium = store.contains(KEY_DEPTH_LAYER)
                && store.getInt(KEY_DEPTH_LAYER, -1) == DepthLayerLevel.MEDIUM.ordinal
            store.batch { b ->
                b.putBoolean(KEY_DEPTH_LAYER_MIGRATED_V1, true)
                if (resetMedium) {
                    b.putInt(KEY_DEPTH_LAYER, DepthLayerLevel.OFF.ordinal)
                }
            }
        }
    }

    @JvmStatic
    fun readGlobal(store: PrefsStore, headset: HeadsetProfile = HeadsetProfile.STANDARD): GlobalPaletteSettings {
        migrateDanmakuZoneIfNeeded(store)
        migrateSubtitlePositionIfNeeded(store)
        migrateDepthLayerIfNeeded(store)
        val snap = StreamSettingsMapper.read(store, headset)
        val passthroughDim = store.getBoolean(
            PreferenceConfiguration.VR_PASSTHROUGH_DIM_PREF_STRING,
            PreferenceConfiguration.DEFAULT_VR_PASSTHROUGH_DIM,
        )
        val env = when (snap.environment) {
            VrEnvironmentPreset.PASSTHROUGH ->
                if (passthroughDim) PaletteEnvironment.DIM else PaletteEnvironment.PASSTHROUGH
            VrEnvironmentPreset.VOID -> PaletteEnvironment.VOID
            VrEnvironmentPreset.HOME_THEATER,
            VrEnvironmentPreset.GRAND_CINEMA,
            VrEnvironmentPreset.SYNTHWAVE -> PaletteEnvironment.THEATER
        }
        val rawFloatPct = store.getInt(KEY_FLOAT_PCT, DanmakuSettings.DEFAULT_FLOAT_PCT)
        val quantizedFloatPct = ((rawFloatPct / 5f).roundToInt() * 5).coerceIn(0, 50)
        // R1: Read local playback screen dimensions from dedicated local keys (falling back to
        // streaming global keys on first run) so local 0.5..40 m / 12..110 deg poses stay isolated.
        val hasLocalDims = store.contains(PreferenceConfiguration.VR_LOCAL_DISTANCE_PREF_STRING)
            || store.contains(PreferenceConfiguration.VR_LOCAL_SCREEN_SIZE_PREF_STRING)
        val localDistM: Float
        val localFovDeg: Float
        // The nominal width stored with them, where it was (else the width they make)
        var localNominalMm = 0
        if (hasLocalDims) {
            localNominalMm = LocalScreenDims.nominalWidthMm(store)
            // Centimetres where they still agree with the decimetre keys, so a screen
            // at 0.54 m comes back at 0.54 m rather than 0.5 m (and 30 deg, not 33.4)
            val localDistCm = LocalScreenDims.distCm(store, snap.actualScreenDistanceDm)
            val localSizeCm = LocalScreenDims.sizeCm(store, snap.actualScreenSizeDm)
            localDistM = ScreenReadout.clampDist(localDistCm / 100f)
            localFovDeg = ScreenReadout.clampDistFov(
                ScreenReadout.fovDegFromFlatWidth(localSizeCm / 100f, localDistM),
            )
        } else {
            localDistM = snap.actualScreenDistanceDm / 10f
            localFovDeg = snap.screenFovDeg
        }
        val giantPrevFov = ScreenReadout.clampDistFov(
            store.getInt(KEY_GIANT_PREV_FOV_TENTHS, (ScreenReadout.FOV_DEFAULT_DEG * 10f).roundToInt()) / 10f,
        )
        val giantPrevDist = ScreenReadout.clampDist(
            store.getInt(KEY_GIANT_PREV_DIST_CM, (ScreenReadout.DIST_DEFAULT_M * 100f).roundToInt()) / 100f,
        )
        return GlobalPaletteSettings(
            defaultStrength = snap.depthStrength,
            floatAuto = store.getBoolean(KEY_FLOAT_AUTO, true),
            floatAutoOffsetSteps = store.getInt(KEY_FLOAT_AUTO_OFFSET, 0)
                .coerceIn(PaletteController.FLOAT_AUTO_MIN_STEPS, PaletteController.FLOAT_AUTO_MAX_STEPS),
            floatFixedSteps = store.getInt(KEY_FLOAT_FIXED_STEPS, 0)
                .coerceIn(0, PaletteController.FLOAT_FIXED_MAX_STEPS),
            depthLayer = DepthLayerLevel.fromOrdinal(store.getInt(KEY_DEPTH_LAYER, DepthLayerLevel.OFF.ordinal)),
            screenFovDeg = localFovDeg,
            screenDistM = localDistM,
            screenCurvaturePct = snap.actualCurvature,
            // On only while the screen is still at the preset's size and distance (2D Settings or
            // a reset elsewhere may have moved it since)
            screenGiant = store.getBoolean(KEY_SCREEN_GIANT, false)
                && abs(localFovDeg - ScreenReadout.GIANT_FOV_DEG) < 0.6f
                && abs(localDistM - ScreenReadout.GIANT_DIST_M) < 0.06f,
            giantPrevFovDeg = giantPrevFov,
            giantPrevDistM = giantPrevDist,
            screenNominalWidthM = ScreenReadout.nominalWidthFor(localNominalMm / 1000f, localFovDeg, localDistM),
            giantPrevNominalWidthM = ScreenReadout.nominalWidthFor(
                store.getInt(KEY_GIANT_PREV_NOMINAL_MM, 0) / 1000f, giantPrevFov, giantPrevDist,
            ),
            immersiveOwnPass = store.getBoolean(KEY_IMMERSIVE_OWN_PASS, false),
            immersiveComfort = readImmersiveComfort(store),
            environment = env,
            danmakuOn = store.getBoolean(KEY_DANMAKU_ON, true),
            danmakuArea = DanmakuArea.fromOrdinal(store.getInt(KEY_DANMAKU_AREA, DanmakuArea.HALF.ordinal)),
            danmakuOpacityPct = store.getInt(KEY_DANMAKU_OPACITY, PaletteController.DEFAULT_DANMAKU_OPACITY)
                .coerceIn(20, 100),
            danmakuSize = TextSizeTier.fromOrdinal(store.getInt(KEY_DANMAKU_SIZE, TextSizeTier.MEDIUM.ordinal)),
            danmakuSpeed = DanmakuSpeed.fromOrdinal(store.getInt(KEY_DANMAKU_SPEED, DanmakuSpeed.NORMAL.ordinal)),
            danmakuBlockMask = store.getInt(KEY_DANMAKU_BLOCK_MASK, 0) and DanmakuBlockFlags.ALL_MASK,
            danmakuDensity = DanmakuDensity.fromOrdinal(store.getInt(KEY_DANMAKU_DENSITY, DanmakuDensity.MEDIUM.ordinal)),
            danmakuMergeDuplicates = store.getBoolean(KEY_DANMAKU_MERGE_DUPLICATES, true),
            danmakuCurvatureMode = DanmakuCurvatureMode.fromOrdinal(
                store.getInt(KEY_DANMAKU_CURVE_MODE, DanmakuCurvatureMode.FOLLOW_SCREEN.ordinal),
            ),
            danmakuCustomCurvaturePct = ScreenReadout.quantizeCurvature(
                store.getInt(KEY_DANMAKU_CUSTOM_CURVE_PCT, 0),
            ),
            subtitleTextSize = TextSizeTier.fromOrdinal(store.getInt(KEY_SUB_TEXT_SIZE, TextSizeTier.MEDIUM.ordinal)),
            subtitleBitmapScalePct = store.getInt(KEY_SUB_BITMAP_SCALE, PaletteController.DEFAULT_SUB_BITMAP_SCALE)
                .coerceIn(70, 150),
            subtitlePosDeg = (store.getInt(KEY_SUB_POS_TENTHS, 20).coerceIn(10, 120)) / 10f,
            subtitlePosition = SubtitlePosition.fromOrdinal(
                store.getInt(KEY_SUB_POSITION, SubtitlePosition.BELOW.ordinal),
            ),
            paletteOnRightHand = store.getBoolean(
                PreferenceConfiguration.VR_PALETTE_HAND_RIGHT_PREF_STRING,
                PreferenceConfiguration.DEFAULT_VR_PALETTE_HAND_RIGHT,
            ),
            subtitleBackground = SubtitleBackgroundMode.fromOrdinal(
                store.getInt(KEY_SUB_BACKGROUND, SubtitleBackgroundMode.NONE.ordinal),
            ),
            subtitleCurvatureMode = DanmakuCurvatureMode.fromOrdinal(
                store.getInt(KEY_SUB_CURVE_MODE, DanmakuCurvatureMode.FOLLOW_SCREEN.ordinal),
            ),
            subtitleCustomCurvaturePct = ScreenReadout.quantizeCurvature(
                store.getInt(KEY_SUB_CUSTOM_CURVE_PCT, 0),
            ),
            subtitleDefaultLang = SubtitleDefaultLang.fromOrdinal(
                store.getInt(KEY_SUB_DEFAULT_LANG, SubtitleDefaultLang.SYSTEM.ordinal),
            ),
            floatPct = quantizedFloatPct,
            danmakuPosition = DanmakuPosition.fromOrdinal(
                store.getInt(KEY_DANMAKU_POSITION, DanmakuPosition.ABOVE.ordinal),
            ),
            dmCrossOverhangDeg = (store.getInt(KEY_DM_CROSS_OVERHANG_TENTHS, 100).coerceIn(40, 250)) / 10f,
            dmAboveOverhangDeg = (store.getInt(KEY_DM_ABOVE_OVERHANG_TENTHS, 100).coerceIn(40, 250)) / 10f,
            dmAboveGapDeg = (store.getInt(KEY_DM_ABOVE_GAP_TENTHS, 10).coerceIn(10, 60)) / 10f,
            dmAboveRows = store.getInt(KEY_DM_ABOVE_ROWS, 3).coerceIn(1, 5),
            dmBelowOverhangDeg = (store.getInt(KEY_DM_BELOW_OVERHANG_TENTHS, 100).coerceIn(40, 250)) / 10f,
            dmBelowGapDeg = (store.getInt(KEY_DM_BELOW_GAP_TENTHS, 10).coerceIn(10, 60)) / 10f,
            dmBelowRows = store.getInt(KEY_DM_BELOW_ROWS, 3).coerceIn(1, 5),
            dmSurroundManual = store.getBoolean(KEY_DM_SURROUND_MANUAL, false),
            dmSurroundAzOffsetDeg = (store.getInt(KEY_DM_SURROUND_AZ_OFFSET_TENTHS, 0).coerceIn(-1800, 1800)) / 10f,
            dmSurroundElevDeg = (store.getInt(KEY_DM_SURROUND_ELEV_TENTHS, -280).coerceIn(-700, 700)) / 10f,
            dmSurroundRadiusM = (store.getInt(KEY_DM_SURROUND_RADIUS_CM, 180).coerceIn(80, 600)) / 100f,
            danmakuBackingMode = DanmakuBackingMode.fromOrdinal(
                store.getInt(KEY_DANMAKU_BACKING_MODE, DanmakuBackingMode.AUTO.ordinal),
            ),
            danmakuShadowOn = store.getBoolean(KEY_DANMAKU_SHADOW_ON, false),
            debugLiftInsideCap = store.getBoolean(KEY_DEBUG_LIFT_INSIDE_CAP, false),
            screenNearSaved = readSavedScreenNear(store),
        )
    }

    /**
     * The near-screen state saved with the screen's placement (`XrRenderer.saveScreenPose`), read
     * from the key the local restore reads (the local one, else the streaming one), so Kotlin
     * starts in the state native restores. Null where none was saved: no placement yet, or one
     * saved before the state was.
     */
    @JvmStatic
    fun readSavedScreenNear(store: PrefsStore): Boolean? {
        val saved = store.getString(PreferenceConfiguration.VR_LOCAL_SCREEN_POSE_PREF_STRING, null)
            ?: store.getString(PreferenceConfiguration.VR_SCREEN_POSE_PREF_STRING, null)
            ?: return null
        val near = FloatArray(3)
        val ok = ScreenReadout.parseSavedPose(saved, FloatArray(10), BooleanArray(1), FloatArray(4), near)
        return if (ok && near[2] != 0.0f) near[0] >= 0.5f else null
    }

    /**
     * The 舒适 tab's values, each a whole number of steps held to its slider's range; a viewer
     * who never moved one gets the player's own default.
     */
    @JvmStatic
    fun readImmersiveComfort(store: PrefsStore): ImmersiveComfortSettings {
        var s = ImmersiveComfortSettings()
        for (r in ImmersiveComfortRow.entries) {
            s = s.with(r, store.getInt(r.prefKey, r.defaultSteps))
        }
        return s
    }

    /** Saves [controller]'s persisted global settings (excluding runtime environment fallbacks). */
    @JvmStatic
    fun saveGlobal(store: PrefsStore, controller: PaletteController) {
        saveGlobal(store, controller.persistedGlobal())
    }

    @JvmStatic
    fun saveGlobal(store: PrefsStore, settings: GlobalPaletteSettings) {
        // Resolve current environment/room BEFORE opening batch editor so reads see committed state
        val currentEnvId = EnvironmentIds.listValue(store.asSharedPreferences()).toIntOrNull()
            ?: PreferenceConfiguration.VR_ENV_VOID
        val targetRoomId = if (settings.environment == PaletteEnvironment.THEATER) {
            rememberedRoomEnvId(store)
        } else {
            PreferenceConfiguration.VR_ENV_HOME_THEATER
        }
        val clampedDist = ScreenReadout.clampDist(settings.screenDistM)
        val clampedFov = ScreenReadout.clampDistFov(settings.screenFovDeg)
        val flatW = ScreenReadout.flatWidthMeters(clampedFov, clampedDist)
        val curvePct = ScreenReadout.quantizeCurvature(settings.screenCurvaturePct)

        store.batch { b ->
            b.putBoolean(KEY_DMZONE_MIGRATED_V1, true)
            b.putBoolean(KEY_DMZONE_MIGRATED_V2, true)
            b.putBoolean(KEY_FLOAT_AUTO, settings.floatAuto)
            b.putInt(KEY_FLOAT_AUTO_OFFSET, settings.floatAutoOffsetSteps)
            b.putInt(KEY_FLOAT_FIXED_STEPS, settings.floatFixedSteps)
            b.putInt(KEY_FLOAT_PCT, ((settings.floatPct / 5f).roundToInt() * 5).coerceIn(0, 50))
            b.putBoolean(KEY_DEPTH_LAYER_MIGRATED_V1, true)
            b.putInt(KEY_DEPTH_LAYER, settings.depthLayer.ordinal)

            // R1: Persist local playback screen distance/size into dedicated local keys so wide
            // local poses (0.5..40 m, 12..110 deg) never contaminate PC streaming's global keys.
            LocalScreenDims.putDistM(b, clampedDist)
            LocalScreenDims.putSizeM(b, flatW)
            LocalScreenDims.putNominalWidthM(b,
                ScreenReadout.keptNominalWidth(settings.screenNominalWidthM, clampedFov, clampedDist))
            b.putInt(PreferenceConfiguration.VR_CURVATURE_PREF_STRING, curvePct)
            b.putBoolean(KEY_SCREEN_GIANT, settings.screenGiant)
            b.putBoolean(KEY_IMMERSIVE_OWN_PASS, settings.immersiveOwnPass)
            // The 舒适 tab, one whole number of steps a slider (ImmersiveComfortRow.prefKey)
            for (r in ImmersiveComfortRow.entries) {
                b.putInt(r.prefKey, settings.immersiveComfort.steps(r))
            }
            b.putInt(KEY_GIANT_PREV_FOV_TENTHS,
                (ScreenReadout.clampDistFov(settings.giantPrevFovDeg) * 10f).roundToInt())
            b.putInt(KEY_GIANT_PREV_DIST_CM,
                (ScreenReadout.clampDist(settings.giantPrevDistM) * 100f).roundToInt())
            b.putInt(KEY_GIANT_PREV_NOMINAL_MM, (ScreenReadout.keptNominalWidth(
                settings.giantPrevNominalWidthM,
                ScreenReadout.clampDistFov(settings.giantPrevFovDeg),
                ScreenReadout.clampDist(settings.giantPrevDistM),
            ) * 1000f).roundToInt())

            if (PreferenceConfiguration.isRoomEnvironment(currentEnvId)) {
                b.putInt(KEY_LAST_ROOM_ENV_ID, currentEnvId)
            }
            val envPreset = when (settings.environment) {
                PaletteEnvironment.PASSTHROUGH -> {
                    b.putBoolean(PreferenceConfiguration.VR_PASSTHROUGH_DIM_PREF_STRING, false)
                    VrEnvironmentPreset.PASSTHROUGH
                }
                PaletteEnvironment.DIM -> {
                    b.putBoolean(PreferenceConfiguration.VR_PASSTHROUGH_DIM_PREF_STRING, true)
                    VrEnvironmentPreset.PASSTHROUGH
                }
                PaletteEnvironment.THEATER -> {
                    b.putBoolean(PreferenceConfiguration.VR_PASSTHROUGH_DIM_PREF_STRING, false)
                    VrEnvironmentPreset.fromEnvId(targetRoomId)
                }
                PaletteEnvironment.VOID -> {
                    b.putBoolean(PreferenceConfiguration.VR_PASSTHROUGH_DIM_PREF_STRING, false)
                    VrEnvironmentPreset.VOID
                }
            }
            b.putInt(PreferenceConfiguration.VR_ENVIRONMENT_ID_PREF_STRING, envPreset.envId)
            b.putBoolean(
                PreferenceConfiguration.VR_PASSTHROUGH_PREF_STRING,
                envPreset.envId == PreferenceConfiguration.VR_ENV_PASSTHROUGH,
            )

            // Danmaku & subtitle global prefs
            b.putBoolean(KEY_DANMAKU_ON, settings.danmakuOn)
            b.putInt(KEY_DANMAKU_AREA, settings.danmakuArea.ordinal)
            b.putInt(KEY_DANMAKU_OPACITY, settings.danmakuOpacityPct)
            b.putInt(KEY_DANMAKU_SIZE, settings.danmakuSize.ordinal)
            b.putInt(KEY_DANMAKU_SPEED, settings.danmakuSpeed.ordinal)
            b.putInt(KEY_DANMAKU_BLOCK_MASK, settings.danmakuBlockMask and DanmakuBlockFlags.ALL_MASK)
            b.putInt(KEY_DANMAKU_DENSITY, settings.danmakuDensity.ordinal)
            b.putBoolean(KEY_DANMAKU_MERGE_DUPLICATES, settings.danmakuMergeDuplicates)
            b.putInt(KEY_DANMAKU_CURVE_MODE, settings.danmakuCurvatureMode.ordinal)
            b.putInt(KEY_DANMAKU_CUSTOM_CURVE_PCT, ScreenReadout.quantizeCurvature(settings.danmakuCustomCurvaturePct))
            b.putInt(KEY_DANMAKU_POSITION, settings.danmakuPosition.ordinal)
            b.putInt(KEY_DM_CROSS_OVERHANG_TENTHS, (settings.dmCrossOverhangDeg * 10f).roundToInt().coerceIn(40, 250))
            b.putInt(KEY_DM_ABOVE_OVERHANG_TENTHS, (settings.dmAboveOverhangDeg * 10f).roundToInt().coerceIn(0, 250))
            b.putInt(KEY_DM_ABOVE_GAP_TENTHS, (settings.dmAboveGapDeg * 10f).roundToInt().coerceIn(-30, 60))
            b.putInt(KEY_DM_ABOVE_ROWS, settings.dmAboveRows.coerceIn(1, 5))
            b.putInt(KEY_DM_BELOW_OVERHANG_TENTHS, (settings.dmBelowOverhangDeg * 10f).roundToInt().coerceIn(0, 250))
            b.putInt(KEY_DM_BELOW_GAP_TENTHS, (settings.dmBelowGapDeg * 10f).roundToInt().coerceIn(5, 60))
            b.putInt(KEY_DM_BELOW_ROWS, settings.dmBelowRows.coerceIn(1, 5))
            var wrappedAz = settings.dmSurroundAzOffsetDeg
            while (wrappedAz > 180f) wrappedAz -= 360f
            while (wrappedAz <= -180f) wrappedAz += 360f
            b.putBoolean(KEY_DM_SURROUND_MANUAL, settings.dmSurroundManual)
            b.putInt(KEY_DM_SURROUND_AZ_OFFSET_TENTHS, (wrappedAz * 10f).roundToInt().coerceIn(-1800, 1800))
            b.putInt(KEY_DM_SURROUND_ELEV_TENTHS, (settings.dmSurroundElevDeg * 10f).roundToInt().coerceIn(-700, 700))
            b.putInt(KEY_DM_SURROUND_RADIUS_CM, (settings.dmSurroundRadiusM * 100f).roundToInt().coerceIn(80, 600))
            b.putInt(KEY_DANMAKU_BACKING_MODE, settings.danmakuBackingMode.ordinal)
            b.putBoolean(KEY_DANMAKU_SHADOW_ON, settings.danmakuShadowOn)
            b.putBoolean(KEY_DEBUG_LIFT_INSIDE_CAP, settings.debugLiftInsideCap)

            b.putInt(KEY_SUB_TEXT_SIZE, settings.subtitleTextSize.ordinal)
            b.putInt(KEY_SUB_BITMAP_SCALE, settings.subtitleBitmapScalePct)
            b.putInt(KEY_SUB_POS_TENTHS, (settings.subtitlePosDeg * 10f).roundToInt())
            b.putBoolean(KEY_SUB_POS_MIGRATED_V1, true)
            b.putInt(KEY_SUB_POSITION, settings.subtitlePosition.ordinal)
            b.putInt(KEY_SUB_BACKGROUND, settings.subtitleBackground.ordinal)
            b.putInt(KEY_SUB_CURVE_MODE, settings.subtitleCurvatureMode.ordinal)
            b.putInt(KEY_SUB_CUSTOM_CURVE_PCT, ScreenReadout.quantizeCurvature(settings.subtitleCustomCurvaturePct))
            b.putInt(KEY_SUB_DEFAULT_LANG, settings.subtitleDefaultLang.ordinal)
        }
    }

    @JvmStatic
    fun isScreenGestureHintSeen(store: PrefsStore): Boolean =
        store.getBoolean(PreferenceConfiguration.VR_SCREEN_GESTURE_HINT_SEEN_PREF_STRING, false)

    @JvmStatic
    fun markScreenGestureHintSeen(store: PrefsStore) {
        store.putBoolean(PreferenceConfiguration.VR_SCREEN_GESTURE_HINT_SEEN_PREF_STRING, true)
    }

    /** Resolves which OpenXR environment cell ID `PaletteEnvironment.THEATER` activates. */
    @JvmStatic
    fun rememberedRoomEnvId(store: PrefsStore): Int {
        val current = EnvironmentIds.listValue(store.asSharedPreferences()).toIntOrNull() ?: -1
        if (PreferenceConfiguration.isRoomEnvironment(current)) return current
        val stored = store.getInt(KEY_LAST_ROOM_ENV_ID, PreferenceConfiguration.VR_ENV_HOME_THEATER)
        return if (PreferenceConfiguration.isRoomEnvironment(stored)) stored
        else PreferenceConfiguration.VR_ENV_HOME_THEATER
    }

    /** Resolves the native ENV_CELL_* index for a [PaletteEnvironment]. */
    @JvmStatic
    fun envCellFor(store: PrefsStore, env: PaletteEnvironment): Int = when (env) {
        PaletteEnvironment.PASSTHROUGH,
        PaletteEnvironment.DIM -> EnvironmentIds.cellForId(PreferenceConfiguration.VR_ENV_PASSTHROUGH)
        PaletteEnvironment.THEATER -> EnvironmentIds.cellForId(rememberedRoomEnvId(store))
        PaletteEnvironment.VOID -> EnvironmentIds.cellForId(PreferenceConfiguration.VR_ENV_VOID)
    }

    @JvmStatic
    fun readVideoOverrides(videoStore: PrefsStore, videoKey: String): VideoPaletteOverrides {
        val prefix = "$videoKey|"
        val strengthKey = "${prefix}strength"
        val sourceKey = "${prefix}source"
        val subKey = "${prefix}sub"
        val audioKey = "${prefix}audio"
        val noticeKey = "${prefix}strength_notice"
        val subOffsetKey = "${prefix}sub_offset_ms"
        val immersiveLayoutKey = "${prefix}immersive_layout"

        val strength = if (videoStore.contains(strengthKey)) {
            val ord = videoStore.getInt(strengthKey, -1)
            DepthStrength.entries.getOrNull(ord)
        } else null
        val sourceFormat = if (videoStore.contains(sourceKey)) {
            StereoSourceFormat.fromCode(videoStore.getInt(sourceKey, StereoSourceFormat.AUTO.nativeCode))
        } else null
        val subId = videoStore.getString(subKey, null)
        val audioId = videoStore.getString(audioKey, null)
        val noticeShown = videoStore.getBoolean(noticeKey, false)
        val subOffsetMs = if (videoStore.contains(subOffsetKey)) {
            SubtitleSettings.clampOffsetMs(videoStore.getInt(subOffsetKey, 0).toLong())
        } else 0L
        val immersiveLayout = if (videoStore.contains(immersiveLayoutKey)) {
            ImmersiveLayout.fromCode(videoStore.getInt(immersiveLayoutKey, -1))
        } else null
        return VideoPaletteOverrides(
            strength = strength,
            sourceFormat = sourceFormat,
            subtitleId = subId,
            audioId = audioId,
            strengthNoticeShown = noticeShown,
            subtitleOffsetMs = subOffsetMs,
            immersiveLayout = immersiveLayout,
        )
    }

    @JvmStatic
    fun saveVideoOverrides(videoStore: PrefsStore, videoKey: String, overrides: VideoPaletteOverrides) {
        val prefix = "$videoKey|"
        val strengthKey = "${prefix}strength"
        val sourceKey = "${prefix}source"
        val subKey = "${prefix}sub"
        val audioKey = "${prefix}audio"
        val noticeKey = "${prefix}strength_notice"
        val subOffsetKey = "${prefix}sub_offset_ms"
        val immersiveLayoutKey = "${prefix}immersive_layout"

        videoStore.batch { b ->
            if (overrides.strength != null) b.putInt(strengthKey, overrides.strength.ordinal)
            else b.remove(strengthKey)

            if (overrides.sourceFormat != null) b.putInt(sourceKey, overrides.sourceFormat.nativeCode)
            else b.remove(sourceKey)

            if (overrides.subtitleId != null) b.putString(subKey, overrides.subtitleId)
            else b.remove(subKey)

            if (overrides.audioId != null) b.putString(audioKey, overrides.audioId)
            else b.remove(audioKey)

            if (overrides.strengthNoticeShown) b.putBoolean(noticeKey, true)
            else b.remove(noticeKey)

            val clampedOffset = SubtitleSettings.clampOffsetMs(overrides.subtitleOffsetMs)
            if (clampedOffset != 0L) b.putInt(subOffsetKey, clampedOffset.toInt())
            else b.remove(subOffsetKey)

            if (overrides.immersiveLayout != null) b.putInt(immersiveLayoutKey, overrides.immersiveLayout.nativeCode)
            else b.remove(immersiveLayoutKey)
        }
    }

    /** Reads the local-playback passthrough window config (isolated from Dreama Host / Moonlight). */
    @JvmStatic
    fun readPassthroughWindow(store: PrefsStore): PassthroughWindowConfig =
        PassthroughWindowStore.read(store, com.limelight.binding.video.XrShared.SESSION_KIND_LOCAL_FILE)

    /** Saves the local-playback passthrough window config (isolated from Dreama Host / Moonlight). */
    @JvmStatic
    fun savePassthroughWindow(store: PrefsStore, config: PassthroughWindowConfig) {
        PassthroughWindowStore.save(store, com.limelight.binding.video.XrShared.SESSION_KIND_LOCAL_FILE, config)
    }
}
