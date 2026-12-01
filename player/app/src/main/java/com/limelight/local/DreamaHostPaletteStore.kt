package com.limelight.local

import com.limelight.binding.video.EnvironmentIds
import com.limelight.binding.video.ScreenReadout
import com.limelight.binding.video.XrShared
import com.limelight.headset.HeadsetProfile
import com.limelight.local.stream.DepthStrength
import com.limelight.local.stream.PrefsStore
import com.limelight.local.stream.StreamSettingsMapper
import com.limelight.preferences.PreferenceConfiguration
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * Per-kind persisted VR UI settings for Dreama Host Mac streaming sessions.
 *
 * Isolation & sharing policy:
 * - **Dreama Host per-kind**: environment (defaults to [PaletteEnvironment.THEATER] /
 *   [PreferenceConfiguration.VR_ENV_HOME_THEATER], never passthrough), cinema room choice
 *   (家庭影院 / 巨幕影厅 / 霓虹空间), flat desktop screen size/distance/curvature/巨幕,
 *   3D strength / depth layer / convergence, and desktop picture adjustments
 *   (`vr_dreama_host_picture_*`: brightness / contrast / gamma / saturation). Never overwrites
 *   local-film or Moonlight keys.
 * - **Shared device-wide**: palette hand mount (`VR_PALETTE_HAND_RIGHT`), raise-to-show
 *   (`VR_PALETTE_HIDDEN`), hand mode (`VR_CONTROLLER_*`), and Dreama Host streaming settings
 *   (`DreamaHostSettings.depthAlign` / `statsOverlay`).
 */
data class DreamaHostUiState(
    val environment: PaletteEnvironment = PaletteEnvironment.THEATER,
    val roomEnvId: Int = PreferenceConfiguration.VR_ENV_HOME_THEATER,
    val screenFovDeg: Float = PaletteController.DEFAULT_FOV_DEG,
    val screenDistM: Float = PaletteController.DEFAULT_DIST_M,
    val screenCurvaturePct: Int = 0,
    val screenNominalWidthM: Float = 0f,
    val screenGiant: Boolean = false,
    val giantPrevFovDeg: Float = PaletteController.DEFAULT_FOV_DEG,
    val giantPrevDistM: Float = PaletteController.DEFAULT_DIST_M,
    val giantPrevNominalWidthM: Float = 0f,
    val depthStrength: DepthStrength = DepthStrength.STANDARD,
    val depthLayer: DepthLayerLevel = DepthLayerLevel.OFF,
    val convergencePct: Int = DreamaHostPaletteStore.DEFAULT_CONVERGENCE_PCT,
    val pictureBrightness: Int = XrShared.PICTURE_BRIGHTNESS_DEFAULT,
    val pictureContrast: Int = XrShared.PICTURE_CONTRAST_DEFAULT,
    val pictureGamma: Int = XrShared.PICTURE_GAMMA_DEFAULT,
    val pictureSaturation: Int = XrShared.PICTURE_SATURATION_DEFAULT,
    val paletteOnRightHand: Boolean = PreferenceConfiguration.DEFAULT_VR_PALETTE_HAND_RIGHT,
    val multiScreenCount: Int = DreamaHostPaletteStore.DEFAULT_MULTI_SCREEN_COUNT,
    val extraScreenFps: Int = DreamaHostPaletteStore.DEFAULT_EXTRA_SCREEN_FPS,
    val extraScreenPlacements: Map<Int, ExtraScreenPlacement> = emptyMap(),
) {
    /** Native `ENV_CELL_*` index for this state's environment & room choice. */
    fun envCell(): Int = when (environment) {
        PaletteEnvironment.PASSTHROUGH,
        PaletteEnvironment.DIM -> EnvironmentIds.cellForId(PreferenceConfiguration.VR_ENV_PASSTHROUGH)
        PaletteEnvironment.THEATER -> EnvironmentIds.cellForId(
            if (PreferenceConfiguration.isRoomEnvironment(roomEnvId)) roomEnvId
            else PreferenceConfiguration.VR_ENV_HOME_THEATER,
        )
        PaletteEnvironment.VOID -> EnvironmentIds.cellForId(PreferenceConfiguration.VR_ENV_VOID)
    }

    /** Whether passthrough dimmer layer should be active for this environment. */
    val passthroughDim: Boolean
        get() = environment == PaletteEnvironment.DIM

    /** Picture grade array in `XrShared.PICTURE_*` lane order for `XrRenderer.setPicture`. */
    fun pictureArray(): IntArray = intArrayOf(
        PreferenceConfiguration.clampPicture(XrShared.PICTURE_BRIGHTNESS, pictureBrightness),
        PreferenceConfiguration.clampPicture(XrShared.PICTURE_CONTRAST, pictureContrast),
        PreferenceConfiguration.clampPicture(XrShared.PICTURE_GAMMA, pictureGamma),
        PreferenceConfiguration.clampPicture(XrShared.PICTURE_SATURATION, pictureSaturation),
    )

    /** Builds a [GlobalPaletteSettings] view for driving the shared [PaletteController]. */
    fun toGlobalPaletteSettings(): GlobalPaletteSettings = GlobalPaletteSettings(
        defaultStrength = depthStrength,
        depthLayer = depthLayer,
        screenFovDeg = screenFovDeg,
        screenDistM = screenDistM,
        screenCurvaturePct = screenCurvaturePct,
        screenGiant = screenGiant,
        giantPrevFovDeg = giantPrevFovDeg,
        giantPrevDistM = giantPrevDistM,
        screenNominalWidthM = screenNominalWidthM,
        giantPrevNominalWidthM = giantPrevNominalWidthM,
        environment = environment,
        paletteOnRightHand = paletteOnRightHand,
    )
}

