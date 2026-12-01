// Swapchain budget, session-kind gating, ledger accounting, and stereo-upgrade
// reclaim/retry policy tests.
#include "check.h"
#include "xr_swapchain_budget.h"

static void testSessionKindGating(void) {
    // Moonlight uses legacy bar, not palette/ground/transport.
    CHECK(xrSwapchainWantLegacyBar(SESSION_KIND_MOONLIGHT) == 1);
    CHECK(xrSwapchainWantPalette(SESSION_KIND_MOONLIGHT) == 0);
    CHECK(xrSwapchainWantGround(SESSION_KIND_MOONLIGHT) == 0);
    CHECK(xrSwapchainWantTransport(SESSION_KIND_MOONLIGHT) == 0);

    // Local file uses palette, ground, and transport, never legacy bar.
    CHECK(xrSwapchainWantLegacyBar(SESSION_KIND_LOCAL_FILE) == 0);
    CHECK(xrSwapchainWantPalette(SESSION_KIND_LOCAL_FILE) == 1);
    CHECK(xrSwapchainWantGround(SESSION_KIND_LOCAL_FILE) == 1);
    CHECK(xrSwapchainWantTransport(SESSION_KIND_LOCAL_FILE) == 1);

    // Dreama Host uses palette and ground, never legacy bar or local transport.
    CHECK(xrSwapchainWantLegacyBar(SESSION_KIND_DREAMA_HOST) == 0);
    CHECK(xrSwapchainWantPalette(SESSION_KIND_DREAMA_HOST) == 1);
    CHECK(xrSwapchainWantGround(SESSION_KIND_DREAMA_HOST) == 1);
    CHECK(xrSwapchainWantTransport(SESSION_KIND_DREAMA_HOST) == 0);
}

static void testInitAndPeakCountsStayUnderCap(void) {
    // Verify exact eager init counts (including launch splash):
    // Base 8 (video, splash, toast, pointer, outline, glow, corner, dimmer)
    // + Moonlight: 10 legacy bar chains = 18
    // + Local file: transport + palette + ground = 11
    // + Dreama Host: palette + ground = 10
    CHECK(xrSwapchainInitCount(SESSION_KIND_MOONLIGHT) == 18);
    CHECK(xrSwapchainInitCount(SESSION_KIND_LOCAL_FILE) == 11);
    CHECK(xrSwapchainInitCount(SESSION_KIND_DREAMA_HOST) == 10);

    // Lazy-only slots must never be in the eager init mask for any session kind.
    const XrSwapchainSlot lazySlots[] = {
        XR_SC_OVERLAY, XR_SC_REPORT, XR_SC_HINT, XR_SC_DOCK, XR_SC_ROOM,
        XR_SC_PT_BACKDROP, XR_SC_MODELS, XR_SC_STICK_BADGE, XR_SC_SUBTITLE,
        XR_SC_DM_EYE0, XR_SC_DM_EYE1, XR_SC_DM_SHADOW,
        XR_SC_DM_PROJ0, XR_SC_DM_PROJ1, XR_SC_IMMERSIVE
    };
    const int kinds[] = {
        SESSION_KIND_MOONLIGHT, SESSION_KIND_LOCAL_FILE, SESSION_KIND_DREAMA_HOST
    };
    for (int k = 0; k < 3; k++) {
        uint64_t mask = xrSwapchainInitMask(kinds[k]);
        for (size_t i = 0; i < sizeof(lazySlots) / sizeof(lazySlots[0]); i++) {
            CHECK((mask & (1ULL << (unsigned)lazySlots[i])) == 0ULL);
        }
        int peak = xrSwapchainPeakWithUpgrade(kinds[k]);
        CHECK(peak <= XR_SWAPCHAIN_PICO_CAP);
    }

    // Confirm substantial headroom below PICO 4's 32-swapchain cap even with
    // every lazy feature (including dedicated passthrough-window backdrop)
    // active simultaneously during a stereo video upgrade.
    CHECK(xrSwapchainPeakWithUpgrade(SESSION_KIND_MOONLIGHT) == 24);
    CHECK(xrSwapchainPeakWithUpgrade(SESSION_KIND_LOCAL_FILE) == 25);
    CHECK(xrSwapchainPeakWithUpgrade(SESSION_KIND_DREAMA_HOST) == 17);
}

