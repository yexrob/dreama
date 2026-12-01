package com.limelight.local.stream

import android.annotation.SuppressLint
import android.content.Context
import android.content.SharedPreferences
import android.preference.PreferenceManager
import com.limelight.binding.video.DepthPresets
import com.limelight.binding.video.EnvironmentIds
import com.limelight.binding.video.ScreenReadout
import com.limelight.binding.video.XrShared
import com.limelight.headset.HeadsetProfile
import com.limelight.headset.Headsets
import com.limelight.preferences.PreferenceConfiguration
import kotlin.math.roundToInt

/** Thin key-value store abstraction backed by SharedPreferences for 100% JVM testability. */
interface PrefsStore {
    fun asSharedPreferences(): SharedPreferences
    fun getString(key: String, def: String?): String?
    fun getInt(key: String, def: Int): Int
    fun getBoolean(key: String, def: Boolean): Boolean
    fun contains(key: String): Boolean
    fun putString(key: String, value: String)
    fun putInt(key: String, value: Int)
    fun putBoolean(key: String, value: Boolean)
    fun remove(key: String)
    fun batch(block: (PrefsStore) -> Unit) {
        block(this)
    }
    fun batchCommit(block: (PrefsStore) -> Unit): Boolean {
        batch(block)
        return true
    }
}

class AndroidPrefsStore(private val prefs: SharedPreferences) : PrefsStore {
    override fun asSharedPreferences(): SharedPreferences = prefs
    override fun getString(key: String, def: String?): String? = prefs.getString(key, def)
    override fun getInt(key: String, def: Int): Int = prefs.getInt(key, def)
    override fun getBoolean(key: String, def: Boolean): Boolean = prefs.getBoolean(key, def)
    override fun contains(key: String): Boolean = prefs.contains(key)
    override fun putString(key: String, value: String) { prefs.edit().putString(key, value).apply() }
    override fun putInt(key: String, value: Int) { prefs.edit().putInt(key, value).apply() }
    override fun putBoolean(key: String, value: Boolean) { prefs.edit().putBoolean(key, value).apply() }
    override fun remove(key: String) { prefs.edit().remove(key).apply() }

    private fun stagedEditorStore(editor: SharedPreferences.Editor): PrefsStore = object : PrefsStore {
        override fun asSharedPreferences(): SharedPreferences = prefs
        override fun getString(key: String, def: String?): String? = prefs.getString(key, def)
        override fun getInt(key: String, def: Int): Int = prefs.getInt(key, def)
        override fun getBoolean(key: String, def: Boolean): Boolean = prefs.getBoolean(key, def)
        override fun contains(key: String): Boolean = prefs.contains(key)
        override fun putString(key: String, value: String) { editor.putString(key, value) }
        override fun putInt(key: String, value: Int) { editor.putInt(key, value) }
        override fun putBoolean(key: String, value: Boolean) { editor.putBoolean(key, value) }
        override fun remove(key: String) { editor.remove(key) }
    }

    override fun batch(block: (PrefsStore) -> Unit) {
        val editor = prefs.edit()
        block(stagedEditorStore(editor))
        editor.apply()
    }

    @SuppressLint("ApplySharedPref")
    override fun batchCommit(block: (PrefsStore) -> Unit): Boolean {
        val editor = prefs.edit()
        block(stagedEditorStore(editor))
        return editor.commit()
    }

    companion object {
        @Suppress("DEPRECATION")
        fun defaultPrefs(context: Context): AndroidPrefsStore =
            AndroidPrefsStore(PreferenceManager.getDefaultSharedPreferences(context.applicationContext))

        fun namedPrefs(context: Context, name: String): AndroidPrefsStore =
            AndroidPrefsStore(context.applicationContext.getSharedPreferences(name, Context.MODE_PRIVATE))
    }
}

class MapPrefsStore : PrefsStore, SharedPreferences {
    private val map = LinkedHashMap<String, Any?>()
    private var inBatch = false
    var applyCount: Int = 0
        private set
    var commitCount: Int = 0
        private set

    fun resetApplyCount() {
        applyCount = 0
        commitCount = 0
    }

    override fun asSharedPreferences(): SharedPreferences = this
    override fun getAll(): MutableMap<String, *> = LinkedHashMap(map)
    override fun getString(key: String, def: String?): String? = map[key] as? String ?: def
    @Suppress("UNCHECKED_CAST")
    override fun getStringSet(key: String, def: MutableSet<String>?): MutableSet<String>? =
        map[key] as? MutableSet<String> ?: def
    override fun getInt(key: String, def: Int): Int = map[key] as? Int ?: def
    override fun getLong(key: String, def: Long): Long = map[key] as? Long ?: def
    override fun getFloat(key: String, def: Float): Float = map[key] as? Float ?: def
    override fun getBoolean(key: String, def: Boolean): Boolean = map[key] as? Boolean ?: def
    override fun contains(key: String): Boolean = map.containsKey(key)
    override fun edit(): SharedPreferences.Editor = MapEditor()
    override fun registerOnSharedPreferenceChangeListener(listener: SharedPreferences.OnSharedPreferenceChangeListener?) = Unit
    override fun unregisterOnSharedPreferenceChangeListener(listener: SharedPreferences.OnSharedPreferenceChangeListener?) = Unit

    override fun putString(key: String, value: String) {
        map[key] = value
        if (!inBatch) applyCount++
    }
    override fun putInt(key: String, value: Int) {
        map[key] = value
        if (!inBatch) applyCount++
    }
    override fun putBoolean(key: String, value: Boolean) {
        map[key] = value
        if (!inBatch) applyCount++
    }
    override fun remove(key: String) {
        map.remove(key)
        if (!inBatch) applyCount++
    }

    override fun batch(block: (PrefsStore) -> Unit) {
        val nested = inBatch
        inBatch = true
        try {
            block(this)
        } finally {
            inBatch = nested
            if (!nested) applyCount++
        }
    }

    override fun batchCommit(block: (PrefsStore) -> Unit): Boolean {
        val nested = inBatch
        inBatch = true
        try {
            block(this)
        } finally {
            inBatch = nested
            if (!nested) {
                applyCount++
                commitCount++
            }
        }
        return true
    }

