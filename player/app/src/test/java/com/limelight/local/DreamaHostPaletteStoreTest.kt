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
}
