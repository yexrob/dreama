// Session swapchain budget, gating, accounting, and stereo-upgrade retry policy.
#include "xr_swapchain_budget.h"

#include <stddef.h>

static inline uint64_t slotBit(XrSwapchainSlot slot) {
    return (slot >= 0 && slot < XR_SC_SLOT_COUNT) ? (1ULL << (unsigned)slot) : 0ULL;
}

static int popcount64(uint64_t v) {
    int n = 0;
    while (v != 0ULL) {
        v &= v - 1ULL;
        n++;
    }
    return n;
}

void xrSwapchainLedgerInit(XrSwapchainLedger* ledger, int cap) {
    if (ledger == NULL) {
        return;
    }
    ledger->aliveMask = 0ULL;
    ledger->aliveCount = 0;
    ledger->peakCount = 0;
    ledger->transientUpgrade = 0;
    ledger->cap = cap > 0 ? cap : XR_SWAPCHAIN_PICO_CAP;
}

int xrSwapchainLedgerCanCreate(const XrSwapchainLedger* ledger) {
    if (ledger == NULL) {
        return 0;
    }
    return (ledger->aliveCount + ledger->transientUpgrade) < ledger->cap ? 1 : 0;
}

int xrSwapchainLedgerAcquire(XrSwapchainLedger* ledger, XrSwapchainSlot slot) {
    uint64_t bit = slotBit(slot);
    if (ledger == NULL || bit == 0ULL) {
        return 0;
    }
    if ((ledger->aliveMask & bit) != 0ULL) {
        return 1;
    }
    if (!xrSwapchainLedgerCanCreate(ledger)) {
        return 0;
    }
    ledger->aliveMask |= bit;
    ledger->aliveCount++;
    int total = ledger->aliveCount + ledger->transientUpgrade;
    if (total > ledger->peakCount) {
        ledger->peakCount = total;
    }
    return 1;
}

void xrSwapchainLedgerRelease(XrSwapchainLedger* ledger, XrSwapchainSlot slot) {
    uint64_t bit = slotBit(slot);
    if (ledger == NULL || bit == 0ULL) {
        return;
    }
    if ((ledger->aliveMask & bit) != 0ULL) {
        ledger->aliveMask &= ~bit;
        ledger->aliveCount--;
    }
}

int xrSwapchainLedgerBeginVideoUpgrade(XrSwapchainLedger* ledger) {
    if (ledger == NULL || (ledger->aliveMask & slotBit(XR_SC_VIDEO)) == 0ULL) {
        return 0;
    }
    if (ledger->transientUpgrade) {
        return 0;
    }
    if (!xrSwapchainLedgerCanCreate(ledger)) {
        return 0;
    }
    ledger->transientUpgrade = 1;
    int total = ledger->aliveCount + ledger->transientUpgrade;
    if (total > ledger->peakCount) {
        ledger->peakCount = total;
    }
    return 1;
}

void xrSwapchainLedgerEndVideoUpgrade(XrSwapchainLedger* ledger, int succeeded) {
    (void)succeeded;
    if (ledger == NULL) {
        return;
    }
    ledger->transientUpgrade = 0;
}

int xrSwapchainWantLegacyBar(int sessionKind) {
    return sessionKind == SESSION_KIND_MOONLIGHT ? 1 : 0;
}

int xrSwapchainWantTransport(int sessionKind) {
    return sessionKind == SESSION_KIND_LOCAL_FILE ? 1 : 0;
}

int xrSwapchainWantPalette(int sessionKind) {
    return (sessionKind == SESSION_KIND_LOCAL_FILE
            || sessionKind == SESSION_KIND_DREAMA_HOST) ? 1 : 0;
}

int xrSwapchainWantGround(int sessionKind) {
    return xrSwapchainWantPalette(sessionKind);
}

uint64_t xrSwapchainInitMask(int sessionKind) {
    uint64_t mask = 0ULL;
    // Always created at init (splash is freed once SPLASH_GONE)
    mask |= slotBit(XR_SC_VIDEO);
    mask |= slotBit(XR_SC_SPLASH);
    mask |= slotBit(XR_SC_TOAST);
    mask |= slotBit(XR_SC_POINTER);
    mask |= slotBit(XR_SC_OUTLINE);
    mask |= slotBit(XR_SC_GLOW);
    mask |= slotBit(XR_SC_CORNER);
    mask |= slotBit(XR_SC_DIMMER);

    if (xrSwapchainWantTransport(sessionKind)) {
        mask |= slotBit(XR_SC_TRANSPORT);
    }
    if (xrSwapchainWantPalette(sessionKind)) {
        mask |= slotBit(XR_SC_PALETTE);
    }
    if (xrSwapchainWantGround(sessionKind)) {
        mask |= slotBit(XR_SC_GROUND);
    }
    if (xrSwapchainWantLegacyBar(sessionKind)) {
        mask |= slotBit(XR_SC_BAR);
        mask |= slotBit(XR_SC_PICKER);
        mask |= slotBit(XR_SC_COG_PANEL);
        mask |= slotBit(XR_SC_COG_THUMB);
        mask |= slotBit(XR_SC_COG_READOUT);
        mask |= slotBit(XR_SC_COG_MARKS);
        mask |= slotBit(XR_SC_COG_CLOCK);
        mask |= slotBit(XR_SC_KB_PANEL);
        mask |= slotBit(XR_SC_EXIT_PROMPT);
        mask |= slotBit(XR_SC_BUTTON);
    }
    // Lazy on first use (never allocated eagerly at init):
    // XR_SC_OVERLAY, XR_SC_REPORT, XR_SC_HINT, XR_SC_DOCK, XR_SC_ROOM,
    // XR_SC_PT_BACKDROP, XR_SC_MODELS, XR_SC_STICK_BADGE, XR_SC_SUBTITLE,
    // XR_SC_DM_*, XR_SC_IMMERSIVE.
    return mask;
}