    private inner class MapEditor : SharedPreferences.Editor {
        override fun putString(key: String, value: String?): SharedPreferences.Editor = apply {
            if (value == null) map.remove(key) else map[key] = value
        }
        override fun putStringSet(key: String, values: MutableSet<String>?): SharedPreferences.Editor = apply {
            if (values == null) map.remove(key) else map[key] = LinkedHashSet(values)
        }
        override fun putInt(key: String, value: Int): SharedPreferences.Editor = apply { map[key] = value }
        override fun putLong(key: String, value: Long): SharedPreferences.Editor = apply { map[key] = value }
        override fun putFloat(key: String, value: Float): SharedPreferences.Editor = apply { map[key] = value }
        override fun putBoolean(key: String, value: Boolean): SharedPreferences.Editor = apply { map[key] = value }
        override fun remove(key: String): SharedPreferences.Editor = apply { map.remove(key) }
        override fun clear(): SharedPreferences.Editor = apply { map.clear() }
        override fun commit(): Boolean {
            if (!inBatch) {
                applyCount++
                commitCount++
            }
            return true
        }
        override fun apply() {
            if (!inBatch) applyCount++
        }
    }

    fun snapshot(): Map<String, Any?> = LinkedHashMap(map)
}

enum class StreamResolution(val width: Int, val height: Int, val prefValue: String) {
    R720P(1280, 720, PreferenceConfiguration.RES_720P),
    R1080P(1920, 1080, PreferenceConfiguration.RES_1080P),
    R1440P(2560, 1440, PreferenceConfiguration.RES_1440P),
    R4K(3840, 2160, PreferenceConfiguration.RES_4K);

    companion object {
        fun fromDimensionsOrNull(width: Int, height: Int): StreamResolution? =
            entries.firstOrNull { it.width == width && it.height == height }

        fun fromCellIndex(cell: Int): StreamResolution =
            entries.getOrElse(cell) { R1440P }
    }
}

enum class StreamFps(val fps: Int) {
    FPS_60(60),
    FPS_72(72),
    FPS_90(90);

    val prefValue: String get() = fps.toString()

    companion object {
        fun fromFpsOrNull(fps: Int): StreamFps? = entries.firstOrNull { it.fps == fps }
    }
}

enum class BitratePreset(val prefValue: String) {
    AUTO("auto"),
    SMOOTH("smooth"),
    SHARP("sharp"),
    CUSTOM("custom");

    companion object {
        fun fromPref(value: String?): BitratePreset =
            entries.firstOrNull { it.prefValue == value } ?: AUTO

        fun fromVrQuickCell(cell: Int): BitratePreset = when (cell) {
            0 -> SMOOTH
            1 -> AUTO
            2 -> SHARP
            else -> AUTO
        }
    }
}

enum class StreamCodec(val prefValue: String, val formatOption: PreferenceConfiguration.FormatOption) {
    AUTO("auto", PreferenceConfiguration.FormatOption.AUTO),
    H264("neverh265", PreferenceConfiguration.FormatOption.FORCE_H264),
    HEVC("forceh265", PreferenceConfiguration.FormatOption.FORCE_HEVC);

    companion object {
        fun fromFormatOptionOrNull(option: PreferenceConfiguration.FormatOption): StreamCodec? =
            entries.firstOrNull { it.formatOption == option }
    }
}

enum class MouseMode {
    RELATIVE,
    ABSOLUTE,
}

enum class GamepadToggleShortcut(val prefValue: String, val xrCode: Int) {
    MENU_GRIP(PreferenceConfiguration.VR_GAMEPAD_TOGGLE_MENU_GRIP, XrShared.PAD_SHORTCUT_MENU_GRIP),
    STICKS(PreferenceConfiguration.VR_GAMEPAD_TOGGLE_STICKS, XrShared.PAD_SHORTCUT_STICKS),
    TRIGGERS_GRIPS(PreferenceConfiguration.VR_GAMEPAD_TOGGLE_TRIGGERS_GRIPS, XrShared.PAD_SHORTCUT_TRIGGERS_GRIPS);

    companion object {
        fun fromXrCode(code: Int): GamepadToggleShortcut =
            entries.firstOrNull { it.xrCode == code } ?: MENU_GRIP
    }
}

enum class DepthStrength {
    OFF,
    SOFT,
    STANDARD,
    STRONG,
}

enum class DepthQualityMode {
    SMOOTH,
    QUALITY,
}

enum class DepthBackendMode(val prefValue: String) {
    AUTO(PreferenceConfiguration.VR_DEPTH_BACKEND_AUTO),
    CPU(PreferenceConfiguration.VR_DEPTH_BACKEND_CPU),
    GPU(PreferenceConfiguration.VR_DEPTH_BACKEND_GPU);

    companion object {
        fun fromPref(value: String?): DepthBackendMode =
            entries.firstOrNull { it.prefValue == value } ?: AUTO
    }
}

enum class ScreenSizePreset(val decimeters: Int, val fovDeg: Float) {
    SMALL(22, 40f),
    MEDIUM(30, 50f),
    LARGE(40, 62f),
    GIANT(54, 80f);

    companion object {
        fun fromDecimeters(value: Int): ScreenSizePreset = when {
            value <= 25 -> SMALL
            value <= 35 -> MEDIUM
            value <= 47 -> LARGE
            else -> GIANT
        }

        /** Matches a §6.12 angular preset within ±1.5°, or null for custom FOV. */
        fun fromFovDegOrNull(fovDeg: Float): ScreenSizePreset? =
            entries.firstOrNull { kotlin.math.abs(fovDeg - it.fovDeg) <= 1.5f }
    }
}

enum class ScreenDistancePreset(val decimeters: Int, val meters: Float) {
    NEAR(20, 2.0f),
    MEDIUM(30, 3.0f),
    FAR(45, 5.0f);

    companion object {
        fun fromDecimeters(value: Int): ScreenDistancePreset = when {
            value <= 24 -> NEAR
            value <= 37 -> MEDIUM
            else -> FAR
        }

        /** Matches a §6.12 distance preset (2 / 3 / 5 m, plus legacy 4.5 m FAR), or null for custom. */
        fun fromDistanceDmOrNull(dm: Int): ScreenDistancePreset? = when {
            dm in 19..21 -> NEAR
            dm in 29..31 -> MEDIUM
            dm in 45..51 -> FAR
            else -> null
        }
    }
}

enum class VrEnvironmentPreset(val envId: Int) {
    PASSTHROUGH(PreferenceConfiguration.VR_ENV_PASSTHROUGH),
    VOID(PreferenceConfiguration.VR_ENV_VOID),
    HOME_THEATER(PreferenceConfiguration.VR_ENV_HOME_THEATER),
    GRAND_CINEMA(PreferenceConfiguration.VR_ENV_GRAND_CINEMA),
    SYNTHWAVE(PreferenceConfiguration.VR_ENV_SYNTHWAVE);