/**
 * Persisted world-locked placement for one Dreama Host extra virtual screen (`screenIndex >= 1`),
 * stored in the exact same reference frame and pose format (`ScreenReadout.formatSavedPose`) as
 * primary's saved pose.
 */
data class ExtraScreenPlacement(
    val screenIndex: Int,
    val pose: FloatArray,
    val hasExplicitPitch: Boolean = false,
    val faceRef: FloatArray? = null,
    val nominalWidthM: Float = 0f,
) {
    override fun equals(other: Any?): Boolean {
        if (this === other) return true
        if (other !is ExtraScreenPlacement) return false
        return screenIndex == other.screenIndex &&
            pose.contentEquals(other.pose) &&
            hasExplicitPitch == other.hasExplicitPitch &&
            ((faceRef == null && other.faceRef == null) ||
                (faceRef != null && other.faceRef != null && faceRef.contentEquals(other.faceRef))) &&
            nominalWidthM == other.nominalWidthM
    }

    override fun hashCode(): Int {
        var result = screenIndex
        result = 31 * result + pose.contentHashCode()
        result = 31 * result + hasExplicitPitch.hashCode()
        result = 31 * result + (faceRef?.contentHashCode() ?: 0)
        result = 31 * result + nominalWidthM.hashCode()
        return result
    }
}

object DreamaHostPaletteStore {
    const val DEFAULT_CONVERGENCE_PCT = 50
    const val DEFAULT_MULTI_SCREEN_COUNT = 1
    const val DEFAULT_EXTRA_SCREEN_FPS = 30
    const val EXTRA_SCREEN_FPS_HIGH = 60
    const val SOFT_HINT_SCREEN_THRESHOLD = 3
    const val MAX_STORED_SCREENS = 256

