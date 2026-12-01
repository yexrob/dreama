package com.limelight.local.dreamahost

import com.limelight.local.DreamaHostPaletteStore
import com.limelight.local.ExtraScreenPlacement
import com.limelight.local.stream.MapPrefsStore
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class ExtraScreenPlacementSyncTest {
    private fun placement(idx: Int, x: Float = 1.5f): ExtraScreenPlacement =
        ExtraScreenPlacement(
            screenIndex = idx,
            pose = floatArrayOf(x, 0.3f, -2.5f, 0f, 0f, 0f, 1f, 2.2f, 0f, 0f),
            hasExplicitPitch = false,
            faceRef = null,
            nominalWidthM = 2.2f,
        )

    @Test
    fun placeUndoReloadReturnsScreenToAutoAndClearsHasPlaced() {
        val store = MapPrefsStore()
        DreamaHostPaletteStore.save(store, DreamaHostPaletteStore.read(store).copy(multiScreenCount = 3))

        val sent = mutableListOf<List<ScreenArrangeEntry>>()
        val sync = ExtraScreenPlacementSync()
        sync.loadInitial(DreamaHostPaletteStore.readExtraScreenPlacements(store), activeScreenCount = 3)
        assertFalse(sync.hasPlacedExtraScreens)

        // 1. Place screen 1 -> persisted, hasPlaced = true, directions sent to Mac
        val placedMap = mapOf(1 to placement(1, x = -1.6f))
        val placePlan = sync.onNativePlacementsDirty(placedMap, activeScreenCount = 3, fallbackScreenCount = 3)
        assertFalse(placePlan.shouldResetMacArrange)
        assertTrue(sync.hasPlacedExtraScreens)
        assertEquals(1, sync.persistDirtySnapshot(store, placedMap, placePlan))
        assertTrue(
            sync.onScreenDirectionsDirty(
                listOf(ScreenArrangeEntry(1, -3500, 0), ScreenArrangeEntry(2, 3500, 0)),
            ) { sent.add(it); true },
        )
        assertEquals(1, sent.size)

        // 2. Undo screen 1 -> native emits empty placed set with activeScreenCount = 3
        val undoPlan = sync.onNativePlacementsDirty(emptyMap(), activeScreenCount = 3, fallbackScreenCount = 3)
        assertTrue("undoing last placed screen must trigger Mac auto reset", undoPlan.shouldResetMacArrange)
        assertFalse("hasPlaced must drop immediately on undo", sync.hasPlacedExtraScreens)
        sync.sendAutoResetIfNeeded { sent.add(it); true }
        assertEquals(emptyList<ScreenArrangeEntry>(), sent.last())
        assertEquals(0, sync.persistDirtySnapshot(store, emptyMap(), undoPlan))

        // 3. Reload next session -> screen 1 is auto and hasPlaced is false
        val reloaded = DreamaHostPaletteStore.read(store)
        assertTrue("reloaded store must have no placed screens", reloaded.extraScreenPlacements.isEmpty())
        val nextSessionSync = ExtraScreenPlacementSync()
        nextSessionSync.loadInitial(reloaded.extraScreenPlacements, reloaded.multiScreenCount)
        assertFalse("hasPlaced must be false after reload", nextSessionSync.hasPlacedExtraScreens)
    }

    @Test
    fun shrinkUndoPreservesHiddenScreensAndRearrangeClearsBothNativeAndStore() {
        val store = MapPrefsStore()
        DreamaHostPaletteStore.save(store, DreamaHostPaletteStore.read(store).copy(multiScreenCount = 4))

        val sync = ExtraScreenPlacementSync()
        val allThree = mapOf(1 to placement(1, 1.4f), 2 to placement(2, -1.6f), 3 to placement(3, 0.0f))
        val p1 = sync.onNativePlacementsDirty(allThree, activeScreenCount = 4, fallbackScreenCount = 4)
        assertEquals(3, sync.persistDirtySnapshot(store, allThree, p1))
        assertTrue(sync.hasPlacedExtraScreens)

        // Shrink 4 -> 2, undo screen 1 -> screen 1 removed, hidden screens 2 & 3 preserved
        DreamaHostPaletteStore.save(store, DreamaHostPaletteStore.read(store).copy(multiScreenCount = 2))
        val undoPlan = sync.onNativePlacementsDirty(emptyMap(), activeScreenCount = 2, fallbackScreenCount = 2)
        assertFalse("no active screen < 2 is placed anymore", sync.hasPlacedExtraScreens)
        assertEquals(2, sync.persistDirtySnapshot(store, emptyMap(), undoPlan))

        // Reload with count = 2 -> hidden 2 & 3 preserved, active hasPlaced = false
        val reloadedShrunk = DreamaHostPaletteStore.read(store)
        assertEquals(setOf(2, 3), reloadedShrunk.extraScreenPlacements.keys)
        val syncShrunk = ExtraScreenPlacementSync()
        syncShrunk.loadInitial(reloadedShrunk.extraScreenPlacements, activeScreenCount = 2)
        assertFalse(syncShrunk.hasPlacedExtraScreens)

        // Grow back to 4 -> screens 2 & 3 restore, hasPlaced = true
        DreamaHostPaletteStore.save(store, reloadedShrunk.copy(multiScreenCount = 4))
        val reloadedGrown = DreamaHostPaletteStore.read(store)
        val syncGrown = ExtraScreenPlacementSync()
        syncGrown.loadInitial(reloadedGrown.extraScreenPlacements, activeScreenCount = 4)
        assertTrue(syncGrown.hasPlacedExtraScreens)
        assertEquals(setOf(2, 3), reloadedGrown.extraScreenPlacements.keys)

        // Rearrange (「重新排列」) clears both native and store (including hidden screens)
        var nativeResetCount = 0
        val sent = mutableListOf<List<ScreenArrangeEntry>>()
        syncGrown.onRearrange(
            store = store,
            resetNative = { nativeResetCount++ },
            sendArrange = { sent.add(it); true },
        )
        assertEquals(1, nativeResetCount)
        assertFalse(syncGrown.hasPlacedExtraScreens)
        assertEquals(listOf(emptyList<ScreenArrangeEntry>()), sent)
        assertTrue(DreamaHostPaletteStore.read(store).extraScreenPlacements.isEmpty())
    }
}