    companion object {
        fun fromEnvId(id: Int): VrEnvironmentPreset =
            entries.firstOrNull { it.envId == id } ?: VOID
    }
}

enum class FileLogMode(val prefValue: String) {
    OFF("off"),
    BASIC("basic"),
    VERBOSE("verbose");

    companion object {
        fun fromPref(value: String?): FileLogMode =
            entries.firstOrNull { it.prefValue == value } ?: BASIC
    }
}

/** Why continuous screen curvature cannot be adjusted right now (§6.12). */
enum class CurvatureDisabledReason {
    IN_ROOM,
    UNSUPPORTED_HEADSET,
}

/** What each controller is drawn as in VR: a posed hand, or the controller itself. */
enum class ControllerLook(val prefValue: String) {
    HAND(PreferenceConfiguration.VR_CONTROLLER_LOOK_HAND),
    CONTROLLER(PreferenceConfiguration.VR_CONTROLLER_LOOK_CONTROLLER);

    companion object {
        fun fromPref(value: String?): ControllerLook =
            entries.firstOrNull { it.prefValue == value } ?: HAND
    }
}

/** Which controller holds the VR Quick Palette (§3.8 & §6.3). */
enum class PaletteHand {
    LEFT,
    RIGHT,
}

data class Depth3dSettingsSnapshot(
    val actualWidth: Int,
    val actualHeight: Int,
    val resolution: StreamResolution?,
    val actualFps: Int,
    val fps: StreamFps?,
    val bitratePreset: BitratePreset,
    val actualBitrateKbps: Int,
    val bitrateMbps: Int,
    val actualCodec: PreferenceConfiguration.FormatOption,
    val codec: StreamCodec?,
    val mouseMode: MouseMode,
    val multiController: Boolean,
    val flipFaceButtons: Boolean,
    val gamepadShortcut: GamepadToggleShortcut,
    val depthStrength: DepthStrength,
    val depthQuality: DepthQualityMode,
    val actualDepthRate: Int,
    val depthBackend: DepthBackendMode = DepthBackendMode.AUTO,
    val depthAligned: Boolean = PreferenceConfiguration.DEFAULT_VR_DEPTH_ALIGNED,
    val sharpening: Boolean,
    val supersampling: Boolean,
    val screenSize: ScreenSizePreset,
    val actualScreenSizeDm: Int,
    val screenDistance: ScreenDistancePreset,
    val actualScreenDistanceDm: Int,
    val curvedScreen: Boolean,
    val actualCurvature: Int,
    val environment: VrEnvironmentPreset,
    val ambilight: Boolean,
    val doffGrace: Boolean,
    val handTracking: Boolean,
    val showRay: Boolean,
    val controllerLook: ControllerLook = ControllerLook.HAND,
    val pointerSleep: Boolean,
    val headAim: Boolean,
    val clickSound: Boolean,
    val fileLog: FileLogMode,
    val rememberSearchHistory: Boolean = true,
    val headset: HeadsetProfile,
    val screenFovDeg: Float = ScreenReadout.clampDistFov(
        ScreenReadout.fovDegFromFlatWidth(actualScreenSizeDm / 10f, actualScreenDistanceDm / 10f),
    ),
    val screenDiagonalInches: Int = ScreenReadout.diagonalInches(
        ScreenReadout.clampDistFov(
            ScreenReadout.fovDegFromFlatWidth(actualScreenSizeDm / 10f, actualScreenDistanceDm / 10f),
        ),
        ScreenReadout.clampDist(actualScreenDistanceDm / 10f),
    ),
    val triggerScreenAdjust: Boolean = PreferenceConfiguration.DEFAULT_VR_TRIGGER_SCREEN_ADJUST,
    val screenFaceViewer: Boolean = PreferenceConfiguration.DEFAULT_VR_SCREEN_FACE_VIEWER,
    val paletteHand: PaletteHand = PaletteHand.LEFT,
    val paletteRaiseToShow: Boolean = PreferenceConfiguration.DEFAULT_VR_PALETTE_RAISE_TO_SHOW,
    val debugPalettePoke: Boolean = PreferenceConfiguration.DEFAULT_VR_PALETTE_DEBUG_POKE,
    val debugPaletteHandRaise: Boolean = PreferenceConfiguration.DEFAULT_VR_PALETTE_DEBUG_HAND_RAISE,
    val debugPaletteHandPoke: Boolean = PreferenceConfiguration.DEFAULT_VR_PALETTE_DEBUG_HAND_POKE,
    val cylinderSupported: Boolean = true,
    val curvatureDisabledReason: CurvatureDisabledReason? = null,
) {
    val warn3dLag: Boolean
        get() = StreamSettingsMapper.shouldWarn3dLag(actualWidth, actualHeight, actualFps)

    /** Non-null only when the stored resolution is outside the 4 standard presets (e.g. 854x480). */
    val customResolutionLabel: String?
        get() = if (resolution == null) "${actualWidth}×${actualHeight}" else null

    /** Non-null only when the stored FPS is outside 60/72/90 (e.g. 30 or 120). */
    val customFpsLabel: String?
        get() = if (fps == null) "$actualFps fps" else null

    /** Non-null only when stored codec is outside Auto/H.264/HEVC (e.g. AV1). */
    val customCodecLabel: String?
        get() = if (codec == null && actualCodec == PreferenceConfiguration.FormatOption.FORCE_AV1) "AV1" else null
}

/**
 * Translates between depth3d's Compose settings UI, the in-VR quick menu, and
 * [PreferenceConfiguration]. Always reads through [PreferenceConfiguration.readPreferences]
 * so what the UI displays is guaranteed identical to what actually takes effect.
 */
object StreamSettingsMapper {
    const val KEY_RESOLUTION = PreferenceConfiguration.RESOLUTION_PREF_STRING
    const val KEY_FPS = PreferenceConfiguration.FPS_PREF_STRING
    const val KEY_UNLOCK_FPS = "checkbox_unlock_fps"
    const val KEY_BITRATE_KBPS = PreferenceConfiguration.BITRATE_PREF_STRING
    const val KEY_BITRATE_PRESET = PreferenceConfiguration.DEPTH3D_BITRATE_PRESET_PREF_STRING
    const val KEY_VIDEO_FORMAT = "video_format"
    const val KEY_ABSOLUTE_MOUSE = "checkbox_absolute_mouse_mode"
    const val KEY_MULTI_CONTROLLER = "checkbox_multi_controller"
    const val KEY_FLIP_FACE_BUTTONS = "checkbox_flip_face_buttons"
    const val KEY_GAMEPAD_TOGGLE = PreferenceConfiguration.VR_GAMEPAD_TOGGLE_PREF_STRING