    const val KEY_ENV = "vr_dreama_host_env"
    const val KEY_ROOM_ENV_ID = "vr_dreama_host_room_env_id"
    const val KEY_SCREEN_FOV_TENTHS = "vr_dreama_host_screen_fov_tenths"
    const val KEY_SCREEN_DIST_CM = "vr_dreama_host_screen_dist_cm"
    const val KEY_SCREEN_NOMINAL_MM = "vr_dreama_host_screen_nominal_mm"
    const val KEY_SCREEN_CURVATURE = "vr_dreama_host_screen_curvature"
    const val KEY_SCREEN_GIANT = "vr_dreama_host_screen_giant"
    const val KEY_GIANT_PREV_FOV_TENTHS = "vr_dreama_host_giant_prev_fov_tenths"
    const val KEY_GIANT_PREV_DIST_CM = "vr_dreama_host_giant_prev_dist_cm"
    const val KEY_GIANT_PREV_NOMINAL_MM = "vr_dreama_host_giant_prev_nominal_mm"
    const val KEY_3D_STRENGTH = "vr_dreama_host_3d_strength"
    const val KEY_DEPTH_LAYER = "vr_dreama_host_depth_layer"
    const val KEY_CONVERGENCE = "vr_dreama_host_convergence"
    const val KEY_PICTURE_BRIGHTNESS = "vr_dreama_host_picture_brightness"
    const val KEY_PICTURE_CONTRAST = "vr_dreama_host_picture_contrast"
    const val KEY_PICTURE_GAMMA = "vr_dreama_host_picture_gamma"
    const val KEY_PICTURE_SATURATION = "vr_dreama_host_picture_saturation"
    const val KEY_MULTI_SCREEN_COUNT = "vr_dreama_host_multi_screen_count"
    const val KEY_EXTRA_SCREEN_FPS = "vr_dreama_host_extra_screen_fps"
    const val KEY_EXTRA_SCREEN_POSE_INDICES = "vr_dreama_host_extra_screen_pose_indices"
    const val KEY_EXTRA_SCREEN_POSE_PREFIX = "vr_dreama_host_extra_screen_pose_"
    const val KEY_EXTRA_SCREEN_NOMINAL_PREFIX = "vr_dreama_host_extra_screen_nominal_mm_"

    /**
     * Effective maximum total screens (primary + extra virtual screens) allowed by the
     * runtime limits reported by Mac (`HELLO_ACK`) and headset (`xr_swapchain_budget`).
     */
    @JvmStatic
    fun effectiveMaxTotalScreens(
        macSupportsMultiScreen: Boolean,
        macMaxExtraScreens: Int,
        headsetMaxExtraScreens: Int,
    ): Int {
        if (!macSupportsMultiScreen || macMaxExtraScreens <= 0 || headsetMaxExtraScreens <= 0) {
            return 1
        }
        return 1 + minOf(macMaxExtraScreens, headsetMaxExtraScreens).coerceAtMost(255)
    }

    @JvmStatic
    fun sanitizeExtraScreenFps(fps: Int): Int =
        if (fps >= EXTRA_SCREEN_FPS_HIGH) EXTRA_SCREEN_FPS_HIGH else DEFAULT_EXTRA_SCREEN_FPS

    /** Ordered list of selectable 3D room environment IDs for Dreama Host's room picker. */
    @JvmField
    val ROOM_ENV_IDS: IntArray = intArrayOf(
        PreferenceConfiguration.VR_ENV_HOME_THEATER,
        PreferenceConfiguration.VR_ENV_GRAND_CINEMA,
        PreferenceConfiguration.VR_ENV_SYNTHWAVE,
    )

    @JvmStatic
    fun roomIndexForEnvId(envId: Int): Int {
        val idx = ROOM_ENV_IDS.indexOf(envId)
        return if (idx >= 0) idx else 0
    }

    @JvmStatic
    fun roomEnvIdForIndex(index: Int): Int =
        ROOM_ENV_IDS.getOrElse(index) { PreferenceConfiguration.VR_ENV_HOME_THEATER }