int xrSwapchainInitCount(int sessionKind) {
    return popcount64(xrSwapchainInitMask(sessionKind));
}

int xrSwapchainPeakWithUpgrade(int sessionKind) {
    // Start from init mask minus splash (which is released once SPLASH_GONE),
    // then add every lazy swapchain reachable in sessionKind, plus +1 transient
    // video swapchain during stereo upgrade.
    uint64_t mask = xrSwapchainInitMask(sessionKind) & ~slotBit(XR_SC_SPLASH);
    mask |= slotBit(XR_SC_OVERLAY);
    mask |= slotBit(XR_SC_HINT);
    mask |= slotBit(XR_SC_ROOM);
    mask |= slotBit(XR_SC_PT_BACKDROP);
    mask |= slotBit(XR_SC_MODELS);

    if (xrSwapchainWantLegacyBar(sessionKind)) {
        mask |= slotBit(XR_SC_REPORT);
    }
    if (xrSwapchainWantPalette(sessionKind)) {
        mask |= slotBit(XR_SC_DOCK);
        mask |= slotBit(XR_SC_STICK_BADGE);
    }
    if (sessionKind == SESSION_KIND_LOCAL_FILE) {
        mask |= slotBit(XR_SC_SUBTITLE);
        mask |= slotBit(XR_SC_DM_EYE0);
        mask |= slotBit(XR_SC_DM_EYE1);
        mask |= slotBit(XR_SC_DM_SHADOW);
        mask |= slotBit(XR_SC_DM_PROJ0);
        mask |= slotBit(XR_SC_DM_PROJ1);
        mask |= slotBit(XR_SC_IMMERSIVE);
    }
    return popcount64(mask) + 1;
}

int xrSwapchainMaxExtraScreens(int sessionKind) {
    if (sessionKind != SESSION_KIND_DREAMA_HOST) {
        return 0;
    }
    int basePeak = xrSwapchainPeakWithUpgrade(sessionKind);
    int avail = XR_SWAPCHAIN_PICO_CAP - basePeak;
    if (avail < 0) {
        return 0;
    }
    if (avail > XR_MAX_EXTRA_SCREENS) {
        avail = XR_MAX_EXTRA_SCREENS;
    }
    return avail;
}

int xrSwapchainPeakWithExtraScreens(int sessionKind, int extraScreens) {
    int n = extraScreens;
    if (n < 0) {
        n = 0;
    }
    int maxExtra = xrSwapchainMaxExtraScreens(sessionKind);
    if (n > maxExtra) {
        n = maxExtra;
    }
    return xrSwapchainPeakWithUpgrade(sessionKind) + n;
}

XrSwapchainSlot xrSwapchainExtraVideoSlot(int slotIndex) {
    if (slotIndex < 0 || slotIndex >= XR_MAX_EXTRA_SCREENS) {
        return XR_SC_SLOT_COUNT;
    }
    return (XrSwapchainSlot)(XR_SC_EXTRA_VIDEO_0 + slotIndex);
}

XrStereoUpgradeOutcome xrStereoUpgradeDecide(int alreadyStereo, int latchedFailed,
                                             int firstTryOk, int retryOk,
                                             int* outShouldReclaimAndRetry,
                                             int* outShouldLatchAndToast) {
    if (outShouldReclaimAndRetry != NULL) {
        *outShouldReclaimAndRetry = 0;
    }
    if (outShouldLatchAndToast != NULL) {
        *outShouldLatchAndToast = 0;
    }
    if (alreadyStereo) {
        return XR_STEREO_UPGRADE_ALREADY_STEREO;
    }
    if (latchedFailed) {
        return XR_STEREO_UPGRADE_LATCHED_2D;
    }
    if (firstTryOk) {
        return XR_STEREO_UPGRADE_OK_FIRST;
    }
    if (outShouldReclaimAndRetry != NULL) {
        *outShouldReclaimAndRetry = 1;
    }
    if (retryOk) {
        return XR_STEREO_UPGRADE_OK_RETRY;
    }
    if (outShouldLatchAndToast != NULL) {
        *outShouldLatchAndToast = 1;
    }
    return XR_STEREO_UPGRADE_FAILED_LATCH_2D;
}
