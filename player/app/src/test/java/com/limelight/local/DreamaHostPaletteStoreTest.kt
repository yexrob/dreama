package com.limelight.local

import com.limelight.binding.video.XrShared
import com.limelight.local.stream.DepthStrength
import com.limelight.local.stream.MapPrefsStore
import com.limelight.local.stream.VrEnvironmentPreset
import com.limelight.preferences.PreferenceConfiguration
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class DreamaHostPaletteStoreTest {

    @Test
    fun freshInstallDefaultsToCinemaRoomNotPassthrough() {
        val store = MapPrefsStore()
        // Even if Moonlight / global prefs previously selected passthrough, Dreama Host defaults to cinema room.
        store.putInt(PreferenceConfiguration.VR_ENVIRONMENT_ID_PREF_STRING, PreferenceConfiguration.VR_ENV_PASSTHROUGH)
        store.putBoolean(PreferenceConfiguration.VR_PASSTHROUGH_PREF_STRING, true)

        val state = DreamaHostPaletteStore.read(store)
        assertEquals(PaletteEnvironment.THEATER, state.environment)
        assertEquals(PreferenceConfiguration.VR_ENV_HOME_THEATER, state.roomEnvId)
        assertEquals(XrShared.ENV_CELL_HOME_THEATER, state.envCell())
        assertFalse(state.passthroughDim)
        assertEquals(50f, state.screenFovDeg, 0.01f)
        assertEquals(3.0f, state.screenDistM, 0.01f)
        assertEquals(0, state.screenCurvaturePct)
        assertFalse(state.screenGiant)
    }

    @Test
    fun environmentAndRoomChoicesPersistForDreamaHostWithoutClobberingGlobalEnv() {
        val store = MapPrefsStore()
        store.putInt(PreferenceConfiguration.VR_ENVIRONMENT_ID_PREF_STRING, PreferenceConfiguration.VR_ENV_VOID)
        store.putBoolean(PreferenceConfiguration.VR_PASSTHROUGH_PREF_STRING, false)

        // Switch Dreama Host to passthrough dim
        val dimState = DreamaHostPaletteStore.read(store).copy(environment = PaletteEnvironment.DIM)
        DreamaHostPaletteStore.save(store, dimState)

        val reloadedDim = DreamaHostPaletteStore.read(store)
        assertEquals(PaletteEnvironment.DIM, reloadedDim.environment)
        assertEquals(XrShared.ENV_CELL_PASSTHROUGH, reloadedDim.envCell())
        assertTrue(reloadedDim.passthroughDim)
        // Global/Moonlight environment preference must be untouched
        assertEquals(
            PreferenceConfiguration.VR_ENV_VOID,
            store.getInt(PreferenceConfiguration.VR_ENVIRONMENT_ID_PREF_STRING, -1),
        )

        // Switch Dreama Host to Grand Cinema room
        val grandState = reloadedDim.copy(
            environment = PaletteEnvironment.THEATER,
            roomEnvId = PreferenceConfiguration.VR_ENV_GRAND_CINEMA,
        )
        DreamaHostPaletteStore.save(store, grandState)

        val reloadedGrand = DreamaHostPaletteStore.read(store)
        assertEquals(PaletteEnvironment.THEATER, reloadedGrand.environment)
        assertEquals(PreferenceConfiguration.VR_ENV_GRAND_CINEMA, reloadedGrand.roomEnvId)
        assertEquals(XrShared.ENV_CELL_GRAND_CINEMA, reloadedGrand.envCell())
        assertFalse(reloadedGrand.passthroughDim)
    }

    @Test
    fun screenDimensionsStayIsolatedFromLocalFilmsAndMoonlight() {
        val store = MapPrefsStore()
        // Seed different local-film and Moonlight screen & picture settings
        store.putInt(PreferenceConfiguration.VR_LOCAL_DISTANCE_CM_PREF_STRING, 450)
        store.putInt(PreferenceConfiguration.VR_LOCAL_SCREEN_SIZE_CM_PREF_STRING, 600)
        store.putInt(PreferenceConfiguration.VR_DISTANCE_PREF_STRING, 25)
        store.putInt(PreferenceConfiguration.VR_SCREEN_SIZE_PREF_STRING, 20)
        store.putInt(PreferenceConfiguration.VR_CURVATURE_PREF_STRING, 40)
        store.putInt(PreferenceConfiguration.VR_PICTURE_BRIGHTNESS_PREF_STRING, -20)
        store.putInt(PreferenceConfiguration.VR_PICTURE_CONTRAST_PREF_STRING, 80)
        store.putInt(PreferenceConfiguration.VR_PICTURE_GAMMA_PREF_STRING, 130)
        store.putInt(PreferenceConfiguration.VR_PICTURE_SATURATION_PREF_STRING, 70)

        // Dreama Host reads its own desktop & neutral picture defaults (never inherits film/Moonlight grade)
        val initial = DreamaHostPaletteStore.read(store)
        assertEquals(50f, initial.screenFovDeg, 0.01f)
        assertEquals(3.0f, initial.screenDistM, 0.01f)
        assertEquals(0, initial.screenCurvaturePct)
        assertEquals(XrShared.PICTURE_BRIGHTNESS_DEFAULT, initial.pictureBrightness)
        assertEquals(XrShared.PICTURE_CONTRAST_DEFAULT, initial.pictureContrast)
        assertEquals(XrShared.PICTURE_GAMMA_DEFAULT, initial.pictureGamma)
        assertEquals(XrShared.PICTURE_SATURATION_DEFAULT, initial.pictureSaturation)

        // Save Dreama Host custom desktop screen size, distance, curvature, 3D & picture adjustments
        val updated = initial.copy(
            screenFovDeg = 68f,
            screenDistM = 2.4f,
            screenCurvaturePct = 25,
            depthStrength = DepthStrength.SOFT,
            depthLayer = DepthLayerLevel.SHALLOW,
            convergencePct = 42,
            pictureBrightness = 12,
            pictureContrast = 115,
            pictureGamma = 95,
            pictureSaturation = 120,
        )
        DreamaHostPaletteStore.save(store, updated)

        val reloaded = DreamaHostPaletteStore.read(store)
        assertEquals(68f, reloaded.screenFovDeg, 0.05f)
        assertEquals(2.4f, reloaded.screenDistM, 0.01f)
        assertEquals(25, reloaded.screenCurvaturePct)
        assertEquals(DepthStrength.SOFT, reloaded.depthStrength)
        assertEquals(DepthLayerLevel.SHALLOW, reloaded.depthLayer)
        assertEquals(42, reloaded.convergencePct)
        assertEquals(12, reloaded.pictureBrightness)
        assertEquals(115, reloaded.pictureContrast)
        assertEquals(95, reloaded.pictureGamma)
        assertEquals(120, reloaded.pictureSaturation)

        // Local-film and Moonlight screen & picture keys must be completely untouched
        assertEquals(450, store.getInt(PreferenceConfiguration.VR_LOCAL_DISTANCE_CM_PREF_STRING, -1))
        assertEquals(600, store.getInt(PreferenceConfiguration.VR_LOCAL_SCREEN_SIZE_CM_PREF_STRING, -1))
        assertEquals(25, store.getInt(PreferenceConfiguration.VR_DISTANCE_PREF_STRING, -1))
        assertEquals(20, store.getInt(PreferenceConfiguration.VR_SCREEN_SIZE_PREF_STRING, -1))
        assertEquals(40, store.getInt(PreferenceConfiguration.VR_CURVATURE_PREF_STRING, -1))
        assertEquals(-20, store.getInt(PreferenceConfiguration.VR_PICTURE_BRIGHTNESS_PREF_STRING, 0))
        assertEquals(80, store.getInt(PreferenceConfiguration.VR_PICTURE_CONTRAST_PREF_STRING, 0))
        assertEquals(130, store.getInt(PreferenceConfiguration.VR_PICTURE_GAMMA_PREF_STRING, 0))
        assertEquals(70, store.getInt(PreferenceConfiguration.VR_PICTURE_SATURATION_PREF_STRING, 0))

        // Dreama Host per-kind picture keys ARE updated
        assertEquals(12, store.getInt(DreamaHostPaletteStore.KEY_PICTURE_BRIGHTNESS, 0))
        assertEquals(115, store.getInt(DreamaHostPaletteStore.KEY_PICTURE_CONTRAST, 0))
        assertEquals(95, store.getInt(DreamaHostPaletteStore.KEY_PICTURE_GAMMA, 0))
        assertEquals(120, store.getInt(DreamaHostPaletteStore.KEY_PICTURE_SATURATION, 0))
    }

    @Test
    fun externalScreenDimensionsSaveUpdatesOnlyDreamaHostKeys() {
        val store = MapPrefsStore()
        DreamaHostPaletteStore.saveScreenDimensions(store, 74f, 4.2f, 6.2f)
        val state = DreamaHostPaletteStore.read(store)
        assertEquals(74f, state.screenFovDeg, 0.1f)
        assertEquals(4.2f, state.screenDistM, 0.01f)
        assertFalse(store.contains(PreferenceConfiguration.VR_LOCAL_DISTANCE_CM_PREF_STRING))
        assertFalse(store.contains(PreferenceConfiguration.VR_DISTANCE_PREF_STRING))
    }

    @Test
    fun multiScreenCountAndExtraFpsPersistIsolatedFromLocalAndMoonlight() {
        val store = MapPrefsStore()
        val initial = DreamaHostPaletteStore.read(store)
        assertEquals(1, initial.multiScreenCount)
        assertEquals(30, initial.extraScreenFps)

        DreamaHostPaletteStore.save(
            store,
            initial.copy(multiScreenCount = 5, extraScreenFps = 60),
        )
        val reloaded = DreamaHostPaletteStore.read(store)
        assertEquals(5, reloaded.multiScreenCount)
        assertEquals(60, reloaded.extraScreenFps)
        assertEquals(5, store.getInt(DreamaHostPaletteStore.KEY_MULTI_SCREEN_COUNT, -1))
        assertEquals(60, store.getInt(DreamaHostPaletteStore.KEY_EXTRA_SCREEN_FPS, -1))

        // Invalid / out-of-range values sanitize cleanly
        store.putInt(DreamaHostPaletteStore.KEY_MULTI_SCREEN_COUNT, 0)
        store.putInt(DreamaHostPaletteStore.KEY_EXTRA_SCREEN_FPS, 45)
        val sanitized = DreamaHostPaletteStore.read(store)
        assertEquals(1, sanitized.multiScreenCount)
        assertEquals(30, sanitized.extraScreenFps)

        // Never touches local-film or Moonlight keys
        assertFalse(store.contains(PreferenceConfiguration.VR_LOCAL_DISTANCE_CM_PREF_STRING))
        assertFalse(store.contains(PreferenceConfiguration.VR_DISTANCE_PREF_STRING))
    }

    @Test
    fun effectiveMaxTotalScreensRespectsMinOfMacAndHeadsetLimits() {
        assertEquals(1, DreamaHostPaletteStore.effectiveMaxTotalScreens(false, 255, 15))
        assertEquals(1, DreamaHostPaletteStore.effectiveMaxTotalScreens(true, 0, 15))
        assertEquals(1, DreamaHostPaletteStore.effectiveMaxTotalScreens(true, 10, 0))
        assertEquals(5, DreamaHostPaletteStore.effectiveMaxTotalScreens(true, 4, 15))
        assertEquals(16, DreamaHostPaletteStore.effectiveMaxTotalScreens(true, 255, 15))
        assertEquals(9, DreamaHostPaletteStore.effectiveMaxTotalScreens(true, 12, 8))
    }

    @Test
    fun extraScreenPlacementsPersistRoundTripAndSurviveCountShrinkAndGrow() {
        val store = MapPrefsStore()
        val pose1 = floatArrayOf(1.6f, 0.2f, -2.5f, 0f, -0.25881904f, 0f, 0.9659258f, 2.2f, 0f, 0f)
        val pose2 = floatArrayOf(-1.8f, 0.5f, -2.9f, 0f, 0.25881904f, 0f, 0.9659258f, 2.5f, 3.1f, 0.4f)
        val pose3 = floatArrayOf(0.0f, 1.3f, -3.2f, 0.1f, 0f, 0f, 0.9949874f, 2.8f, 0f, 0f)
        val faceRef2 = floatArrayOf(0.05f, 0.12f, -0.04f)

        val pl1 = ExtraScreenPlacement(
            screenIndex = 1,
            pose = pose1,
            hasExplicitPitch = false,
            faceRef = floatArrayOf(0f, 0f, 0f),
            nominalWidthM = 2.2f,
        )
        val pl2 = ExtraScreenPlacement(
            screenIndex = 2,
            pose = pose2,
            hasExplicitPitch = true,
            faceRef = faceRef2,
            nominalWidthM = 2.65f,
        )
        val pl3 = ExtraScreenPlacement(
            screenIndex = 3,
            pose = pose3,
            hasExplicitPitch = false,
            faceRef = null,
            nominalWidthM = 2.8f,
        )

        val initial = DreamaHostPaletteStore.read(store)
        DreamaHostPaletteStore.save(store, initial.copy(multiScreenCount = 4))
        DreamaHostPaletteStore.saveExtraScreenPlacements(
            store,
            mapOf(1 to pl1, 2 to pl2, 3 to pl3),
            currentScreenCount = 4,
        )

        val reloaded = DreamaHostPaletteStore.read(store)
        assertEquals(4, reloaded.multiScreenCount)
        assertEquals(setOf(1, 2, 3), reloaded.extraScreenPlacements.keys)
        assertEquals(1.6f, reloaded.extraScreenPlacements[1]!!.pose[0], 1e-4f)
        assertEquals(2.2f, reloaded.extraScreenPlacements[1]!!.pose[7], 1e-4f)
        assertEquals(2.2f, reloaded.extraScreenPlacements[1]!!.nominalWidthM, 1e-3f)
        assertTrue(reloaded.extraScreenPlacements[2]!!.hasExplicitPitch)
        assertEquals(0.12f, reloaded.extraScreenPlacements[2]!!.faceRef!![1], 1e-4f)
        assertEquals(2.65f, reloaded.extraScreenPlacements[2]!!.nominalWidthM, 1e-3f)
        assertEquals(1.3f, reloaded.extraScreenPlacements[3]!!.pose[1], 1e-4f)

        // Shrink count from 4 -> 2 (screens 2 and 3 are gone); their placements MUST be kept!
        DreamaHostPaletteStore.save(
            store,
            reloaded.copy(multiScreenCount = 2, extraScreenPlacements = emptyMap()),
        )
        val shrunk = DreamaHostPaletteStore.read(store)
        assertEquals(2, shrunk.multiScreenCount)
        assertEquals(setOf(1, 2, 3), shrunk.extraScreenPlacements.keys)

        // Update screen 1 while count is 2 -> screens 2 and 3 (>= 2) still preserved!
        val movedPose1 = pose1.copyOf().also { it[0] = 2.1f; it[2] = -2.0f }
        DreamaHostPaletteStore.saveExtraScreenPlacements(
            store,
            mapOf(1 to pl1.copy(pose = movedPose1)),
            currentScreenCount = 2,
        )
        // Grow count back to 4 -> screen 1 has new pose, screens 2 and 3 restore previous poses!
        DreamaHostPaletteStore.save(store, shrunk.copy(multiScreenCount = 4))
        val regrown = DreamaHostPaletteStore.read(store)
        assertEquals(4, regrown.multiScreenCount)
        assertEquals(setOf(1, 2, 3), regrown.extraScreenPlacements.keys)
        assertEquals(2.1f, regrown.extraScreenPlacements[1]!!.pose[0], 1e-4f)
        assertEquals(-1.8f, regrown.extraScreenPlacements[2]!!.pose[0], 1e-4f)
        assertEquals(1.3f, regrown.extraScreenPlacements[3]!!.pose[1], 1e-4f)

        // Clear all placements (「重新排列」) leaves multiScreenCount & other prefs intact
        DreamaHostPaletteStore.clearExtraScreenPlacements(store)
        val afterClear = DreamaHostPaletteStore.read(store)
        assertEquals(4, afterClear.multiScreenCount)
        assertTrue(afterClear.extraScreenPlacements.isEmpty())
        assertFalse(store.contains(PreferenceConfiguration.VR_SCREEN_POSE_PREF_STRING))
        assertFalse(store.contains(PreferenceConfiguration.VR_LOCAL_SCREEN_POSE_PREF_STRING))
    }

    @Test
    fun undoExtraScreenPlacementRemovesStoredEntryWhilePreservingShrunkHiddenScreens() {
        val store = MapPrefsStore()
        val pose1 = floatArrayOf(1.6f, 0.2f, -2.5f, 0f, 0f, 0f, 1f, 2.2f, 0f, 0f)
        val pose2 = floatArrayOf(-1.8f, 0.4f, -2.7f, 0f, 0f, 0f, 1f, 2.5f, 0f, 0f)
        val pose3 = floatArrayOf(0.0f, 1.3f, -2.9f, 0f, 0f, 0f, 1f, 2.8f, 0f, 0f)
        val pl1 = ExtraScreenPlacement(1, pose1, false, null, 2.2f)
        val pl2 = ExtraScreenPlacement(2, pose2, true, floatArrayOf(0f, 0.1f, 0f), 2.5f)
        val pl3 = ExtraScreenPlacement(3, pose3, false, null, 2.8f)

        // Place screen 1 in a 2-screen session, then undo it (empty native placed set, count=2)
        DreamaHostPaletteStore.save(store, DreamaHostPaletteStore.read(store).copy(multiScreenCount = 2))
        DreamaHostPaletteStore.saveExtraScreenPlacements(store, mapOf(1 to pl1), currentScreenCount = 2)
        assertEquals(setOf(1), DreamaHostPaletteStore.read(store).extraScreenPlacements.keys)

        DreamaHostPaletteStore.saveExtraScreenPlacements(store, emptyMap(), currentScreenCount = 2)
        val afterUndo = DreamaHostPaletteStore.read(store)
        assertTrue("undone screen must return to auto on reload", afterUndo.extraScreenPlacements.isEmpty())

        // Place screens 1, 2, 3 (count=4), shrink to count=2, then undo screen 1:
        // screen 1 (< 2) MUST be removed, while hidden screens 2 and 3 (>= 2) MUST stay preserved.
        DreamaHostPaletteStore.save(store, afterUndo.copy(multiScreenCount = 4))
        DreamaHostPaletteStore.saveExtraScreenPlacements(
            store,
            mapOf(1 to pl1, 2 to pl2, 3 to pl3),
            currentScreenCount = 4,
        )
        DreamaHostPaletteStore.save(store, DreamaHostPaletteStore.read(store).copy(multiScreenCount = 2))
        DreamaHostPaletteStore.saveExtraScreenPlacements(
            store,
            emptyMap(),
            currentScreenCount = 2,
        )
        val shrunkAfterUndo = DreamaHostPaletteStore.read(store)
        assertFalse("active screen 1 must be unplaced after undo", shrunkAfterUndo.extraScreenPlacements.containsKey(1))
        assertEquals("hidden screens >= 2 must be preserved across shrink", setOf(2, 3), shrunkAfterUndo.extraScreenPlacements.keys)

        // Grow back to 4 -> screens 2 and 3 restore; screen 1 stays auto.
        DreamaHostPaletteStore.save(store, shrunkAfterUndo.copy(multiScreenCount = 4))
        val regrown = DreamaHostPaletteStore.read(store)
        assertEquals(setOf(2, 3), regrown.extraScreenPlacements.keys)
        assertEquals(-1.8f, regrown.extraScreenPlacements[2]!!.pose[0], 1e-4f)
        assertEquals(1.3f, regrown.extraScreenPlacements[3]!!.pose[1], 1e-4f)

        // Undo screen 2 while count=4 -> only screen 3 remains.
        DreamaHostPaletteStore.saveExtraScreenPlacements(
            store,
            mapOf(3 to pl3),
            currentScreenCount = 4,
        )
        val afterSingleUndo = DreamaHostPaletteStore.read(store)
        assertEquals(setOf(3), afterSingleUndo.extraScreenPlacements.keys)
    }

    @Test
    fun parseNativeExtraScreenPlacementsHandlesValidAndMalformedEntries() {
        val raw = FloatArray(XrShared.EXTRA_POSE_FLOATS * 3)
        // Entry 0: valid screenIndex 2
        val b0 = 0
        raw[b0 + 0] = 2f
        raw[b0 + 1] = 1f // hasExplicitPitch
        raw[b0 + 2] = -1.4f; raw[b0 + 3] = 0.3f; raw[b0 + 4] = -2.8f
        raw[b0 + 5] = 0f; raw[b0 + 6] = 0f; raw[b0 + 7] = 0f; raw[b0 + 8] = 1f
        raw[b0 + 9] = 2.4f; raw[b0 + 10] = 0f; raw[b0 + 11] = 0f
        raw[b0 + 12] = 0.1f; raw[b0 + 13] = 0.2f; raw[b0 + 14] = -0.3f
        raw[b0 + 15] = 2.45f
        // Entry 1: invalid screenIndex 0 (primary must be ignored)
        val b1 = XrShared.EXTRA_POSE_FLOATS
        raw[b1 + 0] = 0f
        raw[b1 + 9] = 2.0f
        // Entry 2: NaN width (must be rejected)
        val b2 = XrShared.EXTRA_POSE_FLOATS * 2
        raw[b2 + 0] = 3f
        raw[b2 + 9] = Float.NaN

        val parsed = DreamaHostPaletteStore.parseNativeExtraScreenPlacements(raw, 3)
        assertEquals(setOf(2), parsed.keys)
        val e = parsed[2]!!
        assertTrue(e.hasExplicitPitch)
        assertEquals(-1.4f, e.pose[0], 1e-5f)
        assertEquals(2.4f, e.pose[7], 1e-5f)
        assertEquals(0.2f, e.faceRef!![1], 1e-5f)
        assertEquals(2.45f, e.nominalWidthM, 1e-5f)
    }
}