    @JvmStatic
    @JvmOverloads
    fun read(
        store: PrefsStore,
        headset: HeadsetProfile = HeadsetProfile.STANDARD,
        depthModel: String? = null,
    ): DreamaHostUiState {
        val env = if (store.contains(KEY_ENV)) {
            PaletteEnvironment.fromOrdinal(store.getInt(KEY_ENV, PaletteEnvironment.THEATER.ordinal))
        } else {
            // Default to the cinema room (影院), never passthrough.
            PaletteEnvironment.THEATER
        }
        val rawRoom = store.getInt(KEY_ROOM_ENV_ID, PreferenceConfiguration.VR_ENV_HOME_THEATER)
        val roomEnvId = if (PreferenceConfiguration.isRoomEnvironment(rawRoom)) {
            rawRoom
        } else {
            PreferenceConfiguration.VR_ENV_HOME_THEATER
        }

        val fovDeg = ScreenReadout.clampDistFov(
            store.getInt(KEY_SCREEN_FOV_TENTHS, (PaletteController.DEFAULT_FOV_DEG * 10f).roundToInt()) / 10f,
        )
        val distM = ScreenReadout.clampDist(
            store.getInt(KEY_SCREEN_DIST_CM, (PaletteController.DEFAULT_DIST_M * 100f).roundToInt()) / 100f,
        )
        val storedNominalMm = store.getInt(KEY_SCREEN_NOMINAL_MM, 0)
        val nominalW = ScreenReadout.keptNominalWidth(storedNominalMm / 1000f, fovDeg, distM)
        val curvePct = ScreenReadout.quantizeCurvature(store.getInt(KEY_SCREEN_CURVATURE, 0))

        val savedGiant = store.getBoolean(KEY_SCREEN_GIANT, false)
        val screenGiant = savedGiant &&
            abs(fovDeg - ScreenReadout.GIANT_FOV_DEG) < 0.5f &&
            abs(distM - ScreenReadout.GIANT_DIST_M) < 0.5f
        val giantPrevFov = ScreenReadout.clampDistFov(
            store.getInt(KEY_GIANT_PREV_FOV_TENTHS, (PaletteController.DEFAULT_FOV_DEG * 10f).roundToInt()) / 10f,
        )
        val giantPrevDist = ScreenReadout.clampDist(
            store.getInt(KEY_GIANT_PREV_DIST_CM, (PaletteController.DEFAULT_DIST_M * 100f).roundToInt()) / 100f,
        )
        val giantPrevNominal = ScreenReadout.keptNominalWidth(
            store.getInt(KEY_GIANT_PREV_NOMINAL_MM, 0) / 1000f,
            giantPrevFov,
            giantPrevDist,
        )

        val defaultStrength = StreamSettingsMapper.read(store, headset).depthStrength
        val strength = if (store.contains(KEY_3D_STRENGTH)) {
            val ord = store.getInt(KEY_3D_STRENGTH, defaultStrength.ordinal)
            DepthStrength.entries.getOrElse(ord) { defaultStrength }
        } else {
            defaultStrength
        }
        val depthLayer = DepthLayerLevel.fromOrdinal(
            store.getInt(KEY_DEPTH_LAYER, DepthLayerLevel.OFF.ordinal),
        )
        val defaultConv = PreferenceConfiguration.defaultConvergence(depthModel).coerceIn(10, 90)
        val convergencePct = store.getInt(KEY_CONVERGENCE, defaultConv).coerceIn(10, 90)

        val brightness = PreferenceConfiguration.clampPicture(
            XrShared.PICTURE_BRIGHTNESS,
            store.getInt(KEY_PICTURE_BRIGHTNESS, XrShared.PICTURE_BRIGHTNESS_DEFAULT),
        )
        val contrast = PreferenceConfiguration.clampPicture(
            XrShared.PICTURE_CONTRAST,
            store.getInt(KEY_PICTURE_CONTRAST, XrShared.PICTURE_CONTRAST_DEFAULT),
        )
        val gamma = PreferenceConfiguration.clampPicture(
            XrShared.PICTURE_GAMMA,
            store.getInt(KEY_PICTURE_GAMMA, XrShared.PICTURE_GAMMA_DEFAULT),
        )
        val saturation = PreferenceConfiguration.clampPicture(
            XrShared.PICTURE_SATURATION,
            store.getInt(KEY_PICTURE_SATURATION, XrShared.PICTURE_SATURATION_DEFAULT),
        )
        val rightHand = store.getBoolean(
            PreferenceConfiguration.VR_PALETTE_HAND_RIGHT_PREF_STRING,
            PreferenceConfiguration.DEFAULT_VR_PALETTE_HAND_RIGHT,
        )
        val multiScreenCount = store.getInt(KEY_MULTI_SCREEN_COUNT, DEFAULT_MULTI_SCREEN_COUNT)
            .coerceIn(1, MAX_STORED_SCREENS)
        val extraScreenFps = sanitizeExtraScreenFps(
            store.getInt(KEY_EXTRA_SCREEN_FPS, DEFAULT_EXTRA_SCREEN_FPS),
        )

        return DreamaHostUiState(
            environment = env,
            roomEnvId = roomEnvId,
            screenFovDeg = fovDeg,
            screenDistM = distM,
            screenCurvaturePct = curvePct,
            screenNominalWidthM = nominalW,
            screenGiant = screenGiant,
            giantPrevFovDeg = giantPrevFov,
            giantPrevDistM = giantPrevDist,
            giantPrevNominalWidthM = giantPrevNominal,
            depthStrength = strength,
            depthLayer = depthLayer,
            convergencePct = convergencePct,
            pictureBrightness = brightness,
            pictureContrast = contrast,
            pictureGamma = gamma,
            pictureSaturation = saturation,
            paletteOnRightHand = rightHand,
            multiScreenCount = multiScreenCount,
            extraScreenFps = extraScreenFps,
            extraScreenPlacements = readExtraScreenPlacements(store),
        )
    }

