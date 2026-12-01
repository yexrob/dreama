package com.limelight.local

import android.content.SharedPreferences
import com.limelight.binding.video.XrShared
import com.limelight.local.stream.MapPrefsStore
import com.limelight.local.stream.PrefsStore
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.concurrent.Callable
import java.util.concurrent.CyclicBarrier
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import kotlin.math.PI

/**
 * Pure JVM tests for per-session-kind persistence of [PassthroughWindowConfig]
 * (local playback vs Dreama Host vs Moonlight), reference frame storage, and sanitization.
 */
class PassthroughWindowStoreTest {

    @Test
    fun freshStoreDefaultsToDisabledWithNoRegionForEverySessionKind() {
        val store = MapPrefsStore()
        for (kind in intArrayOf(
            XrShared.SESSION_KIND_LOCAL_FILE,
            XrShared.SESSION_KIND_DREAMA_HOST,
            XrShared.SESSION_KIND_MOONLIGHT,
        )) {
            val cfg = PassthroughWindowStore.read(store, kind)
            assertFalse(cfg.enabled)
            assertFalse(cfg.hasRegion)
            assertEquals(PassthroughWindowConfig.DEFAULT_WIDTH_M, cfg.width, 1e-4f)
            assertEquals(PassthroughWindowConfig.DEFAULT_DEPTH_M, cfg.depth, 1e-4f)
            assertEquals(0.30f, PassthroughWindowConfig.DEFAULT_BOX_HEIGHT_M, 1e-5f)
            assertEquals(PassthroughWindowConfig.DEFAULT_BOX_HEIGHT_M, cfg.boxHeight, 1e-4f)
            assertEquals(PassthroughWindowConfig.FRAME_LOCAL, cfg.referenceFrame)
        }
    }

    @Test
    fun sessionKindsAreStrictlyIsolatedFromEachOther() {
        val store = MapPrefsStore()

        val localCfg = PassthroughWindowConfig(
            enabled = true,
            hasRegion = true,
            centerX = 0.12f,
            centerY = -0.34f,
            centerZ = -0.48f,
            width = 0.64f,
            depth = 0.32f,
            yawRad = 0.25f,
            referenceFrame = PassthroughWindowConfig.FRAME_LOCAL,
        )
        val hostCfg = PassthroughWindowConfig(
            enabled = true,
            hasRegion = true,
            centerX = -0.22f,
            centerY = -0.41f,
            centerZ = -0.55f,
            width = 0.78f,
            depth = 0.36f,
            yawRad = -0.82f,
            referenceFrame = PassthroughWindowConfig.FRAME_STAGE,
        )
        val moonlightCfg = PassthroughWindowConfig(
            enabled = false,
            hasRegion = true,
            centerX = 0.45f,
            centerY = -0.29f,
            centerZ = -0.62f,
            width = 0.52f,
            depth = 0.26f,
            yawRad = 1.45f,
            referenceFrame = PassthroughWindowConfig.FRAME_LOCAL,
        )

        // Persist via each session's store facade
        PaletteStore.savePassthroughWindow(store, localCfg)
        DreamaHostPaletteStore.savePassthroughWindow(store, hostCfg)
        PassthroughWindowStore.save(store, XrShared.SESSION_KIND_MOONLIGHT, moonlightCfg)

        // All three prefixes are distinct
        val pLocal = PassthroughWindowStore.keyPrefixForSessionKind(XrShared.SESSION_KIND_LOCAL_FILE)
        val pHost = PassthroughWindowStore.keyPrefixForSessionKind(XrShared.SESSION_KIND_DREAMA_HOST)
        val pMoon = PassthroughWindowStore.keyPrefixForSessionKind(XrShared.SESSION_KIND_MOONLIGHT)
        assertNotEquals(pLocal, pHost)
        assertNotEquals(pLocal, pMoon)
        assertNotEquals(pHost, pMoon)

        // Round-trip every session kind independently (0.1 mm & 0.01 deg fidelity)
        val readLocal = PaletteStore.readPassthroughWindow(store)
        assertTrue(readLocal.enabled)
        assertTrue(readLocal.hasRegion)
        assertEquals(0.12f, readLocal.centerX, 2e-4f)
        assertEquals(-0.34f, readLocal.centerY, 2e-4f)
        assertEquals(-0.48f, readLocal.centerZ, 2e-4f)
        assertEquals(0.64f, readLocal.width, 2e-4f)
        assertEquals(0.32f, readLocal.depth, 2e-4f)
        assertEquals(0.25f, readLocal.yawRad, 5e-4f)
        assertEquals(PassthroughWindowConfig.FRAME_LOCAL, readLocal.referenceFrame)

        val readHost = DreamaHostPaletteStore.readPassthroughWindow(store)
        assertTrue(readHost.enabled)
        assertTrue(readHost.hasRegion)
        assertEquals(-0.22f, readHost.centerX, 2e-4f)
        assertEquals(-0.41f, readHost.centerY, 2e-4f)
        assertEquals(-0.55f, readHost.centerZ, 2e-4f)
        assertEquals(0.78f, readHost.width, 2e-4f)
        assertEquals(0.36f, readHost.depth, 2e-4f)
        assertEquals(-0.82f, readHost.yawRad, 5e-4f)
        assertEquals(PassthroughWindowConfig.FRAME_STAGE, readHost.referenceFrame)

        val readMoon = PassthroughWindowStore.read(store, XrShared.SESSION_KIND_MOONLIGHT)
        assertFalse(readMoon.enabled)
        assertTrue(readMoon.hasRegion)
        assertEquals(0.45f, readMoon.centerX, 2e-4f)
        assertEquals(-0.29f, readMoon.centerY, 2e-4f)
        assertEquals(-0.62f, readMoon.centerZ, 2e-4f)
        assertEquals(0.52f, readMoon.width, 2e-4f)
        assertEquals(0.26f, readMoon.depth, 2e-4f)
        assertEquals(1.45f, readMoon.yawRad, 5e-4f)
        assertEquals(PassthroughWindowConfig.FRAME_LOCAL, readMoon.referenceFrame)

        // Clearing Moonlight leaves Local and Dreama Host completely intact
        PassthroughWindowStore.clear(store, XrShared.SESSION_KIND_MOONLIGHT)
        assertFalse(PassthroughWindowStore.read(store, XrShared.SESSION_KIND_MOONLIGHT).hasRegion)
        assertTrue(PaletteStore.readPassthroughWindow(store).hasRegion)
        assertTrue(DreamaHostPaletteStore.readPassthroughWindow(store).hasRegion)
        assertEquals(0.78f, DreamaHostPaletteStore.readPassthroughWindow(store).width, 2e-4f)
    }