static void testLedgerAccountingAndMultiSession(void) {
    XrSwapchainLedger ledger;
    xrSwapchainLedgerInit(&ledger, XR_SWAPCHAIN_PICO_CAP);

    // Simulate two back-to-back local playback sessions with every lazy feature
    // + stereo upgrade, verifying zero leak across sessions and peak <= 32.
    for (int session = 0; session < 2; session++) {
        CHECK(ledger.aliveCount == 0);
        CHECK(ledger.aliveMask == 0ULL);

        uint64_t initMask = xrSwapchainInitMask(SESSION_KIND_LOCAL_FILE);
        for (int s = 0; s < XR_SC_SLOT_COUNT; s++) {
            if ((initMask & (1ULL << (unsigned)s)) != 0ULL) {
                CHECK(xrSwapchainLedgerAcquire(&ledger, (XrSwapchainSlot)s) == 1);
            }
        }
        CHECK(ledger.aliveCount == 11);

        // Acquiring an already-alive slot is idempotent (no double count).
        CHECK(xrSwapchainLedgerAcquire(&ledger, XR_SC_VIDEO) == 1);
        CHECK(ledger.aliveCount == 11);

        // Splash lifts and releases its swapchain immediately.
        xrSwapchainLedgerRelease(&ledger, XR_SC_SPLASH);
        CHECK(ledger.aliveCount == 10);
        // Releasing an already-released slot is a no-op.
        xrSwapchainLedgerRelease(&ledger, XR_SC_SPLASH);
        CHECK(ledger.aliveCount == 10);

        // Activate every lazy local-playback swapchain (dock, room, pt backdrop,
        // models, stick badge, subtitle, danmaku 5x, overlay, hint, immersive).
        const XrSwapchainSlot activeLazy[] = {
            XR_SC_DOCK, XR_SC_ROOM, XR_SC_PT_BACKDROP, XR_SC_MODELS,
            XR_SC_STICK_BADGE, XR_SC_SUBTITLE, XR_SC_DM_EYE0, XR_SC_DM_EYE1,
            XR_SC_DM_SHADOW, XR_SC_DM_PROJ0, XR_SC_DM_PROJ1, XR_SC_OVERLAY,
            XR_SC_HINT, XR_SC_IMMERSIVE
        };
        for (size_t i = 0; i < sizeof(activeLazy) / sizeof(activeLazy[0]); i++) {
            CHECK(xrSwapchainLedgerAcquire(&ledger, activeLazy[i]) == 1);
        }
        CHECK(ledger.aliveCount == 24);

        // Mid-session stereo upgrade holds +1 transient video swapchain.
        CHECK(xrSwapchainLedgerBeginVideoUpgrade(&ledger) == 1);
        CHECK(ledger.aliveCount == 24);
        CHECK(ledger.transientUpgrade == 1);
        CHECK(ledger.peakCount == 25);
        CHECK(ledger.peakCount <= XR_SWAPCHAIN_PICO_CAP);
        xrSwapchainLedgerEndVideoUpgrade(&ledger, 1);
        CHECK(ledger.transientUpgrade == 0);
        CHECK(ledger.aliveCount == 24);

        // Full session teardown releases every slot cleanly.
        for (int s = 0; s < XR_SC_SLOT_COUNT; s++) {
            xrSwapchainLedgerRelease(&ledger, (XrSwapchainSlot)s);
        }
        CHECK(ledger.aliveCount == 0);
        CHECK(ledger.aliveMask == 0ULL);
    }
}