    @JvmStatic
    fun save(store: PrefsStore, state: DreamaHostUiState) {
        val clampedFov = ScreenReadout.clampDistFov(state.screenFovDeg)
        val clampedDist = ScreenReadout.clampDist(state.screenDistM)
        val nominalW = ScreenReadout.keptNominalWidth(state.screenNominalWidthM, clampedFov, clampedDist)
        val curvePct = ScreenReadout.quantizeCurvature(state.screenCurvaturePct)
        val roomId = if (PreferenceConfiguration.isRoomEnvironment(state.roomEnvId)) {
            state.roomEnvId
        } else {
            PreferenceConfiguration.VR_ENV_HOME_THEATER
        }
        val prevFov = ScreenReadout.clampDistFov(state.giantPrevFovDeg)
        val prevDist = ScreenReadout.clampDist(state.giantPrevDistM)
        val prevNominal = ScreenReadout.keptNominalWidth(state.giantPrevNominalWidthM, prevFov, prevDist)

        store.batch { b ->
            b.putInt(KEY_ENV, state.environment.ordinal)
            b.putInt(KEY_ROOM_ENV_ID, roomId)
            b.putInt(KEY_SCREEN_FOV_TENTHS, (clampedFov * 10f).roundToInt())
            b.putInt(KEY_SCREEN_DIST_CM, (clampedDist * 100f).roundToInt())
            b.putInt(KEY_SCREEN_NOMINAL_MM, (nominalW * 1000f).roundToInt())
            b.putInt(KEY_SCREEN_CURVATURE, curvePct)
            b.putBoolean(KEY_SCREEN_GIANT, state.screenGiant)
            b.putInt(KEY_GIANT_PREV_FOV_TENTHS, (prevFov * 10f).roundToInt())
            b.putInt(KEY_GIANT_PREV_DIST_CM, (prevDist * 100f).roundToInt())
            b.putInt(KEY_GIANT_PREV_NOMINAL_MM, (prevNominal * 1000f).roundToInt())
            b.putInt(KEY_3D_STRENGTH, state.depthStrength.ordinal)
            b.putInt(KEY_DEPTH_LAYER, state.depthLayer.ordinal)
            b.putInt(KEY_CONVERGENCE, state.convergencePct.coerceIn(10, 90))

            // Dreama Host per-kind picture adjustments (never change local films or Moonlight)
            b.putInt(
                KEY_PICTURE_BRIGHTNESS,
                PreferenceConfiguration.clampPicture(XrShared.PICTURE_BRIGHTNESS, state.pictureBrightness),
            )
            b.putInt(
                KEY_PICTURE_CONTRAST,
                PreferenceConfiguration.clampPicture(XrShared.PICTURE_CONTRAST, state.pictureContrast),
            )
            b.putInt(
                KEY_PICTURE_GAMMA,
                PreferenceConfiguration.clampPicture(XrShared.PICTURE_GAMMA, state.pictureGamma),
            )
            b.putInt(
                KEY_PICTURE_SATURATION,
                PreferenceConfiguration.clampPicture(XrShared.PICTURE_SATURATION, state.pictureSaturation),
            )
            b.putInt(KEY_MULTI_SCREEN_COUNT, state.multiScreenCount.coerceIn(1, MAX_STORED_SCREENS))
            b.putInt(KEY_EXTRA_SCREEN_FPS, sanitizeExtraScreenFps(state.extraScreenFps))
        }
    }