    @Test
    fun corruptAndOutOfRangeValuesAreSanitizedOnSaveAndRead() {
        val store = MapPrefsStore()
        val bad = PassthroughWindowConfig(
            enabled = true,
            hasRegion = true,
            centerX = Float.NaN,
            centerY = -99.0f,
            centerZ = Float.POSITIVE_INFINITY,
            width = 0.01f,
            depth = 9.0f,
            yawRad = (3.5 * PI).toFloat(),
            referenceFrame = "BOGUS",
        )
        PassthroughWindowStore.save(store, XrShared.SESSION_KIND_LOCAL_FILE, bad)
        val out = PassthroughWindowStore.read(store, XrShared.SESSION_KIND_LOCAL_FILE)
        assertTrue(out.hasRegion)
        assertEquals(0.0f, out.centerX, 1e-4f)
        assertEquals(-PassthroughWindowConfig.MAX_Y_M, out.centerY, 1e-4f)
        assertEquals(-PassthroughWindowConfig.DEFAULT_FWD_M, out.centerZ, 1e-4f)
        assertEquals(PassthroughWindowConfig.MIN_WIDTH_M, out.width, 1e-4f)
        assertEquals(PassthroughWindowConfig.MAX_DEPTH_M, out.depth, 1e-4f)
        assertEquals((-0.5 * PI).toFloat(), out.yawRad, 1e-3f)
        assertEquals(PassthroughWindowConfig.FRAME_LOCAL, out.referenceFrame)
    }