static void testLedgerCapEnforcementAndReclaim(void) {
    XrSwapchainLedger ledger;
    xrSwapchainLedgerInit(&ledger, 4);

    CHECK(xrSwapchainLedgerAcquire(&ledger, XR_SC_VIDEO) == 1);
    CHECK(xrSwapchainLedgerAcquire(&ledger, XR_SC_POINTER) == 1);
    CHECK(xrSwapchainLedgerAcquire(&ledger, XR_SC_ROOM) == 1);
    CHECK(xrSwapchainLedgerAcquire(&ledger, XR_SC_SUBTITLE) == 1);
    CHECK(ledger.aliveCount == 4);
    CHECK(xrSwapchainLedgerCanCreate(&ledger) == 0);

    // At cap: stereo upgrade cannot allocate the transient replacement swapchain.
    CHECK(xrSwapchainLedgerBeginVideoUpgrade(&ledger) == 0);

    // Reclaim an idle swapchain, then retry succeeds.
    xrSwapchainLedgerRelease(&ledger, XR_SC_SUBTITLE);
    CHECK(ledger.aliveCount == 3);
    CHECK(xrSwapchainLedgerCanCreate(&ledger) == 1);
    CHECK(xrSwapchainLedgerBeginVideoUpgrade(&ledger) == 1);
    CHECK(ledger.peakCount == 4);
    xrSwapchainLedgerEndVideoUpgrade(&ledger, 1);
    CHECK(ledger.aliveCount == 3);
}

static void testStereoUpgradeRetryPolicy(void) {
    int reclaim = -1;
    int latch = -1;

    // Already stereo: no-op.
    CHECK(xrStereoUpgradeDecide(1, 0, 0, 0, &reclaim, &latch)
          == XR_STEREO_UPGRADE_ALREADY_STEREO);
    CHECK(reclaim == 0 && latch == 0);

    // Previously latched failure: never hammers runtime again.
    CHECK(xrStereoUpgradeDecide(0, 1, 0, 0, &reclaim, &latch)
          == XR_STEREO_UPGRADE_LATCHED_2D);
    CHECK(reclaim == 0 && latch == 0);

    // Succeeds on first attempt: no reclaim, no latch, no toast.
    CHECK(xrStereoUpgradeDecide(0, 0, 1, 0, &reclaim, &latch)
          == XR_STEREO_UPGRADE_OK_FIRST);
    CHECK(reclaim == 0 && latch == 0);

    // Fails first attempt, succeeds after reclaiming idle swapchains: no latch, no toast.
    CHECK(xrStereoUpgradeDecide(0, 0, 0, 1, &reclaim, &latch)
          == XR_STEREO_UPGRADE_OK_RETRY);
    CHECK(reclaim == 1 && latch == 0);

    // Fails first attempt AND retry: latches 2D fallback and signals user toast.
    CHECK(xrStereoUpgradeDecide(0, 0, 0, 0, &reclaim, &latch)
          == XR_STEREO_UPGRADE_FAILED_LATCH_2D);
    CHECK(reclaim == 1 && latch == 1);
}