    /**
     * Persists desktop screen dimensions committed externally by grip+stick adjust or corner resize
     * without touching local-film or Moonlight screen keys.
     */
    @JvmStatic
    fun saveScreenDimensions(store: PrefsStore, fovDeg: Float, distM: Float, nominalWidthM: Float) {
        val clampedFov = ScreenReadout.clampDistFov(fovDeg)
        val clampedDist = ScreenReadout.clampDist(distM)
        val nominalW = ScreenReadout.keptNominalWidth(nominalWidthM, clampedFov, clampedDist)
        val stillGiant = store.getBoolean(KEY_SCREEN_GIANT, false) &&
            abs(clampedFov - ScreenReadout.GIANT_FOV_DEG) < 0.5f &&
            abs(clampedDist - ScreenReadout.GIANT_DIST_M) < 0.5f
        store.batch { b ->
            b.putInt(KEY_SCREEN_FOV_TENTHS, (clampedFov * 10f).roundToInt())
            b.putInt(KEY_SCREEN_DIST_CM, (clampedDist * 100f).roundToInt())
            b.putInt(KEY_SCREEN_NOMINAL_MM, (nominalW * 1000f).roundToInt())
            b.putBoolean(KEY_SCREEN_GIANT, stillGiant)
        }
    }

    /** Reads the Dreama Host passthrough window config (isolated from local playback / Moonlight). */
    @JvmStatic
    fun readPassthroughWindow(store: PrefsStore): PassthroughWindowConfig =
        PassthroughWindowStore.read(store, XrShared.SESSION_KIND_DREAMA_HOST)

    /** Saves the Dreama Host passthrough window config (isolated from local playback / Moonlight). */
    @JvmStatic
    fun savePassthroughWindow(store: PrefsStore, config: PassthroughWindowConfig) {
        PassthroughWindowStore.save(store, XrShared.SESSION_KIND_DREAMA_HOST, config)
    }

