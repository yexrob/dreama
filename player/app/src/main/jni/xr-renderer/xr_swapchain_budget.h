// Session swapchain budget, gating, accounting, and stereo-upgrade retry
// policy. Pure C (no OpenXR or GL), shared between the renderer and unit tests.
#ifndef XR_SWAPCHAIN_BUDGET_H
#define XR_SWAPCHAIN_BUDGET_H

#include <stdint.h>

#include "xr_shared.h"

// Known Pico 4 / Pico 4 Ultra OpenXR runtime cap on live swapchains per session.
#define XR_SWAPCHAIN_PICO_CAP 32

// Distinct swapchain slots tracked for accounting & budget verification.
typedef enum {
    XR_SC_VIDEO = 0,
    XR_SC_OVERLAY,
    XR_SC_TRANSPORT,
    XR_SC_SPLASH,
    XR_SC_TOAST,
    XR_SC_POINTER,
    XR_SC_BAR,
    XR_SC_PICKER,
    XR_SC_COG_PANEL,
    XR_SC_COG_THUMB,
    XR_SC_COG_READOUT,
    XR_SC_COG_MARKS,
    XR_SC_COG_CLOCK,
    XR_SC_KB_PANEL,
    XR_SC_EXIT_PROMPT,
    XR_SC_REPORT,
    XR_SC_BUTTON,
    XR_SC_HINT,
    XR_SC_OUTLINE,
    XR_SC_GLOW,
    XR_SC_CORNER,
    XR_SC_PALETTE,
    XR_SC_DIMMER,
    XR_SC_GROUND,
    XR_SC_DOCK,
    XR_SC_ROOM,
    XR_SC_PT_BACKDROP,
    XR_SC_MODELS,
    XR_SC_STICK_BADGE,
    XR_SC_SUBTITLE,
    XR_SC_DM_EYE0,
    XR_SC_DM_EYE1,
    XR_SC_DM_SHADOW,
    XR_SC_DM_PROJ0,
    XR_SC_DM_PROJ1,
    XR_SC_IMMERSIVE,
    // Secondary virtual screen video swapchains (Dreama Host only; 2D mono, never stereo-upgraded)
    XR_SC_EXTRA_VIDEO_0,
    XR_SC_EXTRA_VIDEO_1,
    XR_SC_EXTRA_VIDEO_2,
    XR_SC_EXTRA_VIDEO_3,
    XR_SC_EXTRA_VIDEO_4,
    XR_SC_EXTRA_VIDEO_5,
    XR_SC_EXTRA_VIDEO_6,
    XR_SC_EXTRA_VIDEO_7,
    XR_SC_EXTRA_VIDEO_8,
    XR_SC_EXTRA_VIDEO_9,
    XR_SC_EXTRA_VIDEO_10,
    XR_SC_EXTRA_VIDEO_11,
    XR_SC_EXTRA_VIDEO_12,
    XR_SC_EXTRA_VIDEO_13,
    XR_SC_EXTRA_VIDEO_14,
    XR_SC_SLOT_COUNT
} XrSwapchainSlot;

// Lightweight bitmask ledger tracking which swapchain slots are alive,
// peak simultaneous count, and whether any create/destroy mismatch occurred.
typedef struct {
    uint64_t aliveMask;
    int aliveCount;
    int peakCount;
    int transientUpgrade; // 1 while a second video swapchain is allocated during reshape
    int cap;
} XrSwapchainLedger;

void xrSwapchainLedgerInit(XrSwapchainLedger* ledger, int cap);
int xrSwapchainLedgerAcquire(XrSwapchainLedger* ledger, XrSwapchainSlot slot);
void xrSwapchainLedgerRelease(XrSwapchainLedger* ledger, XrSwapchainSlot slot);
int xrSwapchainLedgerCanCreate(const XrSwapchainLedger* ledger);
int xrSwapchainLedgerBeginVideoUpgrade(XrSwapchainLedger* ledger);
void xrSwapchainLedgerEndVideoUpgrade(XrSwapchainLedger* ledger, int succeeded);

// Session-kind gating rules used by createSwapchain() and createPointerSwapchain().
int xrSwapchainWantLegacyBar(int sessionKind);
int xrSwapchainWantTransport(int sessionKind);
int xrSwapchainWantPalette(int sessionKind);
int xrSwapchainWantGround(int sessionKind);

// Bitmask of swapchains allocated eagerly during nativeInit() for sessionKind.
uint64_t xrSwapchainInitMask(int sessionKind);

// Exact count of eagerly allocated swapchains at session start (including splash).
int xrSwapchainInitCount(int sessionKind);

// Worst-case simultaneous swapchain count after splash lifts, with all features
// available to sessionKind active PLUS the +1 transient video swapchain during
// stereo upgrade. Must stay strictly <= XR_SWAPCHAIN_PICO_CAP.
int xrSwapchainPeakWithUpgrade(int sessionKind);

// Maximum simultaneous extra virtual screens permitted by the swapchain budget
// for sessionKind while preserving full headroom for 3D stereo upgrade (+1) and
// passthrough backdrop (XR_SC_PT_BACKDROP). Returns 0 for Moonlight / local file.
int xrSwapchainMaxExtraScreens(int sessionKind);

// Worst-case Dreama Host peak swapchain count with extraScreens active,
// including all lazy features (room, passthrough backdrop, models, dock,
// stick badge, overlay, hint) plus +1 transient 3D stereo upgrade.
int xrSwapchainPeakWithExtraScreens(int sessionKind, int extraScreens);

// Maps extra screen slot [0..XR_MAX_EXTRA_SCREENS-1] to its XrSwapchainSlot,
// or XR_SC_SLOT_COUNT if out of range.
XrSwapchainSlot xrSwapchainExtraVideoSlot(int slotIndex);

// Outcome of the stereo video swapchain upgrade state machine.
typedef enum {
    XR_STEREO_UPGRADE_ALREADY_STEREO = 0,
    XR_STEREO_UPGRADE_LATCHED_2D,
    XR_STEREO_UPGRADE_OK_FIRST,
    XR_STEREO_UPGRADE_OK_RETRY,
    XR_STEREO_UPGRADE_FAILED_LATCH_2D
} XrStereoUpgradeOutcome;

// Pure decision rule for ensureVideoSwapchainStereo():
// - firstTryOk == 1 -> OK_FIRST (no reclaim, no toast)
// - firstTryOk == 0 -> caller reclaims idle swapchains and retries once:
//   - retryOk == 1 -> OK_RETRY (no latch, no toast)
//   - retryOk == 0 -> FAILED_LATCH_2D (latch 2D fallback + notify user with toast)
XrStereoUpgradeOutcome xrStereoUpgradeDecide(int alreadyStereo, int latchedFailed,
                                             int firstTryOk, int retryOk,
                                             int* outShouldReclaimAndRetry,
                                             int* outShouldLatchAndToast);

#endif