static void testDreamaHostMultiScreenSwapchainBudget(void) {
    // Moonlight and local playback must remain unaffected (0 extra virtual screens).
    CHECK(xrSwapchainMaxExtraScreens(SESSION_KIND_MOONLIGHT) == 0);
    CHECK(xrSwapchainMaxExtraScreens(SESSION_KIND_LOCAL_FILE) == 0);

    // Dreama Host: base peak with all lazy features (including XR_SC_PT_BACKDROP)
    // + 1 transient 3D stereo upgrade is 17 -> 32 - 17 = 15 extra virtual screens.
    int maxExtra = xrSwapchainMaxExtraScreens(SESSION_KIND_DREAMA_HOST);
    CHECK(maxExtra == XR_MAX_EXTRA_SCREENS);
    CHECK(maxExtra == 15);
    CHECK(xrSwapchainPeakWithExtraScreens(SESSION_KIND_DREAMA_HOST, 0) == 17);
    CHECK(xrSwapchainPeakWithExtraScreens(SESSION_KIND_DREAMA_HOST, maxExtra)
          == XR_SWAPCHAIN_PICO_CAP);
    CHECK(xrSwapchainPeakWithExtraScreens(SESSION_KIND_DREAMA_HOST, maxExtra) <= 32);

    // Slot mapping bounds
    CHECK(xrSwapchainExtraVideoSlot(-1) == XR_SC_SLOT_COUNT);
    CHECK(xrSwapchainExtraVideoSlot(0) == XR_SC_EXTRA_VIDEO_0);
    CHECK(xrSwapchainExtraVideoSlot(14) == XR_SC_EXTRA_VIDEO_14);
    CHECK(xrSwapchainExtraVideoSlot(15) == XR_SC_SLOT_COUNT);

    // Extra video slots must never be in eager init masks for any session kind.
    const int kinds[3] = {
        SESSION_KIND_MOONLIGHT, SESSION_KIND_LOCAL_FILE, SESSION_KIND_DREAMA_HOST
    };
    for (int k = 0; k < 3; k++) {
        uint64_t mask = xrSwapchainInitMask(kinds[k]);
        for (int i = 0; i < XR_MAX_EXTRA_SCREENS; i++) {
            XrSwapchainSlot slot = xrSwapchainExtraVideoSlot(i);
            CHECK((mask & (1ULL << (unsigned)slot)) == 0ULL);
        }
    }

    // Full Dreama Host ledger simulation across 2 sessions:
    // init (10) -> splash lift (9) -> all lazy Dreama Host chains including
    // passthrough backdrop (7 -> 16) + maxExtra virtual screens (15 -> 31)
    // + transient 3D stereo upgrade (+1 -> 32 == cap) -> clean teardown (0).
    XrSwapchainLedger ledger;
    xrSwapchainLedgerInit(&ledger, XR_SWAPCHAIN_PICO_CAP);
    for (int session = 0; session < 2; session++) {
        uint64_t initMask = xrSwapchainInitMask(SESSION_KIND_DREAMA_HOST);
        for (int s = 0; s < XR_SC_SLOT_COUNT; s++) {
            if ((initMask & (1ULL << (unsigned)s)) != 0ULL) {
                CHECK(xrSwapchainLedgerAcquire(&ledger, (XrSwapchainSlot)s) == 1);
            }
        }
        CHECK(ledger.aliveCount == 10);

        xrSwapchainLedgerRelease(&ledger, XR_SC_SPLASH);
        CHECK(ledger.aliveCount == 9);

        const XrSwapchainSlot hostLazy[] = {
            XR_SC_OVERLAY, XR_SC_HINT, XR_SC_DOCK, XR_SC_ROOM,
            XR_SC_PT_BACKDROP, XR_SC_MODELS, XR_SC_STICK_BADGE
        };
        for (size_t i = 0; i < sizeof(hostLazy) / sizeof(hostLazy[0]); i++) {
            CHECK(xrSwapchainLedgerAcquire(&ledger, hostLazy[i]) == 1);
        }
        CHECK(ledger.aliveCount == 16);

        for (int i = 0; i < maxExtra; i++) {
            CHECK(xrSwapchainLedgerAcquire(&ledger, xrSwapchainExtraVideoSlot(i)) == 1);
        }
        CHECK(ledger.aliveCount == 31);

        // Mid-session 3D stereo upgrade still fits within PICO 4's 32-swapchain cap!
        CHECK(xrSwapchainLedgerBeginVideoUpgrade(&ledger) == 1);
        CHECK(ledger.peakCount == XR_SWAPCHAIN_PICO_CAP);
        CHECK(ledger.peakCount <= 32);
        xrSwapchainLedgerEndVideoUpgrade(&ledger, 1);
        CHECK(ledger.aliveCount == 31);

        // Full teardown releases every slot with zero leak.
        for (int s = 0; s < XR_SC_SLOT_COUNT; s++) {
            xrSwapchainLedgerRelease(&ledger, (XrSwapchainSlot)s);
        }
        CHECK(ledger.aliveCount == 0);
        CHECK(ledger.aliveMask == 0ULL);
    }
}

int main(void) {
    testSessionKindGating();
    testInitAndPeakCountsStayUnderCap();
    testLedgerAccountingAndMultiSession();
    testLedgerCapEnforcementAndReclaim();
    testStereoUpgradeRetryPolicy();
    testDreamaHostMultiScreenSwapchainBudget();
    return checksDone("xr_swapchain_budget");
}