    @Test
    fun stageReferenceFramePersistsAndUpgradesLegacyLocalForAllSessionKinds() {
        val store = MapPrefsStore()
        for (kind in intArrayOf(
            XrShared.SESSION_KIND_LOCAL_FILE,
            XrShared.SESSION_KIND_DREAMA_HOST,
            XrShared.SESSION_KIND_MOONLIGHT,
        )) {
            // Legacy LOCAL save
            val legacy = PassthroughWindowConfig(
                enabled = true,
                hasRegion = true,
                centerX = 0.05f,
                centerY = -0.35f,
                centerZ = -0.45f,
                width = 0.60f,
                depth = 0.30f,
                yawRad = 0.10f,
                referenceFrame = PassthroughWindowConfig.FRAME_LOCAL,
            )
            PassthroughWindowStore.save(store, kind, legacy)
            assertEquals(PassthroughWindowConfig.FRAME_LOCAL, PassthroughWindowStore.read(store, kind).referenceFrame)

            // Promoted STAGE save survives reload across recentres & reboots
            val promoted = legacy.copy(
                centerX = -0.35f,
                centerY = 0.72f,
                centerZ = 0.28f,
                yawRad = -0.45f,
                referenceFrame = PassthroughWindowConfig.FRAME_STAGE,
            )
            PassthroughWindowStore.save(store, kind, promoted)
            val reloaded = PassthroughWindowStore.read(store, kind)
            assertTrue(reloaded.enabled)
            assertTrue(reloaded.hasRegion)
            assertEquals(PassthroughWindowConfig.FRAME_STAGE, reloaded.referenceFrame)
            assertEquals(-0.35f, reloaded.centerX, 2e-4f)
            assertEquals(0.72f, reloaded.centerY, 2e-4f)
            assertEquals(0.28f, reloaded.centerZ, 2e-4f)
            assertEquals(-0.45f, reloaded.yawRad, 5e-4f)
        }
    }

    @Test
    fun boxHeightPersistsPerSessionKindAndClampsToValidRange() {
        val store = MapPrefsStore()
        val localCfg = PassthroughWindowConfig(
            enabled = true,
            hasRegion = true,
            centerY = 0.72f,
            boxHeight = 0.65f,
        )
        val hostCfg = PassthroughWindowConfig(
            enabled = true,
            hasRegion = true,
            centerY = 0.72f,
            boxHeight = 0.25f,
        )
        val moonCfg = PassthroughWindowConfig(
            enabled = true,
            hasRegion = true,
            centerY = 0.72f,
            boxHeight = 0.90f,
        )
        PaletteStore.savePassthroughWindow(store, localCfg)
        DreamaHostPaletteStore.savePassthroughWindow(store, hostCfg)
        PassthroughWindowStore.save(store, XrShared.SESSION_KIND_MOONLIGHT, moonCfg)

        assertEquals(0.65f, PaletteStore.readPassthroughWindow(store).boxHeight, 2e-4f)
        assertEquals(0.25f, DreamaHostPaletteStore.readPassthroughWindow(store).boxHeight, 2e-4f)
        assertEquals(0.90f, PassthroughWindowStore.read(store, XrShared.SESSION_KIND_MOONLIGHT).boxHeight, 2e-4f)

        // Clamping: below 0.15 m, above 1.00 m, and NaN
        PassthroughWindowStore.save(store, XrShared.SESSION_KIND_LOCAL_FILE, localCfg.copy(boxHeight = 0.03f))
        assertEquals(
            PassthroughWindowConfig.MIN_BOX_HEIGHT_M,
            PassthroughWindowStore.read(store, XrShared.SESSION_KIND_LOCAL_FILE).boxHeight,
            2e-4f,
        )
        PassthroughWindowStore.save(store, XrShared.SESSION_KIND_LOCAL_FILE, localCfg.copy(boxHeight = 2.50f))
        assertEquals(
            PassthroughWindowConfig.MAX_BOX_HEIGHT_M,
            PassthroughWindowStore.read(store, XrShared.SESSION_KIND_LOCAL_FILE).boxHeight,
            2e-4f,
        )
        PassthroughWindowStore.save(store, XrShared.SESSION_KIND_LOCAL_FILE, localCfg.copy(boxHeight = Float.NaN))
        assertEquals(
            PassthroughWindowConfig.DEFAULT_BOX_HEIGHT_M,
            PassthroughWindowStore.read(store, XrShared.SESSION_KIND_LOCAL_FILE).boxHeight,
            2e-4f,
        )
    }