    /**
     * Reads all persisted per-screen placements keyed by `screenIndex` (`1..255`), including
     * placements for screen indices above the current [DreamaHostUiState.multiScreenCount] so
     * shrinking and growing back restores them seamlessly.
     */
    @JvmStatic
    fun readExtraScreenPlacements(store: PrefsStore): Map<Int, ExtraScreenPlacement> {
        val rawIndices = store.getString(KEY_EXTRA_SCREEN_POSE_INDICES, null) ?: return emptyMap()
        if (rawIndices.isBlank()) return emptyMap()
        val result = LinkedHashMap<Int, ExtraScreenPlacement>()
        for (token in rawIndices.split(',')) {
            val idx = token.trim().toIntOrNull() ?: continue
            if (idx !in 1..255) continue
            val saved = store.getString(KEY_EXTRA_SCREEN_POSE_PREFIX + idx, null) ?: continue
            val pose = FloatArray(XrShared.POSE_VALUES)
            val explicitPitch = BooleanArray(1)
            val faceRefOut = FloatArray(XrShared.FACE_REF_VALUES + 1)
            if (!ScreenReadout.parseSavedPose(saved, pose, explicitPitch, faceRefOut, null)) {
                continue
            }
            if (!pose.all { it.isFinite() } || pose[7] <= 0f) continue
            val faceRef = if (faceRefOut[XrShared.FACE_REF_VALUES] != 0f) {
                faceRefOut.copyOf(XrShared.FACE_REF_VALUES)
            } else {
                null
            }
            val nominalMm = store.getInt(KEY_EXTRA_SCREEN_NOMINAL_PREFIX + idx, 0).coerceAtLeast(0)
            result[idx] = ExtraScreenPlacement(
                screenIndex = idx,
                pose = pose,
                hasExplicitPitch = explicitPitch[0],
                faceRef = faceRef,
                nominalWidthM = nominalMm / 1000f,
            )
        }
        return result
    }

    /**
     * Synchronizes persisted per-screen placements with the authoritative native [placements]
     * snapshot for the active screens (`1 until currentScreenCount`).
     *
     * - Every valid entry in [placements] is written/updated.
     * - Any previously stored entry whose `screenIndex` is `< currentScreenCount` and is no longer
     *   in [placements] (e.g. undone via B or focus loss) is explicitly removed.
     * - Any previously stored entry whose `screenIndex >= currentScreenCount` (screens temporarily
     *   gone after shrinking the screen count) is preserved intact so growing the count back
     *   restores it, until [clearExtraScreenPlacements] is called.
     */
    @JvmStatic
    fun saveExtraScreenPlacements(
        store: PrefsStore,
        placements: Map<Int, ExtraScreenPlacement>,
        currentScreenCount: Int,
    ) {
        val activeLimit = currentScreenCount.coerceAtLeast(1)
        store.batch { b ->
            writeExtraScreenPlacementsLocked(store, b, placements, activeLimit)
        }
    }

    /** Clears every stored per-screen placement (called on 「重新排列」). */
    @JvmStatic
    fun clearExtraScreenPlacements(store: PrefsStore) {
        val existingIndices = parseIndexSet(store.getString(KEY_EXTRA_SCREEN_POSE_INDICES, null))
        store.batch { b ->
            for (idx in existingIndices) {
                b.remove(KEY_EXTRA_SCREEN_POSE_PREFIX + idx)
                b.remove(KEY_EXTRA_SCREEN_NOMINAL_PREFIX + idx)
            }
            b.remove(KEY_EXTRA_SCREEN_POSE_INDICES)
        }
    }