    const val KEY_DEPTH_SOURCE = PreferenceConfiguration.VR_DEPTH_SOURCE_PREF_STRING
    const val KEY_SEPARATION = PreferenceConfiguration.VR_SEPARATION_PREF_STRING
    const val KEY_DEPTH_RATE = "seekbar_vr_inference_cadence"
    const val KEY_DEPTH_BACKEND = PreferenceConfiguration.VR_DEPTH_BACKEND_PREF_STRING
    const val KEY_DEPTH_ALIGNED = PreferenceConfiguration.VR_DEPTH_ALIGNED_PREF_STRING
    const val KEY_SHARPENING = PreferenceConfiguration.VR_SHARPENING_PREF_STRING
    const val KEY_SUPERSAMPLING = PreferenceConfiguration.VR_SUPERSAMPLING_PREF_STRING

    const val KEY_SCREEN_SIZE = PreferenceConfiguration.VR_SCREEN_SIZE_PREF_STRING
    const val KEY_SCREEN_DISTANCE = PreferenceConfiguration.VR_DISTANCE_PREF_STRING
    const val KEY_LOCAL_SCREEN_SIZE = PreferenceConfiguration.VR_LOCAL_SCREEN_SIZE_PREF_STRING
    const val KEY_LOCAL_SCREEN_DISTANCE = PreferenceConfiguration.VR_LOCAL_DISTANCE_PREF_STRING
    // 2D Settings sets decimetre defaults, so the finer centimetre keys the player writes go
    // with any decimetre key written here, or one that still rounds to it would stand
    const val KEY_LOCAL_SCREEN_SIZE_CM = PreferenceConfiguration.VR_LOCAL_SCREEN_SIZE_CM_PREF_STRING
    const val KEY_LOCAL_SCREEN_DISTANCE_CM = PreferenceConfiguration.VR_LOCAL_DISTANCE_CM_PREF_STRING
    const val KEY_CURVATURE = PreferenceConfiguration.VR_CURVATURE_PREF_STRING
    const val KEY_SCREEN_FACE_VIEWER = PreferenceConfiguration.VR_SCREEN_FACE_VIEWER_PREF_STRING
    const val KEY_TRIGGER_SCREEN_ADJUST = PreferenceConfiguration.VR_TRIGGER_SCREEN_ADJUST_PREF_STRING
    const val KEY_PALETTE_HAND_RIGHT = PreferenceConfiguration.VR_PALETTE_HAND_RIGHT_PREF_STRING
    const val KEY_PALETTE_RAISE_TO_SHOW = PreferenceConfiguration.VR_PALETTE_RAISE_TO_SHOW_PREF_STRING
    const val KEY_PALETTE_HIDDEN = PreferenceConfiguration.VR_PALETTE_HIDDEN_PREF_STRING
    const val KEY_PALETTE_DEBUG_POKE = PreferenceConfiguration.VR_PALETTE_DEBUG_POKE_PREF_STRING
    const val KEY_PALETTE_DEBUG_HAND_RAISE = PreferenceConfiguration.VR_PALETTE_DEBUG_HAND_RAISE_PREF_STRING
    const val KEY_PALETTE_DEBUG_HAND_POKE = PreferenceConfiguration.VR_PALETTE_DEBUG_HAND_POKE_PREF_STRING
    const val KEY_CYLINDER_SUPPORTED = PreferenceConfiguration.VR_CYLINDER_SUPPORTED_PREF_STRING
    const val KEY_ENV_ID = PreferenceConfiguration.VR_ENVIRONMENT_ID_PREF_STRING
    const val KEY_PASSTHROUGH = PreferenceConfiguration.VR_PASSTHROUGH_PREF_STRING
    const val KEY_AMBILIGHT = PreferenceConfiguration.VR_AMBILIGHT_PREF_STRING
    const val KEY_DOFF_GRACE = PreferenceConfiguration.VR_DOFF_GRACE_PREF_STRING
    const val KEY_SCREEN_POSE = PreferenceConfiguration.VR_SCREEN_POSE_PREF_STRING

    const val KEY_HAND_TRACKING = PreferenceConfiguration.VR_HAND_TRACKING_PREF_STRING
    const val KEY_SHOW_RAY = PreferenceConfiguration.VR_SHOW_RAY_PREF_STRING
    const val KEY_CONTROLLER_LOOK = PreferenceConfiguration.VR_CONTROLLER_LOOK_PREF_STRING
    const val KEY_CONTROLLER_MODEL = PreferenceConfiguration.VR_CONTROLLER_MODEL_PREF_STRING
    const val KEY_POINTER_SLEEP = PreferenceConfiguration.VR_POINTER_SLEEP_PREF_STRING
    const val KEY_HEAD_AIM = PreferenceConfiguration.VR_HEAD_AIM_PREF_STRING
    const val KEY_CLICK_SOUND = PreferenceConfiguration.VR_CLICK_SOUND_PREF_STRING

    const val KEY_FILE_LOG = PreferenceConfiguration.FILE_LOG_PREF_STRING
    const val KEY_REMEMBER_SEARCH_HISTORY = "checkbox_remember_search_history"

    const val MIN_BITRATE_MBPS = 5
    const val MAX_BITRATE_MBPS = 150
    private const val CURVED_DEFAULT = 45

    /** Spec: warn 「3D 会变卡」 whenever actual effective resolution >= 4K or FPS >= 90. */
    fun shouldWarn3dLag(width: Int, height: Int, fps: Int): Boolean =
        height >= 2160 || width >= 3840 || fps >= 90

    fun shouldWarn3dLag(resolution: StreamResolution, fps: StreamFps): Boolean =
        shouldWarn3dLag(resolution.width, resolution.height, fps.fps)

    /** Computes target bitrate in kbps for a preset + actual resolution + actual fps. */
    fun bitrateKbpsForPreset(
        preset: BitratePreset,
        width: Int,
        height: Int,
        fps: Int,
        customMbps: Int,
    ): Int {
        val base = PreferenceConfiguration.getDefaultBitrate("${width}x${height}", fps.toString())
        val raw = when (preset) {
            BitratePreset.AUTO -> base
            BitratePreset.SMOOTH -> (base * 0.65f).roundToInt()
            BitratePreset.SHARP -> (base * 1.45f).roundToInt()
            BitratePreset.CUSTOM -> customMbps * 1000
        }
        return raw.coerceIn(MIN_BITRATE_MBPS * 1000, MAX_BITRATE_MBPS * 1000)
    }