    @Test
    fun legacyV1SavedRegionIsMigratedDownOnceAndNeverAgain() {
        val store = MapPrefsStore()
        for (kind in intArrayOf(
            XrShared.SESSION_KIND_LOCAL_FILE,
            XrShared.SESSION_KIND_DREAMA_HOST,
            XrShared.SESSION_KIND_MOONLIGHT,
        )) {
            val p = PassthroughWindowStore.keyPrefixForSessionKind(kind)
            // Simulate a v1 saved region written before the version & h_mm10 fields existed.
            val oldCy = 0.78f
            store.batch { b ->
                b.putBoolean(p + "enabled", true)
                b.putBoolean(p + "has_region", true)
                b.putInt(p + "cx_mm10", 1200)
                b.putInt(p + "cy_mm10", (oldCy * 10000f).toInt())
                b.putInt(p + "cz_mm10", -4500)
                b.putInt(p + "w_mm10", 6000)
                b.putInt(p + "d_mm10", 3000)
                b.putInt(p + "yaw_cdeg", 0)
                b.putString(p + "frame", PassthroughWindowConfig.FRAME_STAGE)
            }

            // First read lowers centerY once by LEGACY_DESK_HEIGHT_OFFSET_M and commits synchronously.
            store.resetApplyCount()
            val first = PassthroughWindowStore.read(store, kind)
            val expectedCy = oldCy - PassthroughWindowConfig.LEGACY_DESK_HEIGHT_OFFSET_M
            assertTrue(first.hasRegion)
            assertTrue(first.enabled)
            assertEquals(expectedCy, first.centerY, 2e-4f)
            assertEquals(PassthroughWindowConfig.DEFAULT_BOX_HEIGHT_M, first.boxHeight, 2e-4f)
            assertEquals(PassthroughWindowConfig.CURRENT_VERSION, store.getInt(p + "version", 0))
            assertEquals(1, store.commitCount)

            // Second and third reads MUST NOT lower centerY again or commit again!
            val second = PassthroughWindowStore.read(store, kind)
            val third = PassthroughWindowStore.read(store, kind)
            assertEquals(expectedCy, second.centerY, 2e-4f)
            assertEquals(expectedCy, third.centerY, 2e-4f)
            assertEquals(1, store.commitCount)
        }
    }

    @Test
    fun concurrentFirstReadsMigrateLegacyV1RegionExactlyOnceWithCommit() {
        val kind = XrShared.SESSION_KIND_LOCAL_FILE
        val p = PassthroughWindowStore.keyPrefixForSessionKind(kind)
        val oldCy = 0.78f
        val expectedCy = oldCy - PassthroughWindowConfig.LEGACY_DESK_HEIGHT_OFFSET_M

        val backing = MapPrefsStore()
        backing.batch { b ->
            b.putBoolean(p + "enabled", true)
            b.putBoolean(p + "has_region", true)
            b.putInt(p + "cx_mm10", 500)
            b.putInt(p + "cy_mm10", (oldCy * 10000f).toInt())
            b.putInt(p + "cz_mm10", -4500)
            b.putInt(p + "w_mm10", 6000)
            b.putInt(p + "d_mm10", 3000)
            b.putInt(p + "yaw_cdeg", 0)
            b.putString(p + "frame", PassthroughWindowConfig.FRAME_STAGE)
        }
        backing.resetApplyCount()

        // Wrap backing in a slow PrefsStore that pauses right after reading the
        // legacy version key so two unsynchronized readers would both observe v1
        // and double-migrate / double-commit.
        val slowStore = object : PrefsStore by backing {
            override fun getInt(key: String, def: Int): Int {
                val v = backing.getInt(key, def)
                if (key == p + "version" && v < PassthroughWindowConfig.CURRENT_VERSION) {
                    Thread.sleep(25)
                }
                return v
            }
        }

        val pool = Executors.newFixedThreadPool(2)
        try {
            val barrier = CyclicBarrier(2)
            val task = Callable {
                barrier.await(5, TimeUnit.SECONDS)
                PassthroughWindowStore.read(slowStore, kind)
            }
            val f1 = pool.submit(task)
            val f2 = pool.submit(task)
            val r1 = f1.get(5, TimeUnit.SECONDS)
            val r2 = f2.get(5, TimeUnit.SECONDS)

            assertEquals(expectedCy, r1.centerY, 2e-4f)
            assertEquals(expectedCy, r2.centerY, 2e-4f)
            assertEquals(PassthroughWindowConfig.DEFAULT_BOX_HEIGHT_M, r1.boxHeight, 2e-4f)
            assertEquals(PassthroughWindowConfig.DEFAULT_BOX_HEIGHT_M, r2.boxHeight, 2e-4f)
            assertEquals(1, backing.commitCount)
            assertEquals(PassthroughWindowConfig.CURRENT_VERSION, backing.getInt(p + "version", 0))
            assertEquals(expectedCy, PassthroughWindowStore.read(backing, kind).centerY, 2e-4f)
        } finally {
            pool.shutdownNow()
        }
    }