    /**
     * Parses the flat float array returned by `XrRenderer.nativeGetExtraScreenPlacements`
     * (`count * XrShared.EXTRA_POSE_FLOATS`) into a map keyed by `screenIndex`.
     */
    @JvmStatic
    fun parseNativeExtraScreenPlacements(
        rawEntries: FloatArray,
        count: Int,
    ): Map<Int, ExtraScreenPlacement> {
        val stride = XrShared.EXTRA_POSE_FLOATS
        val limit = minOf(count, rawEntries.size / stride)
        if (limit <= 0) return emptyMap()
        val out = LinkedHashMap<Int, ExtraScreenPlacement>(limit)
        for (i in 0 until limit) {
            val base = i * stride
            val idx = rawEntries[base].roundToInt()
            if (idx !in 1..255) continue
            val hasExplicitPitch = rawEntries[base + 1] != 0f
            val pose = FloatArray(XrShared.POSE_VALUES) { k -> rawEntries[base + 2 + k] }
            if (!pose.all { it.isFinite() } || pose[7] <= 0f) continue
            val frX = rawEntries[base + 12]
            val frY = rawEntries[base + 13]
            val frZ = rawEntries[base + 14]
            val faceRef = if (frX.isFinite() && frY.isFinite() && frZ.isFinite()) {
                floatArrayOf(frX, frY, frZ)
            } else {
                null
            }
            val nominalW = rawEntries[base + 15].let { if (it.isFinite() && it > 0f) it else 0f }
            out[idx] = ExtraScreenPlacement(
                screenIndex = idx,
                pose = pose,
                hasExplicitPitch = hasExplicitPitch,
                faceRef = faceRef,
                nominalWidthM = nominalW,
            )
        }
        return out
    }

    private fun writeExtraScreenPlacementsLocked(
        reader: PrefsStore,
        writer: PrefsStore,
        placements: Map<Int, ExtraScreenPlacement>,
        currentScreenCount: Int,
    ) {
        val existing = parseIndexSet(reader.getString(KEY_EXTRA_SCREEN_POSE_INDICES, null))
        val validIncoming = LinkedHashMap<Int, ExtraScreenPlacement>(placements.size)
        for ((keyIdx, entry) in placements) {
            val idx = entry.screenIndex.takeIf { it in 1..255 } ?: keyIdx
            if (idx !in 1..255) continue
            if (entry.pose.size < XrShared.POSE_VALUES || !entry.pose.all { it.isFinite() } || entry.pose[7] <= 0f) {
                continue
            }
            validIncoming[idx] = entry
        }

        val indices = LinkedHashSet<Int>()
        for (idx in existing) {
            if (idx < currentScreenCount && !validIncoming.containsKey(idx)) {
                writer.remove(KEY_EXTRA_SCREEN_POSE_PREFIX + idx)
                writer.remove(KEY_EXTRA_SCREEN_NOMINAL_PREFIX + idx)
            } else {
                indices.add(idx)
            }
        }

        for ((idx, entry) in validIncoming) {
            val fr = entry.faceRef?.takeIf { it.size >= XrShared.FACE_REF_VALUES && it.all(Float::isFinite) }
            val serialized = ScreenReadout.formatSavedPose(
                entry.pose, 0, entry.hasExplicitPitch, fr, 0,
            )
            writer.putString(KEY_EXTRA_SCREEN_POSE_PREFIX + idx, serialized)
            val nominalMm = if (entry.nominalWidthM.isFinite() && entry.nominalWidthM > 0f) {
                (entry.nominalWidthM * 1000f).roundToInt().coerceAtLeast(0)
            } else {
                0
            }
            writer.putInt(KEY_EXTRA_SCREEN_NOMINAL_PREFIX + idx, nominalMm)
            indices.add(idx)
        }

        val sorted = indices.filter { it in 1..255 }.sorted()
        if (sorted.isEmpty()) {
            writer.remove(KEY_EXTRA_SCREEN_POSE_INDICES)
        } else {
            writer.putString(KEY_EXTRA_SCREEN_POSE_INDICES, sorted.joinToString(","))
        }
    }

    private fun parseIndexSet(raw: String?): Set<Int> {
        if (raw.isNullOrBlank()) return emptySet()
        val out = LinkedHashSet<Int>()
        for (token in raw.split(',')) {
            val idx = token.trim().toIntOrNull() ?: continue
            if (idx in 1..255) out.add(idx)
        }
        return out
    }
}
