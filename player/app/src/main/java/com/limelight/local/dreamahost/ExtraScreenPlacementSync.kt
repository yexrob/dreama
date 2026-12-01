package com.limelight.local.dreamahost

import com.limelight.local.DreamaHostPaletteStore
import com.limelight.local.ExtraScreenPlacement
import com.limelight.local.stream.PrefsStore

/**
 * Coordinates Dreama Host per-screen placement state between the native XR renderer,
 * [DreamaHostPaletteStore], and the v1.2 `SCREEN_ARRANGE` control channel.
 *
 * Pure Kotlin (no Android framework dependencies) so undo, shrink/grow persistence, rearrange,
 * and reconnect / stream-restart `SCREEN_ARRANGE` resend semantics are directly unit-testable.
 */
class ExtraScreenPlacementSync {
    data class DirtyPlan(
        val seq: Long,
        val effectiveScreenCount: Int,
        val shouldResetMacArrange: Boolean,
    )

    private val lock = Any()
    private val storedPlacedIndices = LinkedHashSet<Int>()
    private val activeExtraIndices = LinkedHashSet<Int>()
    private var dirtySeq = 0L
    private var streaming = false
    private var pendingDirectionsResync = false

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
            hasPlacedExtraScreens = recomputeHasPlacedLocked(count)
            lastSentScreenArrange = null
        }
    }

    /**
     * Called on every transition into [SessionState.Streaming] (initial connect, in-session
     * `Reconnecting -> Streaming`, full reconnect, or stream restart for a screen-count change).
     *
     * Clears [lastSentScreenArrange] and triggers [requestNativeDirections] immediately if the
     * stream's extra screens are already known, or defers until [onExtraScreensReady] finishes.
     */
    fun onTransitionToStreaming(requestNativeDirections: () -> Unit) {
        val triggerNow = synchronized(lock) {
            streaming = true
            lastSentScreenArrange = null
            if (activeExtraIndices.isNotEmpty()) {
                pendingDirectionsResync = false
                true
            } else {
                pendingDirectionsResync = true
                false
            }
        }
        if (triggerNow) {
            requestNativeDirections()
        }
    }

    /**
     * Called when an active session enters [SessionState.Reconnecting] (media stalled while
     * existing extra screen surfaces stay alive). Clears [lastSentScreenArrange] so the next
     * transition back to Streaming resends directions.
     */
    fun onSessionReconnecting() {
        synchronized(lock) {
            streaming = false
            lastSentScreenArrange = null
        }
    }

    /**
     * Called when tearing down extra screens for a full reconnect or multi-screen count restart.
     * Prevents partial/stale direction sends until the restarted stream's extra screens are ready.
     */
    fun onExtraScreensCleared() {
        synchronized(lock) {
            streaming = false
            activeExtraIndices.clear()
            lastSentScreenArrange = null
            pendingDirectionsResync = false
        }
    }

    /**
     * Called once the stream's active extra screen surfaces have been created and registered in
     * native. Recomputes [hasPlacedExtraScreens] for the live screen set, clears
     * [lastSentScreenArrange], and triggers [requestNativeDirections] if the stream is already up.
     */
    fun onExtraScreensReady(
        activeIndices: Set<Int>,
        requestNativeDirections: () -> Unit,
    ) {
        val triggerNow = synchronized(lock) {
            activeExtraIndices.clear()
            for (idx in activeIndices) {
                if (idx in 1..255) activeExtraIndices.add(idx)
            }
            hasPlacedExtraScreens = storedPlacedIndices.any { it in activeExtraIndices }
            lastSentScreenArrange = null
            if (activeExtraIndices.isNotEmpty() && (streaming || pendingDirectionsResync)) {
                pendingDirectionsResync = false
                true
            } else {
                false
            }
        }
        if (triggerNow) {
            requestNativeDirections()
        }
    }

    /** Called when a single extra screen is dropped mid-session. */
    fun onExtraScreenDropped(
        screenIndex: Int,
        requestNativeDirections: () -> Unit,
    ) {
        val triggerNow = synchronized(lock) {
            if (!activeExtraIndices.remove(screenIndex)) return
            hasPlacedExtraScreens = storedPlacedIndices.any { it in activeExtraIndices }
            lastSentScreenArrange = null
            streaming && activeExtraIndices.isNotEmpty() && hasPlacedExtraScreens
        }
        if (triggerNow) {
            requestNativeDirections()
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
            val nowPlaced = recomputeHasPlacedLocked(effectiveCount)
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
            hasPlacedExtraScreens = recomputeHasPlacedLocked(plan.effectiveScreenCount)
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
        val canSend = synchronized(lock) { streaming && activeExtraIndices.isNotEmpty() }
        if (!canSend) return false
        val sent = sendArrange(emptyList())
        if (sent) {
            synchronized(lock) {
                lastSentScreenArrange = emptyList()
            }
        }
        return sent
    }

    /**
     * Sends [entries] once the stream is up, all active extra screens are known, custom
     * placements are active, and the directions differ from [lastSentScreenArrange].
     */
    fun onScreenDirectionsDirty(
        entries: List<ScreenArrangeEntry>,
        sendArrange: (List<ScreenArrangeEntry>) -> Boolean,
    ): Boolean {
        val toSend: List<ScreenArrangeEntry> = synchronized(lock) {
            if (!streaming || activeExtraIndices.isEmpty() || !hasPlacedExtraScreens || entries.isEmpty()) {
                return false
            }
            val filtered = entries.filter { it.screenIndex in activeExtraIndices }
            val presentIndices = filtered.mapTo(HashSet(filtered.size)) { it.screenIndex }
            if (presentIndices != activeExtraIndices) {
                return false
            }
            if (filtered == lastSentScreenArrange) {
                return false
            }
            filtered
        }
        val sent = sendArrange(toSend)
        if (sent) {
            synchronized(lock) {
                if (streaming && hasPlacedExtraScreens) {
                    lastSentScreenArrange = toSend
                }
            }
        }
        return sent
    }

    private fun recomputeHasPlacedLocked(fallbackCount: Int): Boolean {
        if (activeExtraIndices.isNotEmpty()) {
            return storedPlacedIndices.any { it in activeExtraIndices }
        }
        return storedPlacedIndices.any { it in 1 until fallbackCount.coerceAtLeast(1) }
    }
}