    @Test
    fun concurrentReadFromPrefsCallsSerializeOnSingleLockAndCommitOnce() {
        val kind = XrShared.SESSION_KIND_DREAMA_HOST
        val p = PassthroughWindowStore.keyPrefixForSessionKind(kind)
        val oldCy = 0.81f
        val expectedCy = oldCy - PassthroughWindowConfig.LEGACY_DESK_HEIGHT_OFFSET_M

        val backing = MapPrefsStore()
        backing.batch { b ->
            b.putBoolean(p + "enabled", true)
            b.putBoolean(p + "has_region", true)
            b.putInt(p + "cx_mm10", 0)
            b.putInt(p + "cy_mm10", (oldCy * 10000f).toInt())
            b.putInt(p + "cz_mm10", -4500)
            b.putInt(p + "w_mm10", 6000)
            b.putInt(p + "d_mm10", 3000)
            b.putInt(p + "yaw_cdeg", 0)
            b.putString(p + "frame", PassthroughWindowConfig.FRAME_STAGE)
        }
        backing.resetApplyCount()

        val slowPrefs = object : SharedPreferences by backing {
            override fun getInt(key: String, defValue: Int): Int {
                val v = backing.getInt(key, defValue)
                if (key == p + "version" && v < PassthroughWindowConfig.CURRENT_VERSION) {
                    Thread.sleep(25)
                }
                return v
            }
        }

        val pool = Executors.newFixedThreadPool(2)
        try {
            val barrier = CyclicBarrier(2)
            // Each readFromPrefs constructs a separate AndroidPrefsStore wrapper,
            // verifying that migration serializes on PassthroughWindowStore's single lock.
            val task = Callable {
                barrier.await(5, TimeUnit.SECONDS)
                PassthroughWindowStore.readFromPrefs(slowPrefs, kind)
            }
            val f1 = pool.submit(task)
            val f2 = pool.submit(task)
            val r1 = f1.get(5, TimeUnit.SECONDS)
            val r2 = f2.get(5, TimeUnit.SECONDS)

            assertEquals(expectedCy, r1.centerY, 2e-4f)
            assertEquals(expectedCy, r2.centerY, 2e-4f)
            assertEquals(1, backing.commitCount)
            assertEquals(PassthroughWindowConfig.CURRENT_VERSION, backing.getInt(p + "version", 0))
        } finally {
            pool.shutdownNow()
        }
    }

    @Test
    fun newlySavedV2RegionIsNeverMigratedOnRead() {
        val store = MapPrefsStore()
        val saved = PassthroughWindowConfig(
            enabled = true,
            hasRegion = true,
            centerX = 0.05f,
            centerY = 0.72f,
            centerZ = -0.50f,
            width = 0.62f,
            depth = 0.32f,
            boxHeight = 0.55f,
            yawRad = 0.12f,
            referenceFrame = PassthroughWindowConfig.FRAME_STAGE,
        )
        PassthroughWindowStore.save(store, XrShared.SESSION_KIND_LOCAL_FILE, saved)
        val first = PassthroughWindowStore.read(store, XrShared.SESSION_KIND_LOCAL_FILE)
        val second = PassthroughWindowStore.read(store, XrShared.SESSION_KIND_LOCAL_FILE)
        assertEquals(0.72f, first.centerY, 2e-4f)
        assertEquals(0.72f, second.centerY, 2e-4f)
        assertEquals(0.55f, first.boxHeight, 2e-4f)
    }
}
