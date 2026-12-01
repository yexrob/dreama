package com.limelight.local.dreamahost

import com.limelight.local.DreamaHostPaletteStore
import com.limelight.local.ExtraScreenPlacement
import com.limelight.local.stream.PrefsStore

/**
 * Coordinates Dreama Host per-screen placement state between the native XR renderer,
 * [DreamaHostPaletteStore], and the v1.2 `SCREEN_ARRANGE` control channel.
 *
 * Pure Kotlin (no Android framework dependencies) so undo, shrink/grow persistence, and
 * rearrange semantics are directly unit-testable on JVM.
 */
class ExtraScreenPlacementSync {
    data class DirtyPlan(
        val seq: Long,
        val effectiveScreenCount: Int,
        val shouldResetMacArrange: Boolean,
    )

    private val lock = Any()
    private val storedPlacedIndices = LinkedHashSet<Int>()
    private var dirtySeq = 0L

    @Volatile
    var hasPlacedExtraScreens: Boolean = false
        private set

    @Volatile
    var lastSentScreenArrange: List<ScreenArrangeEntry>? = null
        private set

    /** Initializes state from the persisted [stored] placements at renderer startup. */
    fun loadInitial(stored: Map<Int, ExtraScreenPlacement>, activeScreenCount: Int) {
        val count = activeScreenCount.coerceAtLeast(1)
        synchronized(lock) {
            dirtySeq++
            storedPlacedIndices.clear()
            storedPlacedIndices.addAll(stored.keys.filter { it in 1..255 })
            hasPlacedExtraScreens = storedPlacedIndices.any { it in 1 until count }
            lastSentScreenArrange = null
        }
    }

    /**
     * Records a native placement snapshot synchronously on the render thread.
     *
     * Any previously stored screen `< effectiveCount` absent from [parsed] (e.g. undone via B or
     * focus loss) is removed from the active set; entries `>= effectiveCount` (screens temporarily
     * hidden after shrinking screen count) are preserved.
     */
    fun onNativePlacementsDirty(
        parsed: Map<Int, ExtraScreenPlacement>,
        activeScreenCount: Int,
        fallbackScreenCount: Int,
    ): DirtyPlan {
        val effectiveCount = if (activeScreenCount > 1) {
            activeScreenCount
        } else {
            fallbackScreenCount.coerceAtLeast(1)
        }
        return synchronized(lock) {
            val seq = ++dirtySeq
            val hadPlaced = hasPlacedExtraScreens
            storedPlacedIndices.removeAll { it < effectiveCount && !parsed.containsKey(it) }
            for (idx in parsed.keys) {
                if (idx in 1..255) storedPlacedIndices.add(idx)
            }
            val nowPlaced = storedPlacedIndices.any { it in 1 until effectiveCount }
            hasPlacedExtraScreens = nowPlaced
            val resetMac = hadPlaced && !nowPlaced
            if (resetMac) {
                lastSentScreenArrange = null
            }
            DirtyPlan(
                seq = seq,
                effectiveScreenCount = effectiveCount,
                shouldResetMacArrange = resetMac,
            )
        }
    }

    /**
     * Persists a dirty placement snapshot on the palette worker thread and returns the total
     * number of stored placements (including hidden indices `>= effectiveScreenCount`) for the
     * palette UI, or `null` if superseded by a newer native update or rearrange.
     */
    fun persistDirtySnapshot(
        store: PrefsStore,
        parsed: Map<Int, ExtraScreenPlacement>,
        plan: DirtyPlan,
    ): Int? {
        synchronized(lock) {
            if (plan.seq != dirtySeq) return null
        }
        DreamaHostPaletteStore.saveExtraScreenPlacements(store, parsed, plan.effectiveScreenCount)
        val storedAfter = DreamaHostPaletteStore.readExtraScreenPlacements(store)
        synchronized(lock) {
            if (plan.seq != dirtySeq) return null
            storedPlacedIndices.clear()
            storedPlacedIndices.addAll(storedAfter.keys)
            hasPlacedExtraScreens = storedPlacedIndices.any { it in 1 until plan.effectiveScreenCount }
        }
        return storedAfter.size
    }

    /**
     * Clears every placement natively and in [store] (「重新排列」) and sends an empty
     * `SCREEN_ARRANGE` reset to the Mac.
     */
    fun onRearrange(
        store: PrefsStore,
        resetNative: () -> Unit,
        sendArrange: (List<ScreenArrangeEntry>) -> Boolean,
    ) {
        synchronized(lock) {
            dirtySeq++
            storedPlacedIndices.clear()
            hasPlacedExtraScreens = false
            lastSentScreenArrange = null
        }
        resetNative()
        DreamaHostPaletteStore.clearExtraScreenPlacements(store)
        sendArrange(emptyList())
    }

    /** Sends an empty `SCREEN_ARRANGE` reset when the last active placed screen is undone. */
    fun sendAutoResetIfNeeded(sendArrange: (List<ScreenArrangeEntry>) -> Boolean): Boolean {
        val sent = sendArrange(emptyList())
        if (sent) {
            synchronized(lock) {
                lastSentScreenArrange = emptyList()
            }
        }
        return sent
    }

    /** Sends [entries] when custom placements are active and the directions differ from last sent. */
    fun onScreenDirectionsDirty(
        entries: List<ScreenArrangeEntry>,
        sendArrange: (List<ScreenArrangeEntry>) -> Boolean,
    ): Boolean {
        val shouldSend = synchronized(lock) {
            hasPlacedExtraScreens && entries.isNotEmpty() && entries != lastSentScreenArrange
        }
        if (!shouldSend) return false
        val sent = sendArrange(entries)
        if (sent) {
            synchronized(lock) {
                if (hasPlacedExtraScreens) {
                    lastSentScreenArrange = entries
                }
            }
        }
        return sent
    }
}