    fun bitrateKbpsForPreset(
        preset: BitratePreset,
        resolution: StreamResolution,
        fps: StreamFps,
        customMbps: Int,
    ): Int = bitrateKbpsForPreset(preset, resolution.width, resolution.height, fps.fps, customMbps)

    fun read(store: PrefsStore, headset: HeadsetProfile): Depth3dSettingsSnapshot {
        val prefs = store.asSharedPreferences()
        val cfg = PreferenceConfiguration.readPreferences(prefs, headset)

        val resolution = StreamResolution.fromDimensionsOrNull(cfg.width, cfg.height)
        val fps = StreamFps.fromFpsOrNull(cfg.fps)

        val storedPreset = if (store.contains(KEY_BITRATE_PRESET)) {
            BitratePreset.fromPref(store.getString(KEY_BITRATE_PRESET, BitratePreset.AUTO.prefValue))
        } else {
            null
        }
        val actualMbps = (cfg.bitrate / 1000f).roundToInt().coerceAtLeast(1)
        val bitratePreset = resolveEffectiveBitratePreset(
            storedPreset = storedPreset,
            actualBitrateKbps = cfg.bitrate,
            hasStoredBitrate = store.contains(KEY_BITRATE_KBPS),
            width = cfg.width,
            height = cfg.height,
            fps = cfg.fps,
            customMbps = actualMbps,
        )

        val codec = StreamCodec.fromFormatOptionOrNull(cfg.videoFormat)
        val mouseMode = if (cfg.absoluteMouseMode) MouseMode.ABSOLUTE else MouseMode.RELATIVE
        val gamepadShortcut = GamepadToggleShortcut.fromXrCode(cfg.vrGamepadToggle)

        val defaultSep = PreferenceConfiguration.defaultSeparation(cfg.vrDepthModel)
        val depthStrength = when {
            cfg.vrDepthMode == XrShared.DEPTH_MODE_OFF -> DepthStrength.OFF
            cfg.vrStereoSeparation <= DepthPresets.value(DepthPresets.COMFORT, defaultSep) -> DepthStrength.SOFT
            cfg.vrStereoSeparation >= DepthPresets.value(DepthPresets.STRONG, defaultSep) -> DepthStrength.STRONG
            else -> DepthStrength.STANDARD
        }

        val depthQuality = if (cfg.vrDepthRate >= XrShared.DEPTH_RATE_DEFAULT) {
            DepthQualityMode.QUALITY
        } else {
            DepthQualityMode.SMOOTH
        }

        val envId = EnvironmentIds.listValue(prefs).toIntOrNull() ?: PreferenceConfiguration.VR_ENV_VOID
        val environment = VrEnvironmentPreset.fromEnvId(envId)
        val cylinderSupported = PreferenceConfiguration.isCylinderSupported(prefs)
        val inRoom = PreferenceConfiguration.isRoomEnvironment(envId)
        val curvatureDisabledReason = when {
            !cylinderSupported -> CurvatureDisabledReason.UNSUPPORTED_HEADSET
            inRoom -> CurvatureDisabledReason.IN_ROOM
            else -> null
        }
        val clampedStream = PreferenceConfiguration.clampStreamingScreenDimensions(
            cfg.vrDistance,
            cfg.vrScreenSize,
        )
        val distM = ScreenReadout.clampStreamDist(clampedStream[0] / 10f)
        val fovDeg = ScreenReadout.clampStreamFov(
            ScreenReadout.fovDegFromFlatWidth(clampedStream[1] / 10f, distM),
        )
        val diagInches = ScreenReadout.diagonalInches(fovDeg, distM)

        return Depth3dSettingsSnapshot(
            actualWidth = cfg.width,
            actualHeight = cfg.height,
            resolution = resolution,
            actualFps = cfg.fps,
            fps = fps,
            bitratePreset = bitratePreset,
            actualBitrateKbps = cfg.bitrate,
            bitrateMbps = actualMbps,
            actualCodec = cfg.videoFormat,
            codec = codec,
            mouseMode = mouseMode,
            multiController = cfg.multiController,
            flipFaceButtons = cfg.flipFaceButtons,
            gamepadShortcut = gamepadShortcut,
            depthStrength = depthStrength,
            depthQuality = depthQuality,
            actualDepthRate = cfg.vrDepthRate,
            depthBackend = DepthBackendMode.fromPref(cfg.vrDepthBackend),
            depthAligned = cfg.vrDepthAligned,
            sharpening = cfg.vrSharpening != 0,
            supersampling = cfg.vrSupersampling != 0,
            screenSize = ScreenSizePreset.fromDecimeters(clampedStream[1]),
            actualScreenSizeDm = clampedStream[1],
            screenDistance = ScreenDistancePreset.fromDecimeters(clampedStream[0]),
            actualScreenDistanceDm = clampedStream[0],
            curvedScreen = cfg.vrCurvature > 0,
            actualCurvature = cfg.vrCurvature,
            environment = environment,
            ambilight = cfg.vrAmbilight,
            doffGrace = cfg.vrDoffGrace,
            handTracking = cfg.vrHandTracking,
            showRay = cfg.vrShowRay,
            controllerLook = if (cfg.vrControllerHands) ControllerLook.HAND else ControllerLook.CONTROLLER,
            pointerSleep = cfg.vrPointerSleep,
            headAim = cfg.vrHeadAim,
            clickSound = cfg.vrClickSound,
            fileLog = FileLogMode.fromPref(cfg.fileLogLevel),
            rememberSearchHistory = store.getBoolean(KEY_REMEMBER_SEARCH_HISTORY, true),
            headset = headset,
            screenFovDeg = fovDeg,
            screenDiagonalInches = diagInches,
            triggerScreenAdjust = cfg.vrTriggerScreenAdjust,
            screenFaceViewer = cfg.vrScreenFaceViewer,
            paletteHand = if (cfg.vrPaletteOnRightHand) PaletteHand.RIGHT else PaletteHand.LEFT,
            paletteRaiseToShow = cfg.vrPaletteRaiseToShow,
            debugPalettePoke = cfg.vrPaletteDebugPoke,
            debugPaletteHandRaise = cfg.vrPaletteDebugHandRaise,
            debugPaletteHandPoke = cfg.vrPaletteDebugHandPoke,
            cylinderSupported = cylinderSupported,
            curvatureDisabledReason = curvatureDisabledReason,
        )
    }

