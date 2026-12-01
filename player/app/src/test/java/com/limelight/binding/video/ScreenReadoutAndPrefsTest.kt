package com.limelight.binding.video

import com.limelight.local.stream.CurvatureDisabledReason
import com.limelight.local.stream.MapPrefsStore
import com.limelight.local.stream.StreamSettingsMapper
import com.limelight.local.stream.VrEnvironmentPreset
import com.limelight.preferences.PreferenceConfiguration
import com.limelight.headset.HeadsetProfile
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class ScreenReadoutAndPrefsTest {

    private val presetLabels = arrayOf("小", "中", "大", "巨幕")

    @Test
    fun diagonalInchesMatchSpecExamples() {
        // ux-spec.md §6.12 exact worked examples
        assertEquals(126, ScreenReadout.diagonalInches(50.0f, 3.0f))
        assertEquals(143, ScreenReadout.diagonalInches(50.0f, 3.4f))
        assertEquals(163, ScreenReadout.diagonalInches(62.0f, 3.0f))
    }

    @Test
    fun readoutTextMatchesSpecFormatForDistanceAndSize() {
        val distStr = ScreenReadout.formatReadoutText(
            XrShared.ADJUST_AXIS_DIST,
            500,
            340,
            143,
            XrShared.SCREEN_PRESET_MEDIUM,
            presetLabels,
            "寸",
        )
        assertEquals("↕ 3.4 m · 中 50° · 143 寸", distStr)

        val sizeStr = ScreenReadout.formatReadoutText(
            XrShared.ADJUST_AXIS_SIZE,
            620,
            300,
            163,
            XrShared.SCREEN_PRESET_LARGE,
            presetLabels,
            "寸",
        )
        assertEquals("↔ 大 62° · 3.0 m · 163 寸", sizeStr)

        val customStr = ScreenReadout.formatReadoutText(
            XrShared.ADJUST_AXIS_SIZE,
            540,
            300,
            138,
            XrShared.SCREEN_PRESET_NONE,
            presetLabels,
            "寸",
        )
        assertEquals("↔ 54° · 3.0 m · 138 寸", customStr)
    }

    @Test
    fun curvatureRadiusAndQuantizationMatchSpec() {
        assertEquals(0.0f, ScreenReadout.curvatureRadiusMeters(3.0f, 0), 1e-5f)
        assertEquals(3.0f, ScreenReadout.curvatureRadiusMeters(3.0f, 100), 1e-4f)
        assertEquals(6.0f, ScreenReadout.curvatureRadiusMeters(3.0f, 50), 1e-4f)
        assertEquals(60.0f, ScreenReadout.curvatureRadiusMeters(3.0f, 5), 1e-3f)

        assertEquals(0, ScreenReadout.quantizeCurvature(-10))
        assertEquals(0, ScreenReadout.quantizeCurvature(2))
        assertEquals(5, ScreenReadout.quantizeCurvature(3))
        assertEquals(45, ScreenReadout.quantizeCurvature(45))
        assertEquals(100, ScreenReadout.quantizeCurvature(140))
    }

    @Test
    fun continuousCurvatureAndScreenPrefsMigrateWithoutLosingExistingPose() {
        val store = MapPrefsStore()
        // Simulate an existing install with saved pose and legacy 45% curved toggle
        val legacyPose = "0.1,0.2,-3.2,0,0,0,1,3.1,6.4,0.45"
        store.putString(PreferenceConfiguration.VR_SCREEN_POSE_PREF_STRING, legacyPose)
        store.putInt(PreferenceConfiguration.VR_CURVATURE_PREF_STRING, 45)

        val snap = StreamSettingsMapper.read(store, HeadsetProfile.STANDARD)
        assertEquals(45, snap.actualCurvature)
        assertTrue(snap.curvedScreen)
        assertTrue(snap.triggerScreenAdjust)
        assertNull(snap.curvatureDisabledReason)
        assertEquals(legacyPose, store.getString(PreferenceConfiguration.VR_SCREEN_POSE_PREF_STRING, null))

        // Out-of-range legacy curvature clamps cleanly to [0, 100]
        store.putInt(PreferenceConfiguration.VR_CURVATURE_PREF_STRING, 180)
        assertEquals(100, PreferenceConfiguration.readPreferences(store, HeadsetProfile.STANDARD).vrCurvature)
        store.putInt(PreferenceConfiguration.VR_CURVATURE_PREF_STRING, -5)
        assertEquals(0, PreferenceConfiguration.readPreferences(store, HeadsetProfile.STANDARD).vrCurvature)

        // Continuous curvature 5% steps
        StreamSettingsMapper.setCurvaturePercent(store, 63)
        assertEquals(65, StreamSettingsMapper.read(store, HeadsetProfile.STANDARD).actualCurvature)
        assertEquals(65, PreferenceConfiguration.readPreferences(store, HeadsetProfile.STANDARD).vrCurvature)
        // Pose key remains untouched until explicitly reset
        assertEquals(legacyPose, store.getString(PreferenceConfiguration.VR_SCREEN_POSE_PREF_STRING, null))
    }

    @Test
    fun curvatureDisabledReasonReflectsRoomAndHardwareSupportWithoutErasingValue() {
        val store = MapPrefsStore()
        StreamSettingsMapper.setCurvaturePercent(store, 55)
        StreamSettingsMapper.setEnvironment(store, VrEnvironmentPreset.HOME_THEATER)

        val inRoomSnap = StreamSettingsMapper.read(store, HeadsetProfile.STANDARD)
        assertEquals(CurvatureDisabledReason.IN_ROOM, inRoomSnap.curvatureDisabledReason)
        // Remembered curvature must NOT be overwritten when entering a 3D room (§6.12)
        assertEquals(55, inRoomSnap.actualCurvature)

        // Switching back to Void restores live curvature
        StreamSettingsMapper.setEnvironment(store, VrEnvironmentPreset.VOID)
        val voidSnap = StreamSettingsMapper.read(store, HeadsetProfile.STANDARD)
        assertNull(voidSnap.curvatureDisabledReason)
        assertEquals(55, voidSnap.actualCurvature)

        // Headset without XR_KHR_composition_layer_cylinder reports UNSUPPORTED_HEADSET
        PreferenceConfiguration.saveCylinderSupported(store, false)
        val unsupportedSnap = StreamSettingsMapper.read(store, HeadsetProfile.STANDARD)
        assertFalse(unsupportedSnap.cylinderSupported)
        assertEquals(CurvatureDisabledReason.UNSUPPORTED_HEADSET, unsupportedSnap.curvatureDisabledReason)
    }

    @Test
    fun triggerScreenAdjustAndGlobalScreenDimensionsRoundTrip() {
        val store = MapPrefsStore()
        assertTrue(StreamSettingsMapper.read(store, HeadsetProfile.STANDARD).triggerScreenAdjust)

        StreamSettingsMapper.setTriggerScreenAdjust(store, false)
        assertFalse(StreamSettingsMapper.read(store, HeadsetProfile.STANDARD).triggerScreenAdjust)
        assertFalse(PreferenceConfiguration.readPreferences(store, HeadsetProfile.STANDARD).vrTriggerScreenAdjust)

        // Setting FOV keeps distance unchanged; setting distance keeps angular FOV constant
        StreamSettingsMapper.setScreenFovDeg(store, 62.0f)
        val afterFov = StreamSettingsMapper.read(store, HeadsetProfile.STANDARD)
        assertEquals(30, afterFov.actualScreenDistanceDm)
        assertEquals(62.0f, afterFov.screenFovDeg, 1.5f)

        StreamSettingsMapper.setScreenDistanceMeters(store, 5.0f)
        val afterDist = StreamSettingsMapper.read(store, HeadsetProfile.STANDARD)
        assertEquals(50, afterDist.actualScreenDistanceDm)
        assertEquals(62.0f, afterDist.screenFovDeg, 1.5f)

        // In-VR adjust save updates global prefs cleanly without truncating large FOV @ 8 m (Review #8)
        PreferenceConfiguration.saveGlobalScreenDimensions(store, 50.0f, 3.4f)
        assertEquals(34, store.getInt(PreferenceConfiguration.VR_DISTANCE_PREF_STRING, -1))
        assertEquals(32, store.getInt(PreferenceConfiguration.VR_SCREEN_SIZE_PREF_STRING, -1))

        // 62° @ 8.0 m (~9.61 m = 96 dm) must round-trip as ~62°, NOT truncated to 8 m (~53°)!
        PreferenceConfiguration.saveGlobalScreenDimensions(store, 62.0f, 8.0f)
        assertEquals(80, store.getInt(PreferenceConfiguration.VR_DISTANCE_PREF_STRING, -1))
        assertEquals(96, store.getInt(PreferenceConfiguration.VR_SCREEN_SIZE_PREF_STRING, -1))
        val after8m = StreamSettingsMapper.read(store, HeadsetProfile.STANDARD)
        assertEquals(62.0f, after8m.screenFovDeg, 0.5f)

        // 90° @ 8.0 m (16.0 m = 160 dm) hits exact unified upper bound
        PreferenceConfiguration.saveGlobalScreenDimensions(store, 90.0f, 8.0f)
        assertEquals(160, store.getInt(PreferenceConfiguration.VR_SCREEN_SIZE_PREF_STRING, -1))
        assertEquals(90.0f, StreamSettingsMapper.read(store, HeadsetProfile.STANDARD).screenFovDeg, 0.5f)
    }

    @Test
    fun readoutCacheSuppressesPerFrameRedrawAndStringFormatting() {
        val cache = ScreenReadout.ReadoutCache()

        // First call formats string and requests upload (49.9° -> bucket 21, displays "50°")
        assertTrue(cache.update(XrShared.ADJUST_AXIS_SIZE, 499, 300, 126, XrShared.SCREEN_PRESET_MEDIUM, presetLabels, "寸"))
        assertEquals("↔ 中 50° · 3.0 m · 126 寸", cache.text)
        assertEquals(1, cache.stringFormatCount)

        // Sub-display jitter within same integer deg/0.1m/inch and same 1/64 slider bucket (21):
        // ZERO string re-format and ZERO texture upload!
        assertFalse(cache.update(XrShared.ADJUST_AXIS_SIZE, 500, 300, 126, XrShared.SCREEN_PRESET_MEDIUM, presetLabels, "寸"))
        assertFalse(cache.update(XrShared.ADJUST_AXIS_SIZE, 501, 300, 126, XrShared.SCREEN_PRESET_MEDIUM, presetLabels, "寸"))
        assertEquals(1, cache.stringFormatCount)

        // Moving across a 1/64 slider bucket (50.4° -> bucket 22, still displays "50°") triggers
        // upload while still NOT re-formatting the string!
        assertTrue(cache.update(XrShared.ADJUST_AXIS_SIZE, 504, 300, 126, XrShared.SCREEN_PRESET_MEDIUM, presetLabels, "寸"))
        assertEquals(1, cache.stringFormatCount)

        // Changing displayed degree/inches formats string once and triggers upload
        assertTrue(cache.update(XrShared.ADJUST_AXIS_SIZE, 510, 300, 129, XrShared.SCREEN_PRESET_NONE, presetLabels, "寸"))
        assertEquals("↔ 51° · 3.0 m · 129 寸", cache.text)
        assertEquals(2, cache.stringFormatCount)

        // Spec §6.12 readout dimensions fit inside toast swapchain
        assertEquals(960, XrShared.READOUT_TEX_W)
        assertEquals(112, XrShared.READOUT_TEX_H)
        assertTrue(XrShared.READOUT_TEX_W <= XrShared.TOAST_TEX_W)
        assertTrue(XrShared.READOUT_TEX_H <= XrShared.TOAST_TEX_H)
    }

    @Test
    fun settingsPresetsMatchAngularAndDistanceSpecValues() {
        assertEquals(com.limelight.local.stream.ScreenSizePreset.SMALL, com.limelight.local.stream.ScreenSizePreset.fromFovDegOrNull(40f))
        assertEquals(com.limelight.local.stream.ScreenSizePreset.MEDIUM, com.limelight.local.stream.ScreenSizePreset.fromFovDegOrNull(50f))
        assertEquals(com.limelight.local.stream.ScreenSizePreset.LARGE, com.limelight.local.stream.ScreenSizePreset.fromFovDegOrNull(62f))
        assertEquals(com.limelight.local.stream.ScreenSizePreset.GIANT, com.limelight.local.stream.ScreenSizePreset.fromFovDegOrNull(80f))
        assertNull(com.limelight.local.stream.ScreenSizePreset.fromFovDegOrNull(55f))

        assertEquals(com.limelight.local.stream.ScreenDistancePreset.NEAR, com.limelight.local.stream.ScreenDistancePreset.fromDistanceDmOrNull(20))
        assertEquals(com.limelight.local.stream.ScreenDistancePreset.MEDIUM, com.limelight.local.stream.ScreenDistancePreset.fromDistanceDmOrNull(30))
        assertEquals(com.limelight.local.stream.ScreenDistancePreset.FAR, com.limelight.local.stream.ScreenDistancePreset.fromDistanceDmOrNull(50))
        assertNull(com.limelight.local.stream.ScreenDistancePreset.fromDistanceDmOrNull(37))
    }

    private fun layerBudget(
        inRoom: Boolean = false,
        stereo: Boolean = false,
        hasDanmaku: Boolean = false,
        hasSubtitle: Boolean = false,
        hasControlBar: Boolean = false,
        hasPalette: Boolean = false,
        hasReadout: Boolean = false,
        hasToast: Boolean = false,
        hasCard: Boolean = false,
        hasPointer: Boolean = false,
        hasController: Boolean = false,
        hasGlow: Boolean = false,
    ): Int = ScreenReadout.layerBudgetCount(
        inRoom, stereo, hasDanmaku, hasSubtitle, hasControlBar, hasPalette,
        hasReadout, hasToast, hasCard, hasPointer, hasController, hasGlow,
    )

    @Test
    fun layerBudgetNeverExceedsSpecLimits() {
        // Both passthrough dimmer (inRoom=false) and 3D room (inRoom=true) count 1 dimmer/room slot per §6.5
        for (inRoom in listOf(false, true)) {
            // Pure playback = 6
            assertEquals(6, layerBudget(
                inRoom = inRoom, stereo = true, hasDanmaku = true, hasSubtitle = true,
            ))
            // Screen adjust hides control bar and shares toast slot = 10
            assertEquals(10, layerBudget(
                inRoom = inRoom, stereo = true, hasDanmaku = true, hasSubtitle = true,
                hasControlBar = true, hasReadout = true, hasToast = true,
                hasPointer = true, hasController = true,
            ))
            // Screen adjust + palette open = 11 (<= 13 design target, <= 16 hardware ceiling)
            val adjPalette = layerBudget(
                inRoom = inRoom, stereo = true, hasDanmaku = true, hasSubtitle = true,
                hasControlBar = true, hasPalette = true, hasReadout = true, hasToast = true,
                hasPointer = true, hasController = true,
            )
            assertEquals(11, adjPalette)
            assertTrue(adjPalette <= ScreenReadout.LAYER_BUDGET_DESIGN_MAX)
            assertTrue(adjPalette <= ScreenReadout.LAYER_BUDGET_HARDWARE_MAX)
        }
    }

    @Test
    fun localPlaybackAndAdjustInputSlotsChainToInSlots() {
        assertEquals(XrShared.IN_HINT + 1, XrShared.IN_LOCAL_PLAY_PAUSE)
        assertEquals(XrShared.IN_LOCAL_PLAY_PAUSE + 1, XrShared.IN_LOCAL_SEEK_SEC)
        assertEquals(XrShared.IN_LOCAL_SEEK_SEC + 1, XrShared.IN_LOCAL_B_ACTION)
        assertEquals(XrShared.IN_LOCAL_B_ACTION + 1, XrShared.IN_LOCAL_Y_DANMAKU)
        assertEquals(XrShared.IN_LOCAL_Y_DANMAKU + 1, XrShared.IN_LOCAL_MENU)
        assertEquals(XrShared.IN_LOCAL_MENU + 1, XrShared.IN_ADJUST_ACTIVE)
        assertEquals(XrShared.IN_ADJUST_ACTIVE + 1, XrShared.IN_ADJUST_AXIS)
        assertEquals(XrShared.IN_ADJUST_AXIS + 1, XrShared.IN_ADJUST_FOV_TENTHS)
        assertEquals(XrShared.IN_ADJUST_FOV_TENTHS + 1, XrShared.IN_ADJUST_DIST_CM)
        assertEquals(XrShared.IN_ADJUST_DIST_CM + 1, XrShared.IN_ADJUST_INCHES)
        assertEquals(XrShared.IN_ADJUST_INCHES + 1, XrShared.IN_ADJUST_PRESET)
        assertEquals(XrShared.IN_ADJUST_PRESET + 1, XrShared.IN_ADJUST_SAVED)
        assertEquals(XrShared.IN_ADJUST_SAVED + 1, XrShared.IN_PALETTE_OPEN)
        assertEquals(XrShared.IN_PALETTE_OPEN + 1, XrShared.IN_PALETTE_PINNED)
        assertEquals(XrShared.IN_PALETTE_PINNED + 1, XrShared.IN_PALETTE_HAND_MODE)
        assertEquals(XrShared.IN_PALETTE_HAND_MODE + 1, XrShared.IN_PALETTE_HOVER_X)
        assertEquals(XrShared.IN_PALETTE_HOVER_X + 1, XrShared.IN_PALETTE_HOVER_Y)
        assertEquals(XrShared.IN_PALETTE_HOVER_Y + 1, XrShared.IN_PALETTE_CLICK)
        assertEquals(XrShared.IN_PALETTE_CLICK + 1, XrShared.IN_PALETTE_ROW_STEP)
        assertEquals(XrShared.IN_PALETTE_ROW_STEP + 1, XrShared.IN_PALETTE_ROW_RESET)
        assertEquals(XrShared.IN_PALETTE_ROW_RESET + 1, XrShared.IN_PALETTE_TAB_STEP)
        assertEquals(XrShared.IN_PALETTE_TAB_STEP + 1, XrShared.IN_PALETTE_PAGE_STEP)
        assertEquals(XrShared.IN_PALETTE_PAGE_STEP + 1, XrShared.IN_PALETTE_DIM_FALLBACK)
        assertEquals(XrShared.IN_PALETTE_DIM_FALLBACK + 1, XrShared.IN_CONTENT_PHI_CENTI)
        assertEquals(XrShared.IN_CONTENT_PHI_CENTI + 1, XrShared.IN_STEREO_UNAVAILABLE)
        assertEquals(XrShared.IN_STEREO_UNAVAILABLE + 1, XrShared.IN_DANMAKU_UNAVAILABLE)
        assertEquals(XrShared.IN_DANMAKU_UNAVAILABLE + 1, XrShared.IN_SUBTITLE_UNAVAILABLE)
        assertEquals(XrShared.IN_SUBTITLE_UNAVAILABLE + 1, XrShared.IN_DMZONE_ACTIVE)
        assertEquals(XrShared.IN_DMZONE_ACTIVE + 1, XrShared.IN_DMZONE_AXIS)
        assertEquals(XrShared.IN_DMZONE_AXIS + 1, XrShared.IN_DMZONE_OVERHANG_TENTHS)
        assertEquals(XrShared.IN_DMZONE_OVERHANG_TENTHS + 1, XrShared.IN_DMZONE_GAP_TENTHS)
        assertEquals(XrShared.IN_DMZONE_GAP_TENTHS + 1, XrShared.IN_DMZONE_ROWS)
        assertEquals(XrShared.IN_DMZONE_ROWS + 1, XrShared.IN_DMZONE_SAVED)
        assertEquals(XrShared.IN_DMZONE_SAVED + 1, XrShared.IN_DMZONE_UNDONE)
        assertEquals(XrShared.IN_DMZONE_UNDONE + 1, XrShared.IN_DMZONE_HOVER)
        assertEquals(XrShared.IN_DMZONE_HOVER + 1, XrShared.IN_DMZONE_EFFECTIVE_POS)
        assertEquals(XrShared.IN_DMZONE_EFFECTIVE_POS + 1, XrShared.IN_DMZONE_CLAMP_MASK)
        assertEquals(XrShared.IN_DMZONE_CLAMP_MASK + 1, XrShared.IN_DMZONE_EFF_OVERHANG_TENTHS)
        assertEquals(XrShared.IN_DMZONE_EFF_OVERHANG_TENTHS + 1, XrShared.IN_DMZONE_EFF_GAP_TENTHS)
        assertEquals(XrShared.IN_DMZONE_EFF_GAP_TENTHS + 1, XrShared.IN_DMZONE_EFF_ROWS)
        assertEquals(XrShared.IN_DMZONE_EFF_ROWS + 1, XrShared.IN_DMZONE_EFF_WIDTH_TENTHS)
        assertEquals(XrShared.IN_DMZONE_EFF_WIDTH_TENTHS + 1, XrShared.IN_DMZONE_MIN_WIDTH_TENTHS)
        assertEquals(XrShared.IN_DMZONE_MIN_WIDTH_TENTHS + 1, XrShared.IN_DMZONE_MAX_WIDTH_TENTHS)
        assertEquals(XrShared.IN_DMZONE_MAX_WIDTH_TENTHS + 1, XrShared.IN_TRANSPORT_YIELD_V)
        assertEquals(XrShared.IN_TRANSPORT_YIELD_V + 1, XrShared.IN_PALETTE_RAISE_ENABLED)
        assertEquals(XrShared.IN_PALETTE_RAISE_ENABLED + 1, XrShared.IN_PALETTE_RAISE_TOGGLED)
        assertEquals(XrShared.IN_PALETTE_RAISE_TOGGLED + 1, XrShared.IN_PALETTE_SHOWN_BY_RAISE)
        assertEquals(XrShared.IN_PALETTE_SHOWN_BY_RAISE + 1, XrShared.IN_PALETTE_LEFT_HAND_HINT)
        assertEquals(XrShared.IN_PALETTE_LEFT_HAND_HINT + 1, XrShared.IN_PALETTE_NEAR_RAY)
        assertEquals(XrShared.IN_PALETTE_NEAR_RAY + 1, XrShared.IN_PALETTE_UNTRACKED_TOAST)
        assertEquals(XrShared.IN_PALETTE_UNTRACKED_TOAST + 1, XrShared.IN_SCREEN_CENTER_ELEV_TENTHS)
        assertEquals(XrShared.IN_SCREEN_CENTER_ELEV_TENTHS + 1, XrShared.IN_STICK_BADGE_VISIBLE)
        assertEquals(XrShared.IN_STICK_BADGE_VISIBLE + 1, XrShared.IN_STICK_BADGE_STICK_X)
        assertEquals(XrShared.IN_STICK_BADGE_STICK_X + 1, XrShared.IN_STICK_BADGE_STICK_Y)
        assertEquals(XrShared.IN_STICK_BADGE_STICK_Y + 1, XrShared.IN_STICK_BADGE_LIMITS)
        assertEquals(XrShared.IN_STICK_BADGE_LIMITS + 1, XrShared.IN_DMZONE_SURROUND_MANUAL)
        assertEquals(XrShared.IN_DMZONE_SURROUND_MANUAL + 1, XrShared.IN_DMZONE_SURROUND_AZ_TENTHS)
        assertEquals(XrShared.IN_DMZONE_SURROUND_AZ_TENTHS + 1, XrShared.IN_DMZONE_SURROUND_ELEV_TENTHS)
        assertEquals(XrShared.IN_DMZONE_SURROUND_ELEV_TENTHS + 1, XrShared.IN_DMZONE_SURROUND_RADIUS_CM)
        assertEquals(XrShared.IN_DMZONE_SURROUND_RADIUS_CM + 1, XrShared.IN_DMZONE_SURROUND_RESET)
        assertEquals(XrShared.IN_DMZONE_SURROUND_RESET + 1, XrShared.IN_SCREEN_PITCH_TENTHS)
        assertEquals(XrShared.IN_SCREEN_PITCH_TENTHS + 1, XrShared.IN_SUBTITLE_BELOW_RESERVE_TENTHS)
        assertEquals(XrShared.IN_SUBTITLE_BELOW_RESERVE_TENTHS + 1, XrShared.IN_POSE_FACE_REF)
        assertEquals(3, XrShared.FACE_REF_VALUES)
        assertEquals(XrShared.IN_POSE_FACE_REF + XrShared.FACE_REF_VALUES, XrShared.IN_POSE_NEAR)
        assertEquals(2, XrShared.NEAR_VALUES)
        assertEquals(XrShared.IN_POSE_NEAR + XrShared.NEAR_VALUES, XrShared.IN_ADJUST_NOMINAL_W_MM)
        assertEquals(XrShared.IN_ADJUST_NOMINAL_W_MM + 1, XrShared.IN_LOCAL_SUMMON)
        assertEquals(XrShared.IN_LOCAL_SUMMON + 1, XrShared.IN_IMMERSIVE_DOCK)
        assertEquals(XrShared.IN_IMMERSIVE_DOCK + 1, XrShared.IN_PALETTE_DOCK)
        assertEquals(XrShared.IN_PALETTE_DOCK + 1, XrShared.IN_PT_WIN_ACTIVE)
        assertEquals(XrShared.IN_PT_WIN_ACTIVE + 1, XrShared.IN_PT_WIN_EDITING)
        assertEquals(XrShared.IN_PT_WIN_EDITING + 1, XrShared.IN_PT_WIN_DIRTY)
        assertEquals(XrShared.IN_PT_WIN_DIRTY + 1, XrShared.IN_PT_WIN_COMMIT_TOAST)
        assertEquals(XrShared.IN_PT_WIN_COMMIT_TOAST + 1, XrShared.IN_PT_WIN_PICKER_ACTION)
        assertEquals(XrShared.IN_PT_WIN_PICKER_ACTION + 1, XrShared.IN_PT_WIN_ENABLED)
        assertEquals(XrShared.IN_PT_WIN_ENABLED + 1, XrShared.IN_PT_WIN_HAS_REGION)
        assertEquals(XrShared.IN_PT_WIN_HAS_REGION + 1, XrShared.IN_PT_WIN_CX)
        assertEquals(XrShared.IN_PT_WIN_CX + 1, XrShared.IN_PT_WIN_CY)
        assertEquals(XrShared.IN_PT_WIN_CY + 1, XrShared.IN_PT_WIN_CZ)
        assertEquals(XrShared.IN_PT_WIN_CZ + 1, XrShared.IN_PT_WIN_W)
        assertEquals(XrShared.IN_PT_WIN_W + 1, XrShared.IN_PT_WIN_D)
        assertEquals(XrShared.IN_PT_WIN_D + 1, XrShared.IN_PT_WIN_H)
        assertEquals(XrShared.IN_PT_WIN_H + 1, XrShared.IN_PT_WIN_YAW)
        assertEquals(XrShared.IN_PT_WIN_YAW + 1, XrShared.IN_PT_WIN_FRAME)
        assertEquals(XrShared.IN_PT_WIN_FRAME + 1, XrShared.IN_PT_WIN_APPLIED_SEQ)
        assertEquals(XrShared.IN_PT_WIN_APPLIED_SEQ + 1, XrShared.IN_HIT_SCREEN)
        assertEquals(XrShared.IN_HIT_SCREEN + 1, XrShared.IN_EXTRA_POSE_DIRTY)
        assertEquals(XrShared.IN_EXTRA_POSE_DIRTY + 1, XrShared.IN_ARRANGE_DIRTY)
        assertEquals(XrShared.IN_ARRANGE_DIRTY + 1, XrShared.IN_BAR_SCREEN)
        assertEquals(XrShared.IN_BAR_SCREEN + 1, XrShared.IN_BAR_STATE)
        assertEquals(XrShared.IN_BAR_STATE + 1, XrShared.IN_SLOTS)
        assertEquals(256, XrShared.STICK_BADGE_TEX_SIZE)
        assertEquals(1, XrShared.STICK_BADGE_LIMIT_FAR)
        assertEquals(2, XrShared.STICK_BADGE_LIMIT_NEAR)
        assertEquals(4, XrShared.STICK_BADGE_LIMIT_SHRINK)
        assertEquals(8, XrShared.STICK_BADGE_LIMIT_ENLARGE)
    }

    @Test
    fun f4ApplyDistanceKeepingPhysicalWidthPreservesWidthAndStopsOnlyAtTheDistanceEnds() {
        // Increasing distance from 3.0 -> 4.0 m shrinks FOV while keeping 2*D*tan(fov/2) constant
        val origHalfW = 3.0 * kotlin.math.tan(Math.toRadians(60.0 * 0.5))
        val out = FloatArray(2)
        val hitLimit = ScreenReadout.applyDistanceKeepingPhysicalWidth(60f, 3.0f, 4.0f, out)
        assertFalse(hitLimit)
        assertEquals(4.0f, out[1], 1e-4f)
        assertTrue(out[0] < 60f)
        val newHalfW = out[1] * kotlin.math.tan(Math.toRadians(out[0] * 0.5))
        assertEquals(origHalfW, newHalfW, 1e-3)

        // C2: Small 30 deg screen at 2.0 m pushes past old 30 deg floor to 12 deg (~5.10 m) and,
        // the distance being no longer bound to the size, on out to 12 m at 12 deg
        val hitMinFov = ScreenReadout.applyDistanceKeepingPhysicalWidth(30f, 2.0f, 12.0f, out)
        assertFalse(hitMinFov)
        assertEquals(ScreenReadout.DIST_FOV_MIN_DEG, out[0], 1e-3f)
        assertEquals(12.0f, out[1], 1e-4f)

        // C2: Large 80 deg screen at 6.0 m pulls near past old 90 deg cap to 110 deg (~3.53 m),
        // then on in to 1.2 m at 110 deg
        val hitMaxFov = ScreenReadout.applyDistanceKeepingPhysicalWidth(80f, 6.0f, 1.2f, out)
        assertFalse(hitMaxFov)
        assertEquals(ScreenReadout.DIST_FOV_MAX_DEG, out[0], 1e-3f)
        assertEquals(1.2f, out[1], 1e-4f)

        // C2: 50 deg screen at 3.0 m travels out to 12.0 m without hitting either clamp now...
        val hit12 = ScreenReadout.applyDistanceKeepingPhysicalWidth(50f, 3.0f, 12.0f, out)
        assertFalse(hit12)
        assertEquals(12.0f, out[1], 1e-3f)
        assertTrue(out[0] > 12.5f && out[0] < 14.5f)
        // ...and on out to the 40 m end: 12 deg wide from 13.31 m on, so 8.41 m wide there,
        // exactly as native's C2 test
        val hitFar = ScreenReadout.applyDistanceKeepingPhysicalWidth(50f, 3.0f, 40.0f, out)
        assertTrue(hitFar)
        assertEquals(ScreenReadout.DIST_MAX_M, out[1], 1e-4f)
        assertEquals(ScreenReadout.DIST_FOV_MIN_DEG, out[0], 1e-3f)
        // The 巨幕 (80 deg at 30 m, 50.3 m wide) goes out to the 40 m cap, 64.3 deg wide there
        val giantFar = ScreenReadout.applyDistanceKeepingPhysicalWidth(
            ScreenReadout.GIANT_FOV_DEG, ScreenReadout.GIANT_DIST_M, 60.0f, out,
        )
        assertTrue(giantFar)
        assertEquals(ScreenReadout.DIST_MAX_M, out[1], 1e-4f)
        assertEquals(64.3f, out[0], 0.1f)
        // Item 3: 1.2 m is no longer the floor, so pulling it there hits nothing (98.8 deg)...
        val atComfort = ScreenReadout.applyDistanceKeepingPhysicalWidth(50f, 3.0f, 1.2f, out)
        assertFalse(atComfort)
        assertEquals(1.2f, out[1], 1e-3f)
        assertTrue(out[0] > 97.0f && out[0] < 101.0f)
        // ...and pulling on reaches the 0.5 m end: 110 deg wide from 0.98 m in
        val hitNear = ScreenReadout.applyDistanceKeepingPhysicalWidth(50f, 3.0f, 0.5f, out)
        assertTrue(hitNear)
        assertEquals(ScreenReadout.DIST_MIN_M, out[1], 1e-5f)
        assertEquals(ScreenReadout.DIST_FOV_MAX_DEG, out[0], 1e-3f)
        // A non-finite target stays put
        assertFalse(ScreenReadout.applyDistanceKeepingPhysicalWidth(50f, 3.0f, Float.NaN, out))
        assertEquals(3.0f, out[1], 1e-5f)
        assertEquals(50.0f, out[0], 1e-3f)
        // A small 30 deg screen at 1.5 m (0.80 m wide) does reach 0.5 m, at 77.6 deg
        val hitFloor = ScreenReadout.applyDistanceKeepingPhysicalWidth(30f, 1.5f, 0.3f, out)
        assertTrue(hitFloor)
        assertEquals(0.5f, out[1], 1e-4f)
        assertEquals(77.6f, out[0], 0.1f)

        // C4: physicalRefFovDeg is invariant across distance pushes at constant physical width
        val refAt3 = ScreenReadout.physicalRefFovDeg(50f, 3.0f)
        val refAt12 = ScreenReadout.physicalRefFovDeg(
            ScreenReadout.fovDegFromFlatWidth(ScreenReadout.flatWidthMeters(50f, 3.0f), 12.0f),
            12.0f,
        )
        assertEquals(refAt3, refAt12, 1e-3f)
    }

    @Test
    fun nominalWidthHelpersMatchNativeNumbers() {
        // The same numbers native testNominalWidthRoundTrip holds (xr_screen_ctrl.c)
        val w0 = ScreenReadout.flatWidthMeters(50f, 3f)
        assertEquals(2.7978f, w0, 1e-4f)
        val out = FloatArray(2)
        assertTrue(ScreenReadout.applyDistanceNominal(w0, 3f, 40f, out))
        assertEquals(40f, out[1], 1e-5f)
        assertEquals(12f, out[0], 1e-4f)
        assertFalse(ScreenReadout.applyDistanceNominal(w0, 40f, 3f, out))
        assertEquals(3f, out[1], 1e-5f)
        assertEquals(50f, out[0], 1e-3f)
        assertTrue(ScreenReadout.applyDistanceNominal(w0, 3f, 0.5f, out))
        assertEquals(110f, out[0], 1e-4f)
        assertFalse(ScreenReadout.applyDistanceNominal(w0, 0.5f, 3f, out))
        assertEquals(50f, out[0], 1e-3f)
        assertEquals(22.6029f, ScreenReadout.fovForNominalWidth(w0, 7f), 2e-3f)
        assertEquals(12.0088f, ScreenReadout.fovForNominalWidth(w0, 13.3f), 2e-3f)
        assertEquals(12f, ScreenReadout.fovForNominalWidth(w0, 20f), 1e-4f)
        assertEquals(86.0061f, ScreenReadout.fovForNominalWidth(w0, 1.5f), 2e-3f)
        assertEquals(109.9745f, ScreenReadout.fovForNominalWidth(w0, 0.98f), 2e-3f)
        assertEquals(110f, ScreenReadout.fovForNominalWidth(ScreenReadout.flatWidthMeters(80f, 30f), 3f), 1e-4f)
        // What a kept width is worth
        assertEquals(w0, ScreenReadout.nominalWidthFor(0f, 50f, 3f), 1e-5f)
        assertEquals(w0, ScreenReadout.nominalWidthFor(-1f, 50f, 3f), 1e-5f)
        assertEquals(w0, ScreenReadout.nominalWidthFor(Float.NaN, 50f, 3f), 1e-5f)
        assertEquals(w0, ScreenReadout.nominalWidthFor(w0, 12f, 40f), 1e-5f)
        assertEquals(w0, ScreenReadout.nominalWidthFor(w0, 12.09f, 39.7f), 1e-5f)
        assertEquals(ScreenReadout.flatWidthMeters(12f, 40f),
            ScreenReadout.nominalWidthFor(ScreenReadout.flatWidthMeters(20f, 40f), 12f, 40f), 1e-4f)
        assertEquals(w0, ScreenReadout.nominalWidthFor(w0, 110f, 0.5f), 1e-5f)
        assertEquals(ScreenReadout.flatWidthMeters(110f, 0.5f), ScreenReadout.nominalWidthFor(0.5f, 110f, 0.5f), 1e-4f)
        assertEquals(w0 * 1.005f, ScreenReadout.nominalWidthFor(w0 * 1.005f, 50f, 3f), 1e-5f)
        assertEquals(w0, ScreenReadout.nominalWidthFor(w0 * 1.2f, 50f, 3f), 1e-5f)
        assertEquals(ScreenReadout.flatWidthMeters(30f, 3f), ScreenReadout.nominalWidthFor(w0, 30f, 3f), 1e-5f)
        assertEquals(ScreenReadout.NOMINAL_MAX_W, ScreenReadout.nominalWidthFor(1000f, 110f, 40f), 1e-3f)
        assertEquals(ScreenReadout.flatWidthMeters(110f, 40f), ScreenReadout.NOMINAL_MAX_W, 1e-3f)
        assertEquals(ScreenReadout.flatWidthMeters(12f, 0.5f), ScreenReadout.NOMINAL_MIN_W, 1e-5f)
        // The screen that shows its width: the old call is the same thing
        assertTrue(ScreenReadout.applyDistanceKeepingPhysicalWidth(50f, 3f, 40f, out))
        assertEquals(12f, out[0], 1e-4f)
    }

    @Test
    fun aKeptNominalWidthIsTheScreensWhateverTheHeadReads() {
        // The same numbers as native testNominalWidthSurvivesTheHead
        val w0 = ScreenReadout.flatWidthMeters(50f, 3f)
        assertEquals(3.0f, ScreenReadout.NOMINAL_EDGE_TOL_DEG, 0f)
        assertEquals(w0, ScreenReadout.keptNominalWidth(w0, 109.5f, 0.505f), 1e-6f)
        assertEquals(w0, ScreenReadout.keptNominalWidth(w0, 40f, 3f), 1e-6f)
        assertEquals(ScreenReadout.flatWidthMeters(40f, 3f), ScreenReadout.keptNominalWidth(0f, 40f, 3f), 1e-5f)
        assertEquals(ScreenReadout.flatWidthMeters(40f, 3f), ScreenReadout.keptNominalWidth(Float.NaN, 40f, 3f), 1e-5f)
        assertEquals(ScreenReadout.NOMINAL_MAX_W, ScreenReadout.keptNominalWidth(1000f, 40f, 3f), 1e-3f)
        assertEquals(ScreenReadout.NOMINAL_MIN_W, ScreenReadout.keptNominalWidth(0.01f, 40f, 3f), 1e-6f)
        // A save in place reads the angle off the head: the check of a save still keeps W
        val p05 = ScreenReadout.flatWidthMeters(110f, 0.5f)
        assertEquals(w0, ScreenReadout.nominalWidthFor(w0, ScreenReadout.fovDegFromFlatWidth(p05, 0.505f), 0.505f), 1e-5f)
        assertEquals(w0, ScreenReadout.nominalWidthFor(w0, ScreenReadout.fovDegFromFlatWidth(p05, 0.52f), 0.52f), 1e-5f)
        val p14 = ScreenReadout.flatWidthMeters(12f, 14f)
        assertEquals(w0, ScreenReadout.nominalWidthFor(w0, ScreenReadout.fovDegFromFlatWidth(p14, 13.4f), 13.4f), 1e-5f)
        // ...and one that does not fit the size saved with it is the width that size makes
        assertEquals(ScreenReadout.flatWidthMeters(20f, 40f), ScreenReadout.nominalWidthFor(w0, 20f, 40f), 1e-4f)
        assertEquals(ScreenReadout.flatWidthMeters(100f, 0.5f), ScreenReadout.nominalWidthFor(w0, 100f, 0.5f), 1e-4f)
    }

    @Test
    fun twoDSettingsSizesKeepNoNominalWidth() {
        val w0 = ScreenReadout.flatWidthMeters(50f, 3f)
        val store = MapPrefsStore()
        com.limelight.local.stream.LocalScreenDims.putDistM(store, 40f)
        com.limelight.local.stream.LocalScreenDims.putSizeM(store, ScreenReadout.flatWidthMeters(12f, 40f))
        com.limelight.local.stream.LocalScreenDims.putNominalWidthM(store, w0)
        StreamSettingsMapper.setScreenFovDeg(store, 60f)
        assertEquals(0, com.limelight.local.stream.LocalScreenDims.nominalWidthMm(store as com.limelight.local.stream.PrefsStore))
        com.limelight.local.stream.LocalScreenDims.putNominalWidthM(store, w0)
        StreamSettingsMapper.setScreenDistanceMeters(store, 4f)
        assertEquals(0, com.limelight.local.stream.LocalScreenDims.nominalWidthMm(store as com.limelight.local.stream.PrefsStore))
        com.limelight.local.stream.LocalScreenDims.putNominalWidthM(store, w0)
        StreamSettingsMapper.setScreenSize(store, com.limelight.local.stream.ScreenSizePreset.values().first())
        assertEquals(0, com.limelight.local.stream.LocalScreenDims.nominalWidthMm(store as com.limelight.local.stream.PrefsStore))
        com.limelight.local.stream.LocalScreenDims.putNominalWidthM(store, w0)
        StreamSettingsMapper.setScreenDistance(store, com.limelight.local.stream.ScreenDistancePreset.values().first())
        assertEquals(0, com.limelight.local.stream.LocalScreenDims.nominalWidthMm(store as com.limelight.local.stream.PrefsStore))
        // ...so the size 2D Settings set is the one read back
        val back = com.limelight.local.PaletteStore.readGlobal(store)
        assertEquals(ScreenReadout.flatWidthMeters(back.screenFovDeg, back.screenDistM), back.screenNominalWidthM, 0.01f)
    }

    @Test
    fun distanceRoundTripInSmallStepsComesBackToTheAngleItLeft() {
        // Review: 50 deg at 3 m out to 40 m and back came back 109 deg, in to 0.5 m and back 26.8
        val w0 = ScreenReadout.flatWidthMeters(50f, 3f)
        val out = floatArrayOf(50f, 3f)
        repeat(200) { ScreenReadout.applyDistanceNominal(w0, out[1], out[1] * 1.03f, out) }
        assertEquals(40f, out[1], 1e-5f)
        assertEquals(12f, out[0], 1e-4f)
        var guard = 0
        while (out[1] > 3f + 1e-4f && guard++ < 400) {
            ScreenReadout.applyDistanceNominal(w0, out[1], maxOf(3f, out[1] / 1.03f), out)
        }
        assertEquals(3f, out[1], 1e-5f)
        assertEquals(50f, out[0], 1e-3f)
        repeat(200) { ScreenReadout.applyDistanceNominal(w0, out[1], out[1] / 1.03f, out) }
        assertEquals(0.5f, out[1], 1e-5f)
        assertEquals(110f, out[0], 1e-4f)
        guard = 0
        while (out[1] < 3f - 1e-4f && guard++ < 400) {
            ScreenReadout.applyDistanceNominal(w0, out[1], minOf(3f, out[1] * 1.03f), out)
        }
        assertEquals(50f, out[0], 1e-3f)
    }

    @Test
    fun localNominalWidthIsStoredAndOldSavesWithoutItReadAsTheWidthShown() {
        val w0 = ScreenReadout.flatWidthMeters(50f, 3f)
        // Saved pushed out to 40 m (12 deg): the 50 deg screen's width comes back with it
        val store = MapPrefsStore()
        com.limelight.local.PaletteStore.saveGlobal(
            store,
            com.limelight.local.GlobalPaletteSettings(screenFovDeg = 12f, screenDistM = 40f, screenNominalWidthM = w0),
        )
        assertEquals(Math.round(w0 * 1000f),
            store.getInt(PreferenceConfiguration.VR_LOCAL_NOMINAL_WIDTH_MM_PREF_STRING, -1))
        assertEquals(Math.round(w0 * 1000f), com.limelight.local.stream.LocalScreenDims.nominalWidthMm(store as com.limelight.local.stream.PrefsStore))
        val back = com.limelight.local.PaletteStore.readGlobal(store)
        assertEquals(12f, back.screenFovDeg, 0.05f)
        assertEquals(40f, back.screenDistM, 1e-3f)
        assertEquals(w0, back.screenNominalWidthM, 1e-3f)

        // A save from before the width was kept (the size and distance alone): the width shown
        val old = MapPrefsStore()
        com.limelight.local.stream.LocalScreenDims.putDistM(old, 40f)
        com.limelight.local.stream.LocalScreenDims.putSizeM(old, ScreenReadout.flatWidthMeters(12f, 40f))
        assertEquals(0, com.limelight.local.stream.LocalScreenDims.nominalWidthMm(old as com.limelight.local.stream.PrefsStore))
        val migrated = com.limelight.local.PaletteStore.readGlobal(old)
        assertEquals(12f, migrated.screenFovDeg, 0.05f)
        assertEquals(ScreenReadout.flatWidthMeters(12f, 40f), migrated.screenNominalWidthM, 0.02f)

        // One that no longer fits the size stored beside it (2D Settings changed the size): the
        // width shown
        val stale = MapPrefsStore()
        com.limelight.local.stream.LocalScreenDims.putDistM(stale, 3f)
        com.limelight.local.stream.LocalScreenDims.putSizeM(stale, ScreenReadout.flatWidthMeters(70f, 3f))
        com.limelight.local.stream.LocalScreenDims.putNominalWidthM(stale, w0)
        val staleBack = com.limelight.local.PaletteStore.readGlobal(stale)
        assertEquals(70f, staleBack.screenFovDeg, 0.05f)
        assertEquals(ScreenReadout.flatWidthMeters(70f, 3f), staleBack.screenNominalWidthM, 0.01f)

        // Nothing kept is written as nothing; widths are held to their range
        val none = MapPrefsStore()
        com.limelight.local.stream.LocalScreenDims.putNominalWidthM(none, 0f)
        assertEquals(0, com.limelight.local.stream.LocalScreenDims.nominalWidthMm(none as com.limelight.local.stream.PrefsStore))
        com.limelight.local.stream.LocalScreenDims.putNominalWidthM(none, 1000f)
        assertEquals(Math.round(ScreenReadout.NOMINAL_MAX_W * 1000f),
            com.limelight.local.stream.LocalScreenDims.nominalWidthMm(none as com.limelight.local.stream.PrefsStore))
    }

    @Test
    fun farthestStaysFarthestAcrossAResize() {
        // Headset report: pushed all the way out, then resized, it was no longer all the way
        // out. The ends are 40 m and 0.5 m for every size and a resize keeps the distance.
        val out = FloatArray(2)
        assertTrue(ScreenReadout.applyDistanceKeepingPhysicalWidth(50f, 3.0f, 1000f, out))
        assertEquals(ScreenReadout.DIST_MAX_M, out[1], 1e-4f)
        for (raw in floatArrayOf(5f, 30f, 50f, 64f, 90f, 200f)) {
            val fov = ScreenReadout.clampLocalSizeTarget(out[0], raw)
            val again = FloatArray(2)
            // Pushing on after the resize is the limit at once and moves nothing
            assertTrue(ScreenReadout.applyDistanceKeepingPhysicalWidth(fov, ScreenReadout.DIST_MAX_M, 41f, again))
            assertEquals(ScreenReadout.DIST_MAX_M, again[1], 1e-5f)
            assertEquals(fov, again[0], 1e-3f)
        }
        assertTrue(ScreenReadout.applyDistanceKeepingPhysicalWidth(50f, 3.0f, 0.01f, out))
        assertEquals(ScreenReadout.DIST_MIN_M, out[1], 1e-5f)
        for (raw in floatArrayOf(5f, 30f, 50f, 90f, 200f)) {
            val fov = ScreenReadout.clampLocalSizeTarget(out[0], raw)
            val again = FloatArray(2)
            assertTrue(ScreenReadout.applyDistanceKeepingPhysicalWidth(fov, ScreenReadout.DIST_MIN_M, 0.4f, again))
            assertEquals(ScreenReadout.DIST_MIN_M, again[1], 1e-5f)
        }
        // Every size from every start reaches both ends, inside 12..110 deg and the 120 m cap
        for (fi in 0..20) {
            val f0 = 12f + 98f * fi / 20f
            for (di in 0..20) {
                val d0 = (ScreenReadout.DIST_MIN_M * Math.pow(
                    (ScreenReadout.DIST_MAX_M / ScreenReadout.DIST_MIN_M).toDouble(), di / 20.0,
                )).toFloat()
                assertTrue(ScreenReadout.applyDistanceKeepingPhysicalWidth(f0, d0, 1000f, out))
                assertEquals(ScreenReadout.DIST_MAX_M, out[1], 1e-5f)
                assertTrue(out[0] >= ScreenReadout.DIST_FOV_MIN_DEG - 1e-4f && out[0] <= ScreenReadout.DIST_FOV_MAX_DEG + 1e-4f)
                assertTrue(ScreenReadout.flatWidthMeters(out[0], out[1]) < 120f)
                assertTrue(ScreenReadout.applyDistanceKeepingPhysicalWidth(f0, d0, 0.01f, out))
                assertEquals(ScreenReadout.DIST_MIN_M, out[1], 1e-6f)
                assertTrue(out[0] >= ScreenReadout.DIST_FOV_MIN_DEG - 1e-4f && out[0] <= ScreenReadout.DIST_FOV_MAX_DEG + 1e-4f)
            }
        }
    }

    @Test
    fun item3LocalScreenPullsInToHalfAMetreWithComfortDetent() {
        // Local playback 0.5..40 m, 1.2 m (the old floor) kept as a detent and a tick label
        assertEquals(0.5f, ScreenReadout.DIST_MIN_M, 1e-6f)
        assertEquals(1.2f, ScreenReadout.DIST_COMFORT_M, 1e-6f)
        assertEquals(40.0f, ScreenReadout.DIST_MAX_M, 1e-6f)
        assertEquals(listOf(1.2f, 2.0f, 3.0f, 5.0f), ScreenReadout.DIST_DETENTS.toList())
        assertEquals(listOf("1.2", "2", "3", "5"), ScreenReadout.DIST_TICK_LABELS.toList())
        assertEquals(4, ScreenReadout.DIST_TICK_POSITIONS.size)
        assertEquals(
            (kotlin.math.ln(2.4) / kotlin.math.ln(80.0)).toFloat(),
            ScreenReadout.DIST_TICK_POSITIONS[0],
            1e-5f,
        )
        assertEquals(0.0f, ScreenReadout.distNorm(0.5f), 1e-6f)
        assertEquals(0.0f, ScreenReadout.distNorm(0.3f), 1e-6f)
        assertEquals(1.0f, ScreenReadout.distNorm(40.0f), 1e-6f)
        assertEquals((kotlin.math.ln(24.0) / kotlin.math.ln(80.0)).toFloat(), ScreenReadout.distNorm(12.0f), 1e-5f)
        assertEquals((kotlin.math.ln(2.4) / kotlin.math.ln(80.0)).toFloat(), ScreenReadout.distNorm(1.2f), 1e-5f)
        assertEquals(0.5f, ScreenReadout.clampDist(0.3f), 1e-6f)
        assertEquals(0.8f, ScreenReadout.clampDist(0.8f), 1e-6f)
        assertEquals(20.0f, ScreenReadout.clampDist(20.0f), 1e-6f)
        assertEquals(40.0f, ScreenReadout.clampDist(55.0f), 1e-6f)
        assertEquals(5, ScreenReadout.MIN_SCREEN_DIST_DM)
        assertEquals(3, ScreenReadout.MIN_SCREEN_SIZE_DM)
        // The local pref bounds hold the far end: 40 m, and 110 deg there (114.25 m) under 120 m
        assertEquals(400, ScreenReadout.MAX_SCREEN_DIST_DM)
        assertEquals(1200, ScreenReadout.MAX_SCREEN_SIZE_DM)
        assertTrue(ScreenReadout.flatWidthMeters(ScreenReadout.DIST_FOV_MAX_DEG, ScreenReadout.DIST_MAX_M) * 10f
            <= ScreenReadout.MAX_SCREEN_SIZE_DM)
        // The 巨幕 preset as native's SCREEN_GIANT_* (xr_screen_ctrl.h)
        assertEquals(80.0f, ScreenReadout.GIANT_FOV_DEG, 1e-6f)
        assertEquals(30.0f, ScreenReadout.GIANT_DIST_M, 1e-6f)
        assertEquals(6.5f, ScreenReadout.GIANT_ELEV_DEG, 1e-6f)
        assertTrue(com.limelight.local.PaletteController.isDistDetent(1.2f))
        assertTrue(com.limelight.local.PaletteController.isDistDetent(2.0f))
        assertFalse(com.limelight.local.PaletteController.isDistDetent(0.8f))
        assertEquals(1.2f, com.limelight.local.PaletteController.snapDistDetent(1.22f), 1e-6f)

        // The smallest screen, 30 deg at 0.5 m, is 0.27 m wide: still above the 3 dm pref floor's
        // rounding (it saves as 3 dm) and the native 0.25 m minimum width
        val smallestW = ScreenReadout.flatWidthMeters(30.0f, 0.5f)
        assertEquals(0.268f, smallestW, 1e-3f)
        assertEquals(3, kotlin.math.round(smallestW * 10.0f).toInt())

        // An old placement saved at the 1.2 m floor (12 dm) loads at 1.2 m: no jump
        val oldStore = MapPrefsStore()
        oldStore.putInt(PreferenceConfiguration.VR_LOCAL_DISTANCE_PREF_STRING, 12)
        oldStore.putInt(
            PreferenceConfiguration.VR_LOCAL_SCREEN_SIZE_PREF_STRING,
            kotlin.math.round(ScreenReadout.flatWidthMeters(50.0f, 1.2f) * 10.0f).toInt(),
        )
        val oldLocal = com.limelight.local.PaletteStore.readGlobal(oldStore)
        assertEquals(1.2f, oldLocal.screenDistM, 1e-5f)
        assertEquals(50.0f, oldLocal.screenFovDeg, 3.0f)
        assertEquals(12, PreferenceConfiguration.readPreferences(oldStore, HeadsetProfile.STANDARD).vrLocalDistance)

        // A new near placement saves and loads at 0.5 m (5 dm), not clamped back to 1.2 m
        val nearStore = MapPrefsStore()
        com.limelight.local.PaletteStore.saveGlobal(
            nearStore,
            com.limelight.local.PaletteStore.readGlobal(nearStore).copy(screenFovDeg = 30.0f, screenDistM = 0.5f),
        )
        assertEquals(5, PreferenceConfiguration.readPreferences(nearStore, HeadsetProfile.STANDARD).vrLocalDistance)
        val nearLocal = com.limelight.local.PaletteStore.readGlobal(nearStore)
        assertEquals(0.5f, nearLocal.screenDistM, 1e-5f)
        // The centimetre keys beside the decimetre ones keep the 0.27 m width, so it reloads at
        // the 30 deg it was saved at rather than the 33.4 deg 0.3 m would give
        assertEquals(30.0f, nearLocal.screenFovDeg, 0.3f)
        // Below the floor it is held at 0.5 m
        nearStore.putInt(PreferenceConfiguration.VR_LOCAL_DISTANCE_PREF_STRING, 2)
        assertEquals(5, PreferenceConfiguration.readPreferences(nearStore, HeadsetProfile.STANDARD).vrLocalDistance)
        assertEquals(0.5f, com.limelight.local.PaletteStore.readGlobal(nearStore).screenDistM, 1e-5f)

        // PC streaming keeps 2..8 m even when handed a near local distance
        val stream = MapPrefsStore()
        StreamSettingsMapper.setScreenDistanceMeters(stream, 0.5f)
        assertEquals(20, StreamSettingsMapper.read(stream, HeadsetProfile.STANDARD).actualScreenDistanceDm)
        val dims = PreferenceConfiguration.clampStreamingScreenDimensions(5, 3)
        assertEquals(20, dims[0])
    }

    @Test
    fun localPlacementPersistsInCentimetresAndOlderDecimetreStoresStillLoad() {
        // A screen pulled in to 0.54 m at 30 deg comes back there, not at 0.5 m / 33.4 deg
        val store = MapPrefsStore()
        com.limelight.local.PaletteStore.saveGlobal(
            store,
            com.limelight.local.PaletteStore.readGlobal(store).copy(screenFovDeg = 30.0f, screenDistM = 0.54f),
        )
        assertEquals(5, store.getInt(PreferenceConfiguration.VR_LOCAL_DISTANCE_PREF_STRING, -1))
        assertEquals(54, store.getInt(PreferenceConfiguration.VR_LOCAL_DISTANCE_CM_PREF_STRING, -1))
        val back = com.limelight.local.PaletteStore.readGlobal(store)
        assertEquals(0.54f, back.screenDistM, 1e-4f)
        assertEquals(30.0f, back.screenFovDeg, 0.3f)
        val cfg = PreferenceConfiguration.readPreferences(store, HeadsetProfile.STANDARD)
        assertEquals(5, cfg.vrLocalDistance)
        assertEquals(54, cfg.vrLocalDistanceCm)
        assertEquals(29, cfg.vrLocalScreenSizeCm)
        // What a decimetre store alone would have given back
        assertEquals(
            33.4f,
            ScreenReadout.fovDegFromFlatWidth(cfg.vrLocalScreenSize / 10.0f, cfg.vrLocalDistance / 10.0f),
            0.1f,
        )
        // Saved again unchanged, it stays put: no creep over repeated adjusts
        com.limelight.local.PaletteStore.saveGlobal(store, back)
        assertEquals(0.54f, com.limelight.local.PaletteStore.readGlobal(store).screenDistM, 1e-4f)
        assertEquals(30.0f, com.limelight.local.PaletteStore.readGlobal(store).screenFovDeg, 0.3f)

        // A store from before the centimetre keys loads its decimetres exactly as before
        val old = MapPrefsStore()
        old.putInt(PreferenceConfiguration.VR_LOCAL_DISTANCE_PREF_STRING, 14)
        old.putInt(PreferenceConfiguration.VR_LOCAL_SCREEN_SIZE_PREF_STRING, 16)
        val oldCfg = PreferenceConfiguration.readPreferences(old, HeadsetProfile.STANDARD)
        assertEquals(140, oldCfg.vrLocalDistanceCm)
        assertEquals(160, oldCfg.vrLocalScreenSizeCm)
        assertEquals(1.4f, com.limelight.local.PaletteStore.readGlobal(old).screenDistM, 1e-5f)

        // A decimetre key moved since (an older build writing decimetres alone) wins over a
        // centimetre key that no longer rounds to it
        store.putInt(PreferenceConfiguration.VR_LOCAL_DISTANCE_PREF_STRING, 20)
        assertEquals(200, PreferenceConfiguration.readPreferences(store, HeadsetProfile.STANDARD).vrLocalDistanceCm)
        assertEquals(2.0f, com.limelight.local.PaletteStore.readGlobal(store).screenDistM, 1e-5f)
        assertEquals(54, ScreenReadout.localCentimetres(5, true, 54))
        assertEquals(55, ScreenReadout.localCentimetres(5, true, 55))
        assertEquals(50, ScreenReadout.localCentimetres(5, true, 56))
        assertEquals(50, ScreenReadout.localCentimetres(5, false, 54))

        // 2D Settings sets decimetre defaults and rewrites the finer keys with them, even where
        // its value would still round to the old ones: both keys of each always agree
        val twoD = MapPrefsStore()
        com.limelight.local.PaletteStore.saveGlobal(
            twoD,
            com.limelight.local.PaletteStore.readGlobal(twoD).copy(screenFovDeg = 50.0f, screenDistM = 2.04f),
        )
        StreamSettingsMapper.setScreenDistanceMeters(twoD, 2.0f)
        assertEquals(200, twoD.getInt(PreferenceConfiguration.VR_LOCAL_DISTANCE_CM_PREF_STRING, -1))
        assertEquals(20, twoD.getInt(PreferenceConfiguration.VR_LOCAL_DISTANCE_PREF_STRING, -1))
        assertLocalKeysAgree(twoD)
        assertEquals(50.0f, com.limelight.local.PaletteStore.readGlobal(twoD).screenFovDeg, 0.3f)
        assertEquals(2.0f, com.limelight.local.PaletteStore.readGlobal(twoD).screenDistM, 1e-5f)
        assertEquals(200, PreferenceConfiguration.readPreferences(twoD, HeadsetProfile.STANDARD).vrLocalDistanceCm)

        // The smallest screen keeps its 0.27 m width instead of the 0.3 m decimetre floor
        val smallest = MapPrefsStore()
        PreferenceConfiguration.saveLocalScreenDimensions(smallest.asSharedPreferences(), 30.0f, 0.5f)
        val smallCfg = PreferenceConfiguration.readPreferences(smallest, HeadsetProfile.STANDARD)
        assertEquals(50, smallCfg.vrLocalDistanceCm)
        assertEquals(27, smallCfg.vrLocalScreenSizeCm)
        assertEquals(3, smallCfg.vrLocalScreenSize)
    }

    private fun assertLocalKeysAgree(store: MapPrefsStore) {
        val pairs = listOf(
            PreferenceConfiguration.VR_LOCAL_DISTANCE_PREF_STRING to PreferenceConfiguration.VR_LOCAL_DISTANCE_CM_PREF_STRING,
            PreferenceConfiguration.VR_LOCAL_SCREEN_SIZE_PREF_STRING to PreferenceConfiguration.VR_LOCAL_SCREEN_SIZE_CM_PREF_STRING,
        )
        for ((dmKey, cmKey) in pairs) {
            if (!store.contains(dmKey)) continue
            assertTrue("$cmKey written beside $dmKey", store.contains(cmKey))
            val dm = store.getInt(dmKey, -1)
            val cm = store.getInt(cmKey, -1)
            assertEquals("$cmKey ($cm) rounds to $dmKey ($dm)", cm, ScreenReadout.localCentimetres(dm, true, cm))
        }
    }

    @Test
    fun everyLocalDimsWriterKeepsCentimetresAndAngleAtHalfAMetre() {
        // 2D Settings' angle at a local screen pulled in to 0.54 m: 30 deg reloads as 30, not
        // the 33.4 the decimetre distance (0.5 m) gave
        val store = MapPrefsStore()
        com.limelight.local.PaletteStore.saveGlobal(
            store,
            com.limelight.local.PaletteStore.readGlobal(store).copy(screenFovDeg = 50.0f, screenDistM = 0.54f),
        )
        assertLocalKeysAgree(store)
        StreamSettingsMapper.setScreenFovDeg(store, 30.0f)
        assertLocalKeysAgree(store)
        assertEquals(54, store.getInt(PreferenceConfiguration.VR_LOCAL_DISTANCE_CM_PREF_STRING, -1))
        val back = com.limelight.local.PaletteStore.readGlobal(store)
        assertEquals(0.54f, back.screenDistM, 1e-4f)
        assertEquals(30.0f, back.screenFovDeg, 0.3f)
        val cfg = PreferenceConfiguration.readPreferences(store, HeadsetProfile.STANDARD)
        assertEquals(54, cfg.vrLocalDistanceCm)
        assertEquals(
            30.0f,
            ScreenReadout.fovDegFromFlatWidth(cfg.vrLocalScreenSizeCm / 100.0f, cfg.vrLocalDistanceCm / 100.0f),
            0.3f,
        )
        // Over and over, no creep
        for (i in 0 until 5) {
            StreamSettingsMapper.setScreenFovDeg(store, 30.0f)
            assertEquals(30.0f, com.limelight.local.PaletteStore.readGlobal(store).screenFovDeg, 0.3f)
        }
        // Each angle 2D Settings offers, at 0.54 m
        for (fov in floatArrayOf(30.0f, 45.0f, 60.0f, 75.0f, 90.0f)) {
            StreamSettingsMapper.setScreenFovDeg(store, fov)
            assertLocalKeysAgree(store)
            assertEquals(fov, com.limelight.local.PaletteStore.readGlobal(store).screenFovDeg, 0.6f)
            assertEquals(0.54f, com.limelight.local.PaletteStore.readGlobal(store).screenDistM, 1e-4f)
        }

        // The preset writers and the distance writer keep both keys of each together as well
        for (preset in com.limelight.local.stream.ScreenSizePreset.values()) {
            StreamSettingsMapper.setScreenSize(store, preset)
            assertLocalKeysAgree(store)
            assertEquals(preset.decimeters * 10, store.getInt(PreferenceConfiguration.VR_LOCAL_SCREEN_SIZE_CM_PREF_STRING, -1))
        }
        for (preset in com.limelight.local.stream.ScreenDistancePreset.values()) {
            StreamSettingsMapper.setScreenDistance(store, preset)
            assertLocalKeysAgree(store)
            assertEquals(preset.decimeters * 10, store.getInt(PreferenceConfiguration.VR_LOCAL_DISTANCE_CM_PREF_STRING, -1))
        }
        // The distance writer keeps the local angle read in centimetres: 30 deg at 0.54 m moved
        // to 3 m stays 30 deg (read in decimetres it would have been 33.4)
        val moved = MapPrefsStore()
        com.limelight.local.PaletteStore.saveGlobal(
            moved,
            com.limelight.local.PaletteStore.readGlobal(moved).copy(screenFovDeg = 30.0f, screenDistM = 0.54f),
        )
        StreamSettingsMapper.setScreenDistanceMeters(moved, 3.0f)
        assertLocalKeysAgree(moved)
        assertEquals(3.0f, com.limelight.local.PaletteStore.readGlobal(moved).screenDistM, 1e-4f)
        assertEquals(30.0f, com.limelight.local.PaletteStore.readGlobal(moved).screenFovDeg, 0.3f)

        // The renderer's own writer, too
        val renderer = MapPrefsStore()
        PreferenceConfiguration.saveLocalScreenDimensions(renderer.asSharedPreferences(), 30.0f, 0.54f)
        assertLocalKeysAgree(renderer)
        assertEquals(30.0f, com.limelight.local.PaletteStore.readGlobal(renderer).screenFovDeg, 0.3f)
    }

    @Test
    fun savedPoseCarriesItsFaceReferenceAndOlderPosesStillParse() {
        val pose = floatArrayOf(0.1f, 1.2f, -0.6f, 0.0f, 0.2f, 0.0f, 0.98f, 1.4f, 0.0f, 0.0f)
        val ref = floatArrayOf(9.0f, 0.15f, 1.6f, -0.02f)
        val encoded = ScreenReadout.formatSavedPose(pose, 0, true, ref, 1)
        assertEquals(14, encoded.split(",").size)
        val outPose = FloatArray(10)
        val outPitch = BooleanArray(1)
        val outRef = FloatArray(4)
        assertTrue(ScreenReadout.parseSavedPose(encoded, outPose, outPitch, outRef))
        assertTrue(outPitch[0])
        for (i in 0 until 10) assertEquals(pose[i], outPose[i], 1e-6f)
        assertEquals(1.0f, outRef[3], 0f)
        assertEquals(0.15f, outRef[0], 1e-6f)
        assertEquals(1.6f, outRef[1], 1e-6f)
        assertEquals(-0.02f, outRef[2], 1e-6f)

        // Saved by an earlier build (10 or 11 fields): no reference
        for (legacy in listOf(
            "0.1,1.2,-0.6,0.0,0.2,0.0,0.98,1.4,0.0,0.0",
            "0.1,1.2,-0.6,0.0,0.2,0.0,0.98,1.4,0.0,0.0,1",
        )) {
            val r = floatArrayOf(5f, 5f, 5f, 5f)
            assertTrue(ScreenReadout.parseSavedPose(legacy, FloatArray(10), BooleanArray(1), r))
            assertEquals(0.0f, r[3], 0f)
        }
        // A malformed or non-finite reference leaves the pose good, without it
        for (bad in listOf(
            "0.1,1.2,-0.6,0.0,0.2,0.0,0.98,1.4,0.0,0.0,1,x,1.6,0",
            "0.1,1.2,-0.6,0.0,0.2,0.0,0.98,1.4,0.0,0.0,1,NaN,1.6,0",
            "0.1,1.2,-0.6,0.0,0.2,0.0,0.98,1.4,0.0,0.0,1,0.1,1.6",
        )) {
            val r = FloatArray(4)
            val p = FloatArray(10)
            assertTrue(ScreenReadout.parseSavedPose(bad, p, BooleanArray(1), r))
            assertEquals(0.0f, r[3], 0f)
            assertEquals(1.2f, p[1], 1e-6f)
        }
        // A non-finite reference is not written at all
        val nanRef = floatArrayOf(Float.NaN, 1.6f, 0f)
        assertEquals(11, ScreenReadout.formatSavedPose(pose, 0, true, nanRef, 0).split(",").size)
        assertEquals(11, ScreenReadout.formatSavedPose(pose, 0, true, null, 0).split(",").size)
        assertEquals(ScreenReadout.formatSavedPose(pose, 0, true), ScreenReadout.formatSavedPose(pose, 0, true, null, 0))
    }

    @Test
    fun savedPoseCarriesItsNearScreenStateAndOlderPosesStillParse() {
        // The near-screen latch and the distance it reads, saved after the face reference
        // (fields 15-16) so a restored screen and Kotlin's first layout start in the state it
        // was left in; anything older or malformed parses without them
        val pose = floatArrayOf(0.1f, 1.2f, -1.15f, 0.0f, 0.2f, 0.0f, 0.98f, 1.4f, 0.0f, 0.0f)
        val ref = floatArrayOf(0.15f, 1.6f, -0.02f)
        for ((state, dist) in listOf(1.0f to 1.15f, 0.0f to 1.15f, 1.0f to 1.0499f, 0.0f to 3.7f)) {
            val near = floatArrayOf(7.0f, state, dist)
            val encoded = ScreenReadout.formatSavedPose(pose, 0, true, ref, 0, near, 1)
            assertEquals(16, encoded.split(",").size)
            val outPose = FloatArray(10)
            val outRef = FloatArray(4)
            val outNear = FloatArray(3)
            assertTrue(ScreenReadout.parseSavedPose(encoded, outPose, BooleanArray(1), outRef, outNear))
            for (i in 0 until 10) assertEquals(pose[i], outPose[i], 0f)
            assertEquals(1.0f, outRef[3], 0f)
            assertEquals(state, outNear[0], 0f)
            assertEquals(dist, outNear[1], 0f)
            assertEquals(1.0f, outNear[2], 0f)
            // The four-argument parse reads the same pose and reference
            val outRef4 = FloatArray(4)
            assertTrue(ScreenReadout.parseSavedPose(encoded, FloatArray(10), BooleanArray(1), outRef4))
            assertEquals(outRef.toList(), outRef4.toList())
            // As the palette reads it: the local key, else the streaming one
            val local = MapPrefsStore()
            local.asSharedPreferences().edit()
                .putString(PreferenceConfiguration.VR_LOCAL_SCREEN_POSE_PREF_STRING, encoded).apply()
            assertEquals(state >= 0.5f, com.limelight.local.PaletteStore.readSavedScreenNear(local))
            val stream = MapPrefsStore()
            stream.asSharedPreferences().edit()
                .putString(PreferenceConfiguration.VR_SCREEN_POSE_PREF_STRING, encoded).apply()
            assertEquals(state >= 0.5f, com.limelight.local.PaletteStore.readSavedScreenNear(stream))
        }
        // Not written without the face reference before it, or when not usable
        val near = floatArrayOf(1.0f, 1.15f)
        assertEquals(11, ScreenReadout.formatSavedPose(pose, 0, true, null, 0, near, 0).split(",").size)
        assertEquals(11, ScreenReadout.formatSavedPose(pose, 0, true, floatArrayOf(Float.NaN, 0f, 0f), 0, near, 0).split(",").size)
        for (bad in listOf(floatArrayOf(Float.NaN, 1.15f), floatArrayOf(1.0f, 0.0f), floatArrayOf(1.0f, Float.NaN),
                           floatArrayOf(1.0f, -1.0f), floatArrayOf(1.0f))) {
            assertEquals(14, ScreenReadout.formatSavedPose(pose, 0, true, ref, 0, bad, 0).split(",").size)
        }
        assertEquals(ScreenReadout.formatSavedPose(pose, 0, true, ref, 0),
                     ScreenReadout.formatSavedPose(pose, 0, true, ref, 0, null, 0))
        // Saved by an earlier build, or malformed: the pose and reference still parse, without it
        val base = "0.1,1.2,-1.15,0.0,0.2,0.0,0.98,1.4,0.0,0.0"
        for (old in listOf(base, "$base,1", "$base,1,0.15,1.6,-0.02", "$base,1,0.15,1.6,-0.02,1",
                           "$base,1,0.15,1.6,-0.02,2,1.15", "$base,1,0.15,1.6,-0.02,1,x",
                           "$base,1,0.15,1.6,-0.02,1,NaN", "$base,1,0.15,1.6,-0.02,1,0",
                           "$base,1,0.15,1.6,-0.02,1,-1.15", "$base,1,0.15,1.6,-0.02,x,1.15")) {
            val p = FloatArray(10)
            val n = floatArrayOf(5f, 5f, 5f)
            assertTrue(old, ScreenReadout.parseSavedPose(old, p, BooleanArray(1), FloatArray(4), n))
            assertEquals(old, 0.0f, n[2], 0f)
            assertEquals(1.2f, p[1], 0f)
            val store = MapPrefsStore()
            store.asSharedPreferences().edit()
                .putString(PreferenceConfiguration.VR_LOCAL_SCREEN_POSE_PREF_STRING, old).apply()
            assertNull(old, com.limelight.local.PaletteStore.readSavedScreenNear(store))
        }
        // The local key wins over the streaming one, as the local restore reads them
        val both = MapPrefsStore()
        both.asSharedPreferences().edit()
            .putString(PreferenceConfiguration.VR_LOCAL_SCREEN_POSE_PREF_STRING, "$base,1,0.15,1.6,-0.02,0,1.15")
            .putString(PreferenceConfiguration.VR_SCREEN_POSE_PREF_STRING, "$base,1,0.15,1.6,-0.02,1,1.15")
            .apply()
        assertEquals(false, com.limelight.local.PaletteStore.readSavedScreenNear(both))
        assertNull(com.limelight.local.PaletteStore.readSavedScreenNear(MapPrefsStore()))
    }

    @Test
    fun reviewRound2R1R4R8R9StreamIsolationSliderPitchAndLegibility() {
        // --- R1: PC streaming constants strictly match main (commit 5720107) ---
        assertEquals(2.0f, ScreenReadout.STREAM_DIST_MIN_M, 1e-6f)
        assertEquals(8.0f, ScreenReadout.STREAM_DIST_MAX_M, 1e-6f)
        assertEquals(30.0f, ScreenReadout.STREAM_FOV_MIN_DEG, 1e-6f)
        assertEquals(90.0f, ScreenReadout.STREAM_FOV_MAX_DEG, 1e-6f)
        assertEquals(8, ScreenReadout.STREAM_MIN_SIZE_DM)
        assertEquals(160, ScreenReadout.STREAM_MAX_SIZE_DM)
        assertEquals(20, ScreenReadout.STREAM_MIN_DIST_DM)
        assertEquals(80, ScreenReadout.STREAM_MAX_DIST_DM)

        // Separate local keys: saving a local 1.2 m / 110 deg pose NEVER contaminates PC streaming prefs
        val store = MapPrefsStore()
        StreamSettingsMapper.setScreenDistanceMeters(store, 4.0f)
        StreamSettingsMapper.setScreenFovDeg(store, 62.0f)
        val streamBefore = StreamSettingsMapper.read(store, HeadsetProfile.STANDARD)
        assertEquals(40, streamBefore.actualScreenDistanceDm)
        assertEquals(62.0f, streamBefore.screenFovDeg, 0.5f)

        // Write local far/wide pose into local keys via PreferenceConfiguration
        store.putInt(PreferenceConfiguration.VR_LOCAL_DISTANCE_PREF_STRING, 12)
        store.putInt(
            PreferenceConfiguration.VR_LOCAL_SCREEN_SIZE_PREF_STRING,
            kotlin.math.round(ScreenReadout.flatWidthMeters(110.0f, 1.2f) * 10.0f).toInt(),
        )
        val cfg = PreferenceConfiguration.readPreferences(store, HeadsetProfile.STANDARD)
        assertEquals(40, cfg.vrDistance)
        assertEquals(12, cfg.vrLocalDistance)
        val streamAfter = StreamSettingsMapper.read(store, HeadsetProfile.STANDARD)
        assertEquals(40, streamAfter.actualScreenDistanceDm)
        assertEquals(62.0f, streamAfter.screenFovDeg, 0.5f)

        // T9: Changing size or distance in 2D Settings (StreamSettingsMapper) MUST also update local
        // playback keys so 2D Settings continues to control global defaults for local playback too!
        StreamSettingsMapper.setScreenFovDeg(store, 80.0f)
        val localAfterSize = com.limelight.local.PaletteStore.readGlobal(store)
        assertEquals("T9: 2D Settings size updates local playback FOV", 80.0f, localAfterSize.screenFovDeg, 1.5f)
        assertEquals("T9: 2D Settings size updates streaming FOV too", 80.0f, StreamSettingsMapper.read(store, HeadsetProfile.STANDARD).screenFovDeg, 1.5f)

        StreamSettingsMapper.setScreenDistanceMeters(store, 5.0f)
        val localAfterDist = com.limelight.local.PaletteStore.readGlobal(store)
        assertEquals("T9: 2D Settings distance updates local playback distance", 5.0f, localAfterDist.screenDistM, 0.05f)
        assertEquals("T9: 2D Settings distance keeps local FOV constant", 80.0f, localAfterDist.screenFovDeg, 1.5f)
        assertEquals(50, PreferenceConfiguration.readPreferences(store, HeadsetProfile.STANDARD).vrLocalDistance)
        assertEquals(50, PreferenceConfiguration.readPreferences(store, HeadsetProfile.STANDARD).vrDistance)

        // Saving wide local VR dimensions via PaletteStore still leaves PC streaming keys untouched!
        com.limelight.local.PaletteStore.saveGlobal(
            store,
            localAfterDist.copy(screenFovDeg = 105.0f, screenDistM = 1.4f),
        )
        val streamStillClean = StreamSettingsMapper.read(store, HeadsetProfile.STANDARD)
        assertEquals(50, streamStillClean.actualScreenDistanceDm)
        assertEquals(80.0f, streamStillClean.screenFovDeg, 1.5f)
        assertEquals(14, PreferenceConfiguration.readPreferences(store, HeadsetProfile.STANDARD).vrLocalDistance)

        // Even if legacy/dirty streaming prefs contain 1.2 m / 110 deg, streaming clamps into 2..8 m & 30..90 deg
        val dirtyStream = MapPrefsStore()
        dirtyStream.putInt(PreferenceConfiguration.VR_DISTANCE_PREF_STRING, 12)
        dirtyStream.putInt(PreferenceConfiguration.VR_SCREEN_SIZE_PREF_STRING, 343) // 34.3 m
        val clampedSnap = StreamSettingsMapper.read(dirtyStream, HeadsetProfile.STANDARD)
        assertEquals(20, clampedSnap.actualScreenDistanceDm) // 2.0 m
        assertEquals(90.0f, clampedSnap.screenFovDeg, 0.5f)
        val clampedDims = PreferenceConfiguration.clampStreamingScreenDimensions(12, 343)
        assertEquals(20, clampedDims[0])
        assertTrue(clampedDims[1] <= ScreenReadout.STREAM_MAX_SIZE_DM)
        assertEquals(90.0f, ScreenReadout.fovDegFromFlatWidth(clampedDims[1] / 10.0f, clampedDims[0] / 10.0f), 1.0f)

        // StreamSettingsMapper setters strictly obey PC streaming 2..8 m / 30..90 deg limits
        StreamSettingsMapper.setScreenDistanceMeters(store, 12.0f)
        assertEquals(80, StreamSettingsMapper.read(store, HeadsetProfile.STANDARD).actualScreenDistanceDm)
        StreamSettingsMapper.setScreenDistanceMeters(store, 1.2f)
        assertEquals(20, StreamSettingsMapper.read(store, HeadsetProfile.STANDARD).actualScreenDistanceDm)
        StreamSettingsMapper.setScreenFovDeg(store, 110.0f)
        assertEquals(90.0f, StreamSettingsMapper.read(store, HeadsetProfile.STANDARD).screenFovDeg, 1.0f)
        StreamSettingsMapper.setScreenFovDeg(store, 12.0f)
        assertEquals(30.0f, StreamSettingsMapper.read(store, HeadsetProfile.STANDARD).screenFovDeg, 1.0f)

        // --- R4: Size slider relative drag starts from real FOV with zero jump ---
        assertEquals(18.0f, ScreenReadout.sizeSliderTargetFov(18.0f, 0.5f, 0.5f), 1e-4f)
        assertEquals(18.0f, ScreenReadout.sizeSliderTargetFov(18.0f, 0.5f, 0.3f), 1e-4f)
        assertEquals(30.0f, ScreenReadout.sizeSliderTargetFov(18.0f, 0.5f, 0.7f), 1e-3f)
        assertEquals(105.0f, ScreenReadout.sizeSliderTargetFov(105.0f, 0.5f, 0.5f), 1e-4f)
        assertEquals(105.0f, ScreenReadout.sizeSliderTargetFov(105.0f, 0.5f, 0.8f), 1e-4f)
        assertEquals(87.0f, ScreenReadout.sizeSliderTargetFov(105.0f, 0.5f, 0.2f), 1e-3f)
        assertEquals(60.0f, ScreenReadout.sizeSliderTargetFov(50.0f, 0.5f, 0.5f), 1e-4f)

        // --- R8: Saved pose serialization carries explicit hasExplicitPitch flag ---
        val zeroPitchPose = floatArrayOf(0.0f, 1.0f, -3.0f, 0.0f, 0.0f, 0.0f, 1.0f, 2.8f, 0.0f, 0.0f)
        val encoded = ScreenReadout.formatSavedPose(zeroPitchPose, 0, true)
        val outPoseNew = FloatArray(10)
        val outPitchNew = BooleanArray(1)
        assertTrue(ScreenReadout.parseSavedPose(encoded, outPoseNew, outPitchNew))
        assertTrue(outPitchNew[0])
        assertEquals(1.0f, outPoseNew[1], 1e-5f)
        assertEquals(0.0f, outPoseNew[3], 1e-5f)

        val legacy10 = "0.0,1.0,-3.0,0.0,0.0,0.0,1.0,2.8,0.0,0.0"
        val outPoseLegacy = FloatArray(10)
        val outPitchLegacy = BooleanArray(1)
        assertTrue(ScreenReadout.parseSavedPose(legacy10, outPoseLegacy, outPitchLegacy))
        assertFalse(outPitchLegacy[0])
        assertEquals(1.0f, outPoseLegacy[1], 1e-5f)

        // --- R9: Transport bar (>= 2.2 deg) & subtitle (>= 0.6x) legibility floor beyond ~6 m ---
        val wPhys = ScreenReadout.flatWidthMeters(50.0f, 3.0f)
        val barBaseWFrac = 1.0f - 2.0f * XrShared.TRANSPORT_MARGIN_FRAC
        val barAspectInv = XrShared.TRANSPORT_HEIGHT.toFloat() / XrShared.TRANSPORT_WIDTH.toFloat()
        assertEquals(1.0f, ScreenReadout.transportScaleForDistance(wPhys, 3.0f), 1e-5f)
        assertEquals(1.0f, ScreenReadout.transportScaleForDistance(wPhys, 5.0f), 1e-5f)
        for (d in floatArrayOf(6.0f, 8.0f, 12.0f)) {
            val sc = ScreenReadout.transportScaleForDistance(wPhys, d)
            assertTrue("Expected physical growth at ${d}m", sc > 1.01f)
            val barH = wPhys * barBaseWFrac * sc * barAspectInv
            val angH = Math.toDegrees(2.0 * kotlin.math.atan((barH / (2.0f * d)).toDouble())).toFloat()
            assertEquals(ScreenReadout.TRANSPORT_MIN_ANGULAR_H_DEG, angH, 0.02f)

            val curFov = ScreenReadout.fovDegFromFlatWidth(wPhys, d)
            for (chosenDeg in floatArrayOf(1.15f, 1.4f, 1.7f)) {
                val effSubDeg = ScreenReadout.subtitleEffectiveAngularDeg(chosenDeg, curFov, d)
                assertTrue(
                    "Subtitle at ${d}m for chosen=${chosenDeg}deg must be >= 0.6x (got $effSubDeg)",
                    effSubDeg >= chosenDeg * ScreenReadout.SUBTITLE_MIN_ANGULAR_FRAC - 1e-3f,
                )
            }
        }
    }

    @Test
    fun passthroughWindowCatchUpAndPickerRebuildBackoffL3L4() {
        // L3: Native echo is gated until appliedSeq >= sentSeq so unapplied toggles
        // are never adopted or persisted from stale native state.
        assertTrue(XrRenderer.isPtWinNativeCaughtUp(0, 0))
        assertTrue(XrRenderer.isPtWinNativeCaughtUp(5, 5))
        assertTrue(XrRenderer.isPtWinNativeCaughtUp(6, 5))
        assertFalse(XrRenderer.isPtWinNativeCaughtUp(4, 5))

        // L4: Picker rebuild schedules when state differs and not drawing/failed.
        assertTrue(
            XrRenderer.shouldSchedulePickerGridRebuild(
                /* drawing = */ false, /* wantOn = */ true, /* wantEditing = */ false,
                /* drawnOn = */ false, /* drawnEditing = */ false,
                /* failed = */ false, /* failedOn = */ false, /* failedEditing = */ false,
            ),
        )
        // Never schedules while already drawing or already matching drawn state.
        assertFalse(
            XrRenderer.shouldSchedulePickerGridRebuild(
                /* drawing = */ true, /* wantOn = */ true, /* wantEditing = */ false,
                /* drawnOn = */ false, /* drawnEditing = */ false,
                /* failed = */ false, /* failedOn = */ false, /* failedEditing = */ false,
            ),
        )
        assertFalse(
            XrRenderer.shouldSchedulePickerGridRebuild(
                /* drawing = */ false, /* wantOn = */ true, /* wantEditing = */ false,
                /* drawnOn = */ true, /* drawnEditing = */ false,
                /* failed = */ false, /* failedOn = */ false, /* failedEditing = */ false,
            ),
        )
        // Backs off when (wantOn, wantEditing) matches the previously failed state!
        assertFalse(
            XrRenderer.shouldSchedulePickerGridRebuild(
                /* drawing = */ false, /* wantOn = */ true, /* wantEditing = */ false,
                /* drawnOn = */ false, /* drawnEditing = */ false,
                /* failed = */ true, /* failedOn = */ true, /* failedEditing = */ false,
            ),
        )
        // Retries cleanly once target state changes to a different (on, editing) pair!
        assertTrue(
            XrRenderer.shouldSchedulePickerGridRebuild(
                /* drawing = */ false, /* wantOn = */ true, /* wantEditing = */ true,
                /* drawnOn = */ false, /* drawnEditing = */ false,
                /* failed = */ true, /* failedOn = */ true, /* failedEditing = */ false,
            ),
        )
    }
}