    private fun resolveEffectiveBitratePreset(
        storedPreset: BitratePreset?,
        actualBitrateKbps: Int,
        hasStoredBitrate: Boolean,
        width: Int,
        height: Int,
        fps: Int,
        customMbps: Int,
    ): BitratePreset {
        if (!hasStoredBitrate && (storedPreset == null || storedPreset == BitratePreset.AUTO)) {
            return BitratePreset.AUTO
        }
        val autoKbps = bitrateKbpsForPreset(BitratePreset.AUTO, width, height, fps, customMbps)
        val smoothKbps = bitrateKbpsForPreset(BitratePreset.SMOOTH, width, height, fps, customMbps)
        val sharpKbps = bitrateKbpsForPreset(BitratePreset.SHARP, width, height, fps, customMbps)
        if (storedPreset != null && storedPreset != BitratePreset.CUSTOM) {
            val expected = when (storedPreset) {
                BitratePreset.AUTO -> autoKbps
                BitratePreset.SMOOTH -> smoothKbps
                BitratePreset.SHARP -> sharpKbps
                BitratePreset.CUSTOM -> actualBitrateKbps
            }
            if (actualBitrateKbps == expected) return storedPreset
        }
        return when (actualBitrateKbps) {
            autoKbps -> BitratePreset.AUTO
            smoothKbps -> BitratePreset.SMOOTH
            sharpKbps -> BitratePreset.SHARP
            else -> BitratePreset.CUSTOM
        }
    }

    fun setResolution(store: PrefsStore, resolution: StreamResolution, headset: HeadsetProfile) {
        val current = read(store, headset)
        store.putString(KEY_RESOLUTION, resolution.prefValue)
        if (current.bitratePreset != BitratePreset.CUSTOM) {
            store.putInt(
                KEY_BITRATE_KBPS,
                bitrateKbpsForPreset(current.bitratePreset, resolution.width, resolution.height, current.actualFps, current.bitrateMbps),
            )
        }
    }

    fun setFps(store: PrefsStore, fps: StreamFps, headset: HeadsetProfile) {
        val current = read(store, headset)
        store.putString(KEY_FPS, fps.prefValue)
        store.putBoolean(KEY_UNLOCK_FPS, fps.fps > 60)
        if (current.bitratePreset != BitratePreset.CUSTOM) {
            store.putInt(
                KEY_BITRATE_KBPS,
                bitrateKbpsForPreset(current.bitratePreset, current.actualWidth, current.actualHeight, fps.fps, current.bitrateMbps),
            )
        }
    }

    fun setBitratePreset(store: PrefsStore, preset: BitratePreset, headset: HeadsetProfile) {
        val current = read(store, headset)
        store.putString(KEY_BITRATE_PRESET, preset.prefValue)
        val kbps = bitrateKbpsForPreset(preset, current.actualWidth, current.actualHeight, current.actualFps, current.bitrateMbps)
        store.putInt(KEY_BITRATE_KBPS, kbps)
    }

    fun setCustomBitrateMbps(store: PrefsStore, mbps: Int) {
        val clamped = mbps.coerceIn(MIN_BITRATE_MBPS, MAX_BITRATE_MBPS)
        store.putString(KEY_BITRATE_PRESET, BitratePreset.CUSTOM.prefValue)
        store.putInt(KEY_BITRATE_KBPS, clamped * 1000)
    }

    fun setCodec(store: PrefsStore, codec: StreamCodec) {
        store.putString(KEY_VIDEO_FORMAT, codec.prefValue)
    }

    fun setMouseMode(store: PrefsStore, mode: MouseMode) {
        store.putBoolean(KEY_ABSOLUTE_MOUSE, mode == MouseMode.ABSOLUTE)
    }

    fun setMultiController(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_MULTI_CONTROLLER, enabled)
    }

    fun setFlipFaceButtons(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_FLIP_FACE_BUTTONS, enabled)
    }

    fun setGamepadShortcut(store: PrefsStore, shortcut: GamepadToggleShortcut) {
        store.putString(KEY_GAMEPAD_TOGGLE, shortcut.prefValue)
    }

    fun setDepthStrength(store: PrefsStore, strength: DepthStrength) {
        val defaultSep = PreferenceConfiguration.defaultSeparation(PreferenceConfiguration.VR_DEPTH_SOURCE_ZIPDEPTH)
        when (strength) {
            DepthStrength.OFF -> store.putString(KEY_DEPTH_SOURCE, "off")
            DepthStrength.SOFT -> {
                store.putString(KEY_DEPTH_SOURCE, PreferenceConfiguration.VR_DEPTH_SOURCE_ZIPDEPTH)
                store.putInt(KEY_SEPARATION, DepthPresets.value(DepthPresets.COMFORT, defaultSep))
            }
            DepthStrength.STANDARD -> {
                store.putString(KEY_DEPTH_SOURCE, PreferenceConfiguration.VR_DEPTH_SOURCE_ZIPDEPTH)
                store.putInt(KEY_SEPARATION, DepthPresets.value(DepthPresets.BALANCED, defaultSep))
            }
            DepthStrength.STRONG -> {
                store.putString(KEY_DEPTH_SOURCE, PreferenceConfiguration.VR_DEPTH_SOURCE_ZIPDEPTH)
                store.putInt(KEY_SEPARATION, DepthPresets.value(DepthPresets.STRONG, defaultSep))
            }
        }
    }

    fun setDepthQuality(store: PrefsStore, quality: DepthQualityMode) {
        val rate = when (quality) {
            DepthQualityMode.SMOOTH -> XrShared.DEPTH_RATE_GEN1
            DepthQualityMode.QUALITY -> XrShared.DEPTH_RATE_DEFAULT
        }
        store.putInt(KEY_DEPTH_RATE, rate)
    }

    fun setDepthBackend(store: PrefsStore, backend: DepthBackendMode) {
        store.putString(KEY_DEPTH_BACKEND, backend.prefValue)
    }

    fun setDepthAligned(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_DEPTH_ALIGNED, enabled)
    }

    fun setSharpening(store: PrefsStore, enabled: Boolean) {
        store.putString(KEY_SHARPENING, if (enabled) "quality" else "off")
    }

    fun setSupersampling(store: PrefsStore, enabled: Boolean) {
        store.putString(KEY_SUPERSAMPLING, if (enabled) "normal" else "off")
    }

    fun setScreenSize(store: PrefsStore, preset: ScreenSizePreset) {
        store.batch { b ->
            b.putInt(KEY_SCREEN_SIZE, preset.decimeters)
            LocalScreenDims.putSizeCm(b, preset.decimeters * 10)
            // A new size set here: the width it makes is the screen's (no nominal width kept)
            LocalScreenDims.putNominalWidthM(b, 0f)
        }
    }

    fun setScreenDistance(store: PrefsStore, preset: ScreenDistancePreset) {
        store.batch { b ->
            b.putInt(KEY_SCREEN_DISTANCE, preset.decimeters)
            LocalScreenDims.putDistCm(b, preset.decimeters * 10)
            LocalScreenDims.putNominalWidthM(b, 0f)
        }
    }

    fun setCurvedScreen(store: PrefsStore, curved: Boolean) {
        store.putInt(KEY_CURVATURE, if (curved) CURVED_DEFAULT else 0)
    }

    /** Continuous curvature 0..100% quantized in 5% steps (§3.8, §6.12). */
    fun setCurvaturePercent(store: PrefsStore, percent: Int) {
        store.putInt(KEY_CURVATURE, ScreenReadout.quantizeCurvature(percent))
    }

    /**
     * Sets default horizontal screen FOV (30°..90°) keeping current distance unchanged (§6.12).
     * T9: 2D Settings controls global immersive defaults for BOTH PC streaming and local playback,
     * so writing here updates both the streaming key and the local playback key.
     */
    fun setScreenFovDeg(store: PrefsStore, fovDeg: Float) {
        val distDm = store.getInt(KEY_SCREEN_DISTANCE, 30)
            .coerceIn(ScreenReadout.STREAM_MIN_DIST_DM, ScreenReadout.STREAM_MAX_DIST_DM)
        val distM = distDm / 10f
        val clampedFov = ScreenReadout.clampStreamFov(fovDeg)
        val flatWidthDm = (ScreenReadout.flatWidthMeters(clampedFov, distM) * 10f).roundToInt()
            .coerceIn(ScreenReadout.STREAM_MIN_SIZE_DM, ScreenReadout.STREAM_MAX_SIZE_DM)
        // The local width for this angle at the local distance as it is stored, centimetres and
        // all (a 0.54 m screen read as 0.5 m came back 33.4 deg for 30)
        val localDistM = LocalScreenDims.distCm(store, distDm) / 100f
        val localSizeM = ScreenReadout.flatWidthMeters(ScreenReadout.clampDistFov(clampedFov), localDistM)
        store.batch { b ->
            b.putInt(KEY_SCREEN_SIZE, flatWidthDm)
            LocalScreenDims.putSizeM(b, localSizeM)
            LocalScreenDims.putNominalWidthM(b, 0f)
        }
    }

    /**
     * Sets default viewing distance (2.0..8.0 m) while keeping angular FOV constant (§6.12).
     * T9: 2D Settings controls global immersive defaults for BOTH PC streaming and local playback,
     * so writing here updates both the streaming keys and the local playback keys.
     */
    fun setScreenDistanceMeters(store: PrefsStore, meters: Float) {
        val prevDistDm = store.getInt(KEY_SCREEN_DISTANCE, 30)
            .coerceIn(ScreenReadout.STREAM_MIN_DIST_DM, ScreenReadout.STREAM_MAX_DIST_DM)
        val prevSizeDm = store.getInt(KEY_SCREEN_SIZE, 30)
            .coerceIn(ScreenReadout.STREAM_MIN_SIZE_DM, ScreenReadout.STREAM_MAX_SIZE_DM)
        val fovDeg = ScreenReadout.clampStreamFov(
            ScreenReadout.fovDegFromFlatWidth(prevSizeDm / 10f, prevDistDm / 10f),
        )
        val newDistM = ScreenReadout.clampStreamDist(meters)
        val newDistDm = (newDistM * 10f).roundToInt()
            .coerceIn(ScreenReadout.STREAM_MIN_DIST_DM, ScreenReadout.STREAM_MAX_DIST_DM)
        val newSizeDm = (ScreenReadout.flatWidthMeters(fovDeg, newDistM) * 10f).roundToInt()
            .coerceIn(ScreenReadout.STREAM_MIN_SIZE_DM, ScreenReadout.STREAM_MAX_SIZE_DM)

        // The local angle kept, read from what is stored (centimetres and all), and its width
        // at the new distance as written
        val localNewSizeCm = if (LocalScreenDims.stored(store)) {
            val prevLocalDistM = LocalScreenDims.distCm(store, prevDistDm) / 100f
            val prevLocalSizeM = LocalScreenDims.sizeCm(store, prevSizeDm) / 100f
            val localFovDeg = ScreenReadout.clampDistFov(
                ScreenReadout.fovDegFromFlatWidth(prevLocalSizeM, prevLocalDistM),
            )
            (ScreenReadout.flatWidthMeters(localFovDeg, newDistDm / 10f) * 100f).roundToInt()
        } else {
            newSizeDm * 10
        }
        store.batch { b ->
            b.putInt(KEY_SCREEN_DISTANCE, newDistDm)
            b.putInt(KEY_SCREEN_SIZE, newSizeDm)
            LocalScreenDims.putDistCm(b, newDistDm * 10)
            LocalScreenDims.putSizeCm(b, localNewSizeCm)
            LocalScreenDims.putNominalWidthM(b, 0f)
        }
    }

    /** Setting: "屏幕朝向我" (G2: default ON = tilts in pitch+yaw; OFF = always vertical). */
    fun setScreenFaceViewer(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_SCREEN_FACE_VIEWER, enabled)
    }

    /** Setting: "按住扳机调整屏幕" (§3.8, §6.4 Rule 12). */
    fun setTriggerScreenAdjust(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_TRIGGER_SCREEN_ADJUST, enabled)
    }

    /** Setting: "调色板挂在 左手 / 右手" (§3.8, §6.3). */
    fun setPaletteHand(store: PrefsStore, hand: PaletteHand) {
        store.putBoolean(KEY_PALETTE_HAND_RIGHT, hand == PaletteHand.RIGHT)
    }

    /** F1/A8: Palette visibility toggle backed by the new KEY_PALETTE_HIDDEN key (default shown). */
    fun setPaletteRaiseToShow(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_PALETTE_HIDDEN, !enabled)
    }

    /** A8: Directly writes the new palette hidden preference key (default false = shown). */
    fun setPaletteHidden(store: PrefsStore, hidden: Boolean) {
        store.putBoolean(KEY_PALETTE_HIDDEN, hidden)
    }

    /** Debug-only setting: controller poke interaction on hand palette (§6.3, default OFF). */
    fun setDebugPalettePoke(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_PALETTE_DEBUG_POKE, enabled)
    }

    /** Debug-only setting: hand-tracking palm-up raise-to-show (default OFF, P1). */
    fun setDebugPaletteHandRaise(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_PALETTE_DEBUG_HAND_RAISE, enabled)
    }

    /** Debug-only setting: hand-tracking index-finger poke (default OFF, P2). */
    fun setDebugPaletteHandPoke(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_PALETTE_DEBUG_HAND_POKE, enabled)
    }

    fun setEnvironment(store: PrefsStore, preset: VrEnvironmentPreset) {
        if (EnvironmentIds.cellForId(preset.envId) < 0) return
        store.batch { b ->
            b.putInt(PreferenceConfiguration.VR_ENVIRONMENT_ID_PREF_STRING, preset.envId)
            b.putBoolean(
                PreferenceConfiguration.VR_PASSTHROUGH_PREF_STRING,
                preset.envId == PreferenceConfiguration.VR_ENV_PASSTHROUGH,
            )
        }
    }

    fun setAmbilight(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_AMBILIGHT, enabled)
    }

    fun setDoffGrace(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_DOFF_GRACE, enabled)
    }

    fun resetScreenPose(store: PrefsStore) {
        store.batch { b ->
            b.remove(KEY_SCREEN_POSE)
            b.remove(PreferenceConfiguration.VR_LOCAL_SCREEN_POSE_PREF_STRING)
        }
    }

    fun setHandTracking(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_HAND_TRACKING, enabled)
    }

    fun setShowRay(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_SHOW_RAY, enabled)
    }

    /** Setting: "手柄外观 手 / 手柄". */
    fun setControllerLook(store: PrefsStore, look: ControllerLook) {
        store.putString(KEY_CONTROLLER_LOOK, look.prefValue)
    }

    /**
     * The palette's 「手模式」 开 / 关: the look (hands, or the controller) and the 显示 panel's
     * 手柄模型 switch turned on, so leaving hand mode shows the controller rather than nothing.
     * One write, the same keys the settings' 手柄外观 and the panel's row use.
     */
    @JvmStatic
    fun setControllerHandMode(store: PrefsStore, hands: Boolean) {
        store.batch { b ->
            b.putString(KEY_CONTROLLER_LOOK, (if (hands) ControllerLook.HAND else ControllerLook.CONTROLLER).prefValue)
            b.putBoolean(KEY_CONTROLLER_MODEL, true)
        }
    }

    fun setPointerSleep(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_POINTER_SLEEP, enabled)
    }

    fun setHeadAim(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_HEAD_AIM, enabled)
    }

    fun setClickSound(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_CLICK_SOUND, enabled)
    }

    fun setFileLog(store: PrefsStore, mode: FileLogMode) {
        store.putString(KEY_FILE_LOG, mode.prefValue)
    }

    fun setRememberSearchHistory(store: PrefsStore, enabled: Boolean) {
        store.putBoolean(KEY_REMEMBER_SEARCH_HISTORY, enabled)
    }

    /** Java-friendly helper for the in-VR Stream quick menu tab. */
    @JvmStatic
    fun readVrStreamCells(context: Context): IntArray {
        val snap = read(AndroidPrefsStore.defaultPrefs(context), Headsets.profile())
        val resCell = snap.resolution?.ordinal ?: -1
        val bitrateCell = when (snap.bitratePreset) {
            BitratePreset.SMOOTH -> 0
            BitratePreset.AUTO -> 1
            BitratePreset.SHARP -> 2
            BitratePreset.CUSTOM -> -1
        }
        val mouseCell = if (snap.mouseMode == MouseMode.ABSOLUTE) 1 else 0
        return intArrayOf(resCell, bitrateCell, mouseCell)
    }

    @JvmStatic
    fun applyVrStreamResolutionCell(context: Context, cell: Int) {
        setResolution(
            AndroidPrefsStore.defaultPrefs(context),
            StreamResolution.fromCellIndex(cell),
            Headsets.profile(),
        )
    }

    @JvmStatic
    fun applyVrStreamBitrateCell(context: Context, cell: Int) {
        setBitratePreset(
            AndroidPrefsStore.defaultPrefs(context),
            BitratePreset.fromVrQuickCell(cell),
            Headsets.profile(),
        )
    }

    @JvmStatic
    fun applyVrStreamMouseCell(context: Context, cell: Int) {
        setMouseMode(
            AndroidPrefsStore.defaultPrefs(context),
            if (cell == 1) MouseMode.ABSOLUTE else MouseMode.RELATIVE,
        )
    }
}

/**
 * Decoder crash recovery state persisted in SharedPreferences("DecoderTombstone") by Game.java.
 * Replaces the removed upstream PcView/AppView decoder crash dialog with a clean Cast-page prompt.
 */
data class CrashRecoveryPrompt(
    val crashCount: Int,
    val autoResetApplied: Boolean,
)

object DecoderCrashRecovery {
    const val TOMBSTONE_PREFS_NAME = "DecoderTombstone"
    const val KEY_CRASH_COUNT = "CrashCount"
    const val KEY_LAST_NOTIFIED = "LastNotifiedCrashCount"
    const val KEY_LAST_AUTO_RESET = "LastAutoResetCrashCount"

    fun checkAndPrepare(
        tombstone: PrefsStore,
        streamingPrefs: PrefsStore,
        headset: HeadsetProfile,
    ): CrashRecoveryPrompt? {
        val crashCount = tombstone.getInt(KEY_CRASH_COUNT, 0)
        val lastNotified = tombstone.getInt(KEY_LAST_NOTIFIED, 0)
        if (crashCount <= 0 || crashCount == lastNotified) {
            return null
        }
        return if (crashCount % 3 == 0) {
            // M3: Run auto-reset at most once per crash count even across repeated onStart() calls
            // before the user dismisses the recovery card.
            if (tombstone.getInt(KEY_LAST_AUTO_RESET, 0) != crashCount) {
                PreferenceConfiguration.resetStreamingSettings(streamingPrefs.asSharedPreferences(), headset)
                tombstone.putInt(KEY_LAST_AUTO_RESET, crashCount)
            }
            CrashRecoveryPrompt(crashCount = crashCount, autoResetApplied = true)
        } else {
            CrashRecoveryPrompt(crashCount = crashCount, autoResetApplied = false)
        }
    }

    fun resetDefaultsAndClear(
        tombstone: PrefsStore,
        streamingPrefs: PrefsStore,
        headset: HeadsetProfile,
    ) {
        PreferenceConfiguration.resetStreamingSettings(streamingPrefs.asSharedPreferences(), headset)
        tombstone.putInt(KEY_CRASH_COUNT, 0)
        tombstone.putInt(KEY_LAST_NOTIFIED, 0)
        tombstone.putInt(KEY_LAST_AUTO_RESET, 0)
    }

    fun acknowledge(tombstone: PrefsStore, crashCount: Int) {
        tombstone.putInt(KEY_LAST_NOTIFIED, crashCount)
    }
}
