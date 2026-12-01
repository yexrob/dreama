// Host unit tests for xr_overlay.c (shared G4 danmaku & G3 subtitle foundation):
// - Disparity-to-distance math & §6.10 table verification (2 m / 3 m / 5 m)
// - Comfort ceiling compression order (1.0 deg & >= 1.60 m: compress delta first, then far)
// - 2D / native 3D / AI-3D content depth resolution & asymmetric smoothing (0.05 deg/s retreat)
// - 64-bin 98th-percentile depth histogram in bottom-up GL row layout
// - Per-eye horizontal disparity shift sign (crossed parallax in front of screen)
// - Shared curved/flat/custom overlay surface placement (never behind curved screen!)
// - §6.5 composition layer budget verification across every local playback state

#include "check.h"
#include "xr_overlay.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static XrPosef identityPose(float x, float y, float z) {
    XrPosef p;
    memset(&p, 0, sizeof(p));
    p.orientation.w = 1.0f;
    p.position.x = x;
    p.position.y = y;
    p.position.z = z;
    return p;
}

// Band angle (deg) covered by the SURROUND texture for a viewer whose head yaw is dcDeg away from
// the content window centre: the midline band angles of the window edges contentYaw +/- 75 deg,
// Theta(d) = atan2(sin d cos e, cos d). Facing the centre this is 2 atan(tan 75 cos e).
static float expectSurroundBandWidthDeg(float centerElevDeg, float dcDeg) {
    const float d2r = (float)M_PI / 180.0f;
    float ce = cosf(centerElevDeg * d2r);
    float dl = (dcDeg + 0.5f * OVERLAY_SURROUND_SPAN_DEG) * d2r;
    float dr = (dcDeg - 0.5f * OVERLAY_SURROUND_SPAN_DEG) * d2r;
    float thL = atan2f(sinf(dl) * ce, cosf(dl)) / d2r;
    float thR = atan2f(sinf(dr) * ce, cosf(dr)) / d2r;
    while (thL - (dcDeg + 75.0f) > 180.0f) thL -= 360.0f;
    while (thL - (dcDeg + 75.0f) < -180.0f) thL += 360.0f;
    while (thR - (dcDeg - 75.0f) > 180.0f) thR -= 360.0f;
    while (thR - (dcDeg - 75.0f) < -180.0f) thR += 360.0f;
    return thL - thR;
}

static void testDisparityDistanceTableAndCeilings(void) {
    // §6.10 table at D = 3 m (IPD = 63 mm):
    // phi = 0.10 deg -> ~23 cm in front -> d ~ 2.77 m
    CHECK_NEAR(3.0f - overlayDisparityToDistM(0.10f, 3.0f), 0.23f, 0.02f);
    // phi = 0.25 deg -> ~52 cm in front -> d ~ 2.48 m
    CHECK_NEAR(3.0f - overlayDisparityToDistM(0.25f, 3.0f), 0.52f, 0.03f);
    // phi = 0.60 deg -> ~100 cm in front -> d ~ 2.00 m
    CHECK_NEAR(3.0f - overlayDisparityToDistM(0.60f, 3.0f), 1.00f, 0.03f);
    // phi = 1.00 deg -> ~136 cm in front -> d ~ 1.64 m
    CHECK_NEAR(overlayDisparityToDistM(1.00f, 3.0f), 1.64f, 0.03f);

    // §6.13 updated ceilings: min eye distance 1.50 m, max angular disparity 1.5 deg.
    // At D = 2 m: 1.50 m minimum distance caps phi around 0.6016 deg
    float max2m = overlayMaxPhiAtDistDeg(2.0f);
    CHECK_NEAR(max2m, 0.6016f, 0.02f);
    CHECK_NEAR(overlayDisparityToDistM(max2m, 2.0f), 1.50f, 0.01f);

    // At D = 3 m: 1.50 m distance caps phi at ~1.2032 deg; at D = 5 m: 1.5 deg angular cap dominates
    CHECK_NEAR(overlayMaxPhiAtDistDeg(3.0f), 1.2032f, 0.02f);
    CHECK_NEAR(overlayMaxPhiAtDistDeg(5.0f), 1.5f, 1e-4f);
    CHECK(overlayDisparityToDistM(overlayMaxPhiAtDistDeg(3.0f), 3.0f) >= 1.50f - 1e-3f);
    CHECK(overlayDisparityToDistM(1.5f, 5.0f) >= 1.50f);

    // Legacy degree-step helper now uses +0.15 deg auto margin (§6.13):
    // D = 3 m, content = 0.20 deg, auto k = 0, medium delta = 0.30 deg -> far=0.35, mid=0.50, near=0.65
    OverlayDepthLayers dl;
    overlayComputeDepthLayers(0.20f, 1, 0, 0, 0.30f, 3.0f, &dl);
    CHECK_NEAR(dl.farPhiDeg, 0.35f, 1e-4f);
    CHECK_NEAR(dl.midPhiDeg, 0.50f, 1e-4f);
    CHECK_NEAR(dl.nearPhiDeg, 0.65f, 1e-4f);
    CHECK_NEAR(dl.farDistM, 2.324f, 0.03f);
    CHECK_NEAR(dl.midDistM, 2.119f, 0.03f);
    CHECK_NEAR(dl.nearDistM, 1.948f, 0.03f);

    // Ceiling compression order: at D = 2 m (maxPhi ~ 0.6016 deg), content = 0.20 deg -> far = 0.35 deg,
    // requested delta = 0.30 deg exceeds 0.6016 deg -> delta compresses to ~0.25 deg while far stays 0.35!
    overlayComputeDepthLayers(0.20f, 1, 0, 0, 0.30f, 2.0f, &dl);
    CHECK_NEAR(dl.farPhiDeg, 0.35f, 1e-4f);
    CHECK_NEAR(dl.nearPhiDeg, max2m, 1e-3f);
    CHECK(dl.appliedDeltaDeg < 0.27f && dl.appliedDeltaDeg > 0.23f);
    CHECK(dl.nearDistM >= OVERLAY_MIN_EYE_DIST_M - 1e-3f);

    // Extreme case: farRaw itself exceeds ceiling -> delta becomes 0 and far clamps to maxPhi
    overlayComputeDepthLayers(0.50f, 1, 2, 0, 0.45f, 2.0f, &dl);
    CHECK_NEAR(dl.farPhiDeg, max2m, 1e-3f);
    CHECK_NEAR(dl.nearPhiDeg, max2m, 1e-3f);
    CHECK_NEAR(dl.appliedDeltaDeg, 0.0f, 1e-4f);
    CHECK(dl.nearDistM >= OVERLAY_MIN_EYE_DIST_M - 1e-3f);

    // Fixed float mode: k = 0 -> 0 deg (flat on screen), k = 12 -> 0.60 deg
    overlayComputeDepthLayers(0.40f, 0, 0, 0, 0.0f, 3.0f, &dl);
    CHECK_NEAR(dl.farPhiDeg, 0.0f, 1e-4f);
    CHECK_NEAR(dl.nearPhiDeg, 0.0f, 1e-4f);
    overlayComputeDepthLayers(0.0f, 0, 0, 12, 0.30f, 3.0f, &dl);
    CHECK_NEAR(dl.farPhiDeg, 0.60f, 1e-4f);
    CHECK_NEAR(dl.nearPhiDeg, 0.90f, 1e-4f);
}

static void testContentDepthSmoothingAndHistogram98(void) {
    // 2D -> 0, native SBS/OU -> 0.25 deg, AI 3D -> measured
    CHECK_NEAR(overlayResolveContentPhi(0, STEREO_SRC_AUTO, 0.40f), 0.0f, 1e-4f);
    CHECK_NEAR(overlayResolveContentPhi(0, STEREO_SRC_SBS, 0.0f), 0.25f, 1e-4f);
    CHECK_NEAR(overlayResolveContentPhi(1, STEREO_SRC_OU, 0.0f), 0.25f, 1e-4f);
    CHECK_NEAR(overlayResolveContentPhi(1, STEREO_SRC_AUTO, 0.32f), 0.32f, 1e-4f);

    // Asymmetric temporal smoothing: instant forward, max 0.05 deg/s retreat
    CHECK_NEAR(overlayStepContentDepth(0.10f, 0.35f, 0.016f), 0.35f, 1e-4f);
    CHECK_NEAR(overlayStepContentDepth(0.35f, 0.00f, 1.0f), 0.30f, 1e-4f);
    CHECK_NEAR(overlayStepContentDepth(0.35f, 0.34f, 1.0f), 0.34f, 1e-4f);

    // 64-bin 98th percentile histogram on 10x10 bottom-up depth map:
    // Top half (rows 5..9 in bottom-up GL order) has 48 background pixels at 0.3 and 2 foreground at 0.9;
    // Bottom half (rows 0..4) has 1.0 everywhere (should be ignored for HALF-screen danmaku!).
    float map[100];
    for (int y = 0; y < 5; y++) {
        for (int x = 0; x < 10; x++) map[y * 10 + x] = 1.0f;
    }
    for (int y = 5; y < 10; y++) {
        for (int x = 0; x < 10; x++) map[y * 10 + x] = 0.30f;
    }
    map[9 * 10 + 0] = 0.90f; // 2 out of 50 pixels = 4% -> 98th percentile lands at 0.90!
    map[9 * 10 + 1] = 0.90f;
    // conv = 0.50, sep = 0.005, fov = 50 deg -> phi = 2 * 0.005 * (0.90 - 0.50) * 50 = 0.20 deg
    float phiHalf = overlayHistogram98Percentile(map, 10, 10, 0.0f, 0.5f, 0.50f, 0.005f, 50.0f);
    CHECK_NEAR(phiHalf, 0.20f, 0.015f);

    // With only 1 hot outlier pixel (2% = 1/50 -> 49/50 = 98% is still 0.30 < conv 0.50) -> 0 deg!
    map[9 * 10 + 1] = 0.30f;
    float phiOutlier = overlayHistogram98Percentile(map, 10, 10, 0.0f, 0.5f, 0.50f, 0.005f, 50.0f);
    CHECK_NEAR(phiOutlier, 0.0f, 1e-4f);

    // Per-eye horizontal UV shift: left eye (+) right, right eye (-) left, magnitude = phi/(2*fov)
    float shiftL = overlayEyeShiftNormU(0.60f, 50.0f, 0);
    float shiftR = overlayEyeShiftNormU(0.60f, 50.0f, 1);
    CHECK_NEAR(shiftL, 0.006f, 1e-5f);
    CHECK_NEAR(shiftR, -0.006f, 1e-5f);
}

static void testSharedCurvedAndChordOverlaySurfaces(void) {
    XrPosef screen = identityPose(0.0f, 0.0f, -3.0f);
    float w = 0.0f, r = 0.0f;
    screenPlacementForFov(50.0f, 3.0f, 0.60f, 1, &w, &r);
    float h = w * (9.0f / 16.0f);
    float halfAngle = cylinderAngle(w, r) * 0.5f;
    float chordZ = screenCurvedChordZ(r, halfAngle);
    CHECK(chordZ > 0.15f); // 60% curvature brings edges significantly toward viewer

    // 1. Follow-screen mode on curved screen -> coaxial cylinder, radius slightly smaller than screen
    OverlaySurfaceGeom surf;
    CHECK(overlayComputeSurface(screen, w, h, r, 1, 1, 0,
                                OVERLAY_CURVE_FOLLOW, 0.0f, 3.0f,
                                0.0f, 0.5f, 0.0f, &surf) == 1);
    CHECK(surf.useCylinder == 1);
    CHECK_NEAR(surf.radius, r - OVERLAY_PROUD_M, 1e-4f);
    CHECK_NEAR(surf.centralAngle, cylinderAngle(w, r), 1e-4f);
    // Top half center sits above screen center (+Y > 0)
    CHECK(surf.axisPose.position.y > 0.2f);
    CHECK_NEAR(surf.axisPose.position.z, -3.0f + r, 1e-4f);

    // 2. Flat overlay mode on curved screen -> quad placed ON CHORD (+chordZ + proud) so edges never clip behind!
    CHECK(overlayComputeSurface(screen, w, h, r, 1, 1, 0,
                                OVERLAY_CURVE_FLAT, 0.0f, 3.0f,
                                0.0f, 0.5f, 0.0f, &surf) == 1);
    CHECK(surf.useCylinder == 0);
    CHECK(surf.quadPose.position.z >= -3.0f + chordZ + OVERLAY_PROUD_M - 1e-4f);
    CHECK(surf.quadPose.position.y > 0.2f);

    // 3. Custom curve 20% (flatter than 60% screen) -> tangent at edges, NEVER behind curved screen!
    CHECK(overlayComputeSurface(screen, w, h, r, 1, 1, 0,
                                OVERLAY_CURVE_CUSTOM, 20.0f, 3.0f,
                                0.0f, 0.5f, 0.0f, &surf) == 1);
    CHECK(surf.useCylinder == 1);
    float ovCenterZ = surf.axisPose.position.z - surf.radius;
    float ovEdgeZ = ovCenterZ + screenCurvedChordZ(surf.radius, surf.centralAngle * 0.5f);
    CHECK(ovCenterZ >= -3.0f + OVERLAY_PROUD_M - 1e-3f);
    CHECK(ovEdgeZ >= -3.0f + chordZ + OVERLAY_PROUD_M - 1e-3f);

    // 4. Custom curve 100% (more curved than 60% screen) -> tangent at center, edges even further in front!
    CHECK(overlayComputeSurface(screen, w, h, r, 1, 1, 0,
                                OVERLAY_CURVE_CUSTOM, 100.0f, 3.0f,
                                0.0f, 0.5f, 0.0f, &surf) == 1);
    CHECK(surf.useCylinder == 1);
    ovCenterZ = surf.axisPose.position.z - surf.radius;
    ovEdgeZ = ovCenterZ + screenCurvedChordZ(surf.radius, surf.centralAngle * 0.5f);
    CHECK(ovCenterZ >= -3.0f + OVERLAY_PROUD_M - 1e-3f);
    CHECK(ovEdgeZ >= -3.0f + chordZ + OVERLAY_PROUD_M - 1e-3f);

    // 5. G3 subtitle reuse: bottom strip [0.75, 1.0] with real geometric pop-out 0.60 m in front!
    CHECK(overlayComputeSurface(screen, w, h, r, 1, 1, 0,
                                OVERLAY_CURVE_FOLLOW, 0.0f, 3.0f,
                                0.75f, 1.0f, 0.60f, &surf) == 1);
    CHECK(surf.useCylinder == 1);
    CHECK_NEAR(surf.radius, r - (OVERLAY_PROUD_M + 0.60f), 1e-4f);
    CHECK(surf.axisPose.position.y < -0.2f); // bottom strip sits below screen center

    // 6. Room mode or !cylinderSupported always forces flat quad
    CHECK(overlayComputeSurface(screen, w, h, r, 1, 1, 1 /* roomOn */,
                                OVERLAY_CURVE_FOLLOW, 0.0f, 3.0f,
                                0.0f, 0.5f, 0.0f, &surf) == 1);
    CHECK(surf.useCylinder == 0);
    CHECK(overlayComputeSurface(screen, w, h, r, 1, 0 /* !cyl */, 0,
                                OVERLAY_CURVE_CUSTOM, 50.0f, 3.0f,
                                0.0f, 0.5f, 0.0f, &surf) == 1);
    CHECK(surf.useCylinder == 0);
}

static void testSection65LayerBudgetAllStates(void) {
    OverlayLayerFlags f;

    // 1. Immersive: dimmer(1) + video(2) + danmaku(2) + subtitle(1) = 6
    memset(&f, 0, sizeof(f));
    f.roomOrDimmer = 1; f.videoEyes = 2; f.danmakuEyes = 2; f.subtitle = 1;
    CHECK(overlayCountLocalLayers(&f) == 6);

    // 2. Immersive + Toast = 7
    f.toastOrReadout = 1;
    CHECK(overlayCountLocalLayers(&f) == 7);

    // 3. Control bar visible (toast suppressed by §6.5/§6.7): +bar(1) +ray(2) +model(1) = 10
    f.transportBar = 1; f.pointerRay = 1; f.controllerModel = 1;
    CHECK(overlayCountLocalLayers(&f) == 10);

    // 4. Palette + Control Bar = 11
    f.palette = 1;
    CHECK(overlayCountLocalLayers(&f) == 11);

    // 5. Palette + Control Bar + Popup Card = 12
    f.popupCard = 1;
    CHECK(overlayCountLocalLayers(&f) == 12);

    // 6. Worst case with Ambilight Glow ON = 13 <= LAYER_BUDGET_DESIGN_MAX (13) <= 16!
    f.glow = 1;
    int worst = overlayCountLocalLayers(&f);
    CHECK(worst == 13);
    CHECK(worst <= LAYER_BUDGET_DESIGN_MAX);
    CHECK(worst <= LAYER_BUDGET_HARDWARE_MAX);

    // 7. No active danmaku saves 2 layers (13 -> 11)
    f.danmakuEyes = 0;
    CHECK(overlayCountLocalLayers(&f) == 11);
}

static void testSlotGenerationTableGating(void) {
    DanmakuSlotTable t;
    danmakuSlotTableClear(&t);

    // Un-uploaded slot must NEVER be considered ready
    CHECK(danmakuSlotTableIsReady(&t, 0, 1) == 0);
    CHECK(danmakuSlotTableIsReady(&t, 5, 1) == 0);
    // Out-of-bounds & generation 0 safely return 0
    CHECK(danmakuSlotTableIsReady(&t, -1, 1) == 0);
    CHECK(danmakuSlotTableIsReady(&t, DANMAKU_MAX_SLOTS, 1) == 0);
    CHECK(danmakuSlotTableIsReady(&t, 0, 0) == 0);

    // Upload generation 1 into slot 5 -> ready ONLY for generation 1
    danmakuSlotTableMarkUploaded(&t, 5, 1);
    CHECK(danmakuSlotTableIsReady(&t, 5, 1) == 1);
    // Slot reuse with generation 2 BEFORE upload lands -> MUST be skipped (no stale text!)
    CHECK(danmakuSlotTableIsReady(&t, 5, 2) == 0);

    // Once generation 2 upload lands -> gen 2 ready, old gen 1 no longer matches
    danmakuSlotTableMarkUploaded(&t, 5, 2);
    CHECK(danmakuSlotTableIsReady(&t, 5, 2) == 1);
    CHECK(danmakuSlotTableIsReady(&t, 5, 1) == 0);

    // Atlas clear invalidates all landed generations immediately
    danmakuSlotTableClear(&t);
    CHECK(danmakuSlotTableIsReady(&t, 5, 2) == 0);
}

static void testAnchorMonotonicSnapshotClock(void) {
    DanmakuClockTracker c;
    danmakuClockReset(&c);

    // First anchor at t=10.000 s, mono=100.000 s, playing
    int64_t t0Ns = 100000000000LL;
    danmakuClockSetAnchor(&c, 10000, t0Ns, 0, 1);
    float prev = danmakuClockSample(&c, t0Ns, 0.0111f);
    CHECK_NEAR(prev, 10.0f, 0.02f);

    // Simulate 90 Hz frames (11.11 ms) while 20 Hz snapshots arrive with +/-14 ms jitter:
    // clock MUST stay strictly monotonic (never step backward) and never jump +/-14 ms!
    int64_t nowNs = t0Ns;
    for (int frame = 1; frame <= 90; frame++) {
        nowNs += 11111111LL;
        if (frame % 4 == 0) {
            int64_t jitterMs = (frame % 8 == 0) ? -14 : 14;
            int64_t anchorMs = 10000 + (int64_t)((nowNs - t0Ns) / 1000000LL) + jitterMs;
            danmakuClockSetAnchor(&c, anchorMs, nowNs, 0, 0);
        }
        float cur = danmakuClockSample(&c, nowNs, 0.011111f);
        CHECK(cur >= prev); // strictly monotonic: zero backward step
        float step = cur - prev;
        CHECK(step <= 0.011111f * 1.26f + 1e-4f); // bounded smooth slew: zero +/-14 ms jump
        prev = cur;
    }
    // After 1.0 s of 90 Hz frames, total clock should be right around 11.0 s
    CHECK_NEAR(prev, 11.0f, 0.04f);

    // Pause freezes clock even if wall time advances and jittery pause anchor arrives slightly earlier
    danmakuClockSetAnchor(&c, (int64_t)(prev * 1000.0f) - 10, nowNs, 1, 0);
    float frozen1 = danmakuClockSample(&c, nowNs + 500000000LL, 0.0111f);
    float frozen2 = danmakuClockSample(&c, nowNs + 2000000000LL, 0.0111f);
    CHECK(frozen1 >= prev);
    CHECK_NEAR(frozen2, frozen1, 1e-5f);

    // Explicit hardReset (seek / new item) snaps cleanly backward to 0.0 s
    danmakuClockSetAnchor(&c, 0, nowNs + 2000000000LL, 0, 1);
    float afterReset = danmakuClockSample(&c, nowNs + 2000000000LL, 0.0111f);
    CHECK_NEAR(afterReset, 0.0f, 0.02f);
}

static void testRealProductionLayerBudgetAndDropLadder(void) {
    // Case 1: Local playback worst-case steady frame (13 layers: room+glow+2 video+2 danmaku+
    // transport+palette+popup+2 ray+models+toast) against 16-layer hardware cap -> all 13 kept!
    int local13[13] = {
        OVERLAY_SLOT_OTHER, // room/dimmer
        OVERLAY_SLOT_OTHER, // glow
        OVERLAY_SLOT_OTHER, // video L
        OVERLAY_SLOT_OTHER, // video R
        OVERLAY_SLOT_DANMAKU, // danmaku L
        OVERLAY_SLOT_DANMAKU, // danmaku R
        OVERLAY_SLOT_OTHER, // transport
        OVERLAY_SLOT_OTHER, // palette
        OVERLAY_SLOT_OTHER, // popup
        OVERLAY_SLOT_MODELS,
        OVERLAY_SLOT_OTHER, // beam
        OVERLAY_SLOT_OTHER, // dot
        OVERLAY_SLOT_TOAST
    };
    int keep[24];
    int kept = overlayApplyLayerBudget(local13, 13, 32 /* Quest reports 32 -> clamped to 16 */, keep);
    CHECK(kept == 13);

    // Case 2: Over-limit 19-layer frame (12 OTHER + 2 DANMAKU + toast + models + cogHover +
    // cogButton + cogClock = 19) -> drops toast, models, cogHover (3 dropped -> 16 kept),
    // keeping danmaku & video intact!
    int frame19[19];
    for (int i = 0; i < 12; i++) frame19[i] = OVERLAY_SLOT_OTHER;
    frame19[12] = OVERLAY_SLOT_DANMAKU;
    frame19[13] = OVERLAY_SLOT_DANMAKU;
    frame19[14] = OVERLAY_SLOT_COG_BUTTON;
    frame19[15] = OVERLAY_SLOT_COG_CLOCK;
    frame19[16] = OVERLAY_SLOT_COG_HOVER;
    frame19[17] = OVERLAY_SLOT_MODELS;
    frame19[18] = OVERLAY_SLOT_TOAST;
    kept = overlayApplyLayerBudget(frame19, 19, 32, keep);
    CHECK(kept == 16);
    CHECK(keep[18] == 0); // toast dropped 1st
    CHECK(keep[17] == 0); // models dropped 2nd
    CHECK(keep[16] == 0); // cogHover dropped 3rd
    CHECK(keep[14] == 1); // cogButton kept
    CHECK(keep[15] == 1); // cogClock kept
    CHECK(keep[12] == 1 && keep[13] == 1); // danmaku kept

    // Case 3: Extreme 22-layer frame (15 OTHER + 2 DANMAKU + 5 droppable UI) -> drops all 5 UI
    // AND both danmaku eyes together so frame lands at 15 <= 16 (never rejected whole by xrEndFrame!)
    int frame22[22];
    for (int i = 0; i < 15; i++) frame22[i] = OVERLAY_SLOT_OTHER;
    frame22[15] = OVERLAY_SLOT_DANMAKU;
    frame22[16] = OVERLAY_SLOT_DANMAKU;
    frame22[17] = OVERLAY_SLOT_COG_BUTTON;
    frame22[18] = OVERLAY_SLOT_COG_CLOCK;
    frame22[19] = OVERLAY_SLOT_COG_HOVER;
    frame22[20] = OVERLAY_SLOT_MODELS;
    frame22[21] = OVERLAY_SLOT_TOAST;
    kept = overlayApplyLayerBudget(frame22, 22, 32, keep);
    CHECK(kept == 15);
    CHECK(kept <= OVERLAY_HARD_MAX_LAYERS);
    CHECK(keep[15] == 0 && keep[16] == 0); // both danmaku eyes dropped cleanly together
    for (int i = 0; i < 15; i++) CHECK(keep[i] == 1); // core video/UI intact
}

static DanmakuNativeItem makeTestDanmakuItem(int slotIndex, uint32_t slotGen,
                                             float u0, float spawnSec, float phiDeg) {
    DanmakuNativeItem it;
    memset(&it, 0, sizeof(it));
    it.x0 = 0.50f;
    it.y0 = 0.10f;
    it.w = 0.20f;
    it.h = 0.08f;
    it.velXPerSec = -0.10f;
    it.u0 = u0;
    it.v0 = 0.01f;
    it.du = 0.10f;
    it.dv = 0.03f;
    it.r = 1.0f;
    it.g = 1.0f;
    it.b = 1.0f;
    it.baseAlpha = 1.0f;
    it.spawnTimeSec = spawnSec;
    it.durationSec = 8.0f;
    it.fadeSec = 0.0f;
    it.mode = DANMAKU_MODE_SCROLL;
    it.layerBand = DANMAKU_LAYER_MID;
    it.fixedPhiDeg = phiDeg;
    it.slotIndex = slotIndex;
    it.slotGen = slotGen;
    return it;
}

static void testDanmakuPipelineUploadBeforeSnapshotAndGenGating(void) {
    DanmakuFramePipeline pipe;
    danmakuPipelineInit(&pipe);

    OverlayDepthLayers depth;
    overlayComputeDepthLayers(0.20f, 1, 0, 0, 0.30f, 3.0f, &depth);

    DanmakuGpuInstance out[DANMAKU_MAX_ITEMS];
    int anyParallax = 0;
    int64_t t0Ns = 200000000000LL;

    // Frame 1: upload (slot=3, gen=1) drains FIRST, then snapshot arrives with BOTH
    // item A (slot=3, gen=1) AND item B (slot=4, gen=1, NOT uploaded yet).
    // Production pipeline MUST render item A on the same frame and skip un-uploaded item B!
    DanmakuUploadSlotEvent up1[1] = { { 0, 3, 1 } };
    DanmakuNativeItem items1[2] = {
        makeTestDanmakuItem(3, 1, 0.11f, 5.0f, 0.30f),
        makeTestDanmakuItem(4, 1, 0.22f, 5.0f, 0.30f)
    };
    DanmakuSnapshotInput snap1;
    memset(&snap1, 0, sizeof(snap1));
    snap1.hasSnapshot = 1;
    snap1.enabled = 1;
    snap1.paused = 0;
    snap1.anchorTimelineMs = 5000;
    snap1.anchorMonoNs = t0Ns;
    snap1.clockReset = 1;
    snap1.itemCount = 2;
    snap1.items = items1;
    snap1.nextDepth = depth;

    int vis1 = danmakuPipelineStepFrame(&pipe, up1, 1, &snap1, t0Ns, 0.0111f,
                                        out, DANMAKU_MAX_ITEMS, &anyParallax);
    CHECK(vis1 == 1);
    CHECK(anyParallax == 1);
    CHECK_NEAR(out[0].uv[0], 0.11f, 1e-5f); // item A landed on same frame; item B skipped!

    // Frame 2: slot 3 is reused in snapshot with gen=2 BEFORE gen=2 uploads, while item B
    // (slot=4, gen=1) finally lands. With flat depth (midPhi == item.phi == 0), anyParallax == 0.
    // Reused slot 3 gen=2 MUST be skipped (never draws stale gen=1!), while item B draws cleanly!
    DanmakuUploadSlotEvent up2[1] = { { 0, 4, 1 } };
    DanmakuNativeItem items2[2] = {
        makeTestDanmakuItem(3, 2, 0.33f, 5.0f, 0.0f),
        makeTestDanmakuItem(4, 1, 0.22f, 5.0f, 0.0f)
    };
    OverlayDepthLayers flatDepth;
    overlayComputeDepthLayersPct(0.0f, 0, 0.0f, 0.0f, 3.0f, DANMAKU_POS_CROSS, 0, &flatDepth);
    DanmakuSnapshotInput snap2 = snap1;
    snap2.clockReset = 0;
    snap2.anchorTimelineMs = 5011;
    snap2.anchorMonoNs = t0Ns + 11111111LL;
    snap2.items = items2;
    snap2.nextDepth = flatDepth;

    int vis2 = danmakuPipelineStepFrame(&pipe, up2, 1, &snap2, t0Ns + 11111111LL, 0.0111f,
                                        out, DANMAKU_MAX_ITEMS, &anyParallax);
    CHECK(vis2 == 1);
    CHECK(anyParallax == 0);
    CHECK_NEAR(out[0].uv[0], 0.22f, 1e-5f); // only item B drawn; slot 3 gen 2 gated out!

    // Frame 3: gen=2 upload lands for slot 3 with NO new snapshot -> both items now draw!
    DanmakuUploadSlotEvent up3[1] = { { 0, 3, 2 } };
    DanmakuSnapshotInput noSnap;
    memset(&noSnap, 0, sizeof(noSnap));
    noSnap.hasSnapshot = 0;
    noSnap.nextDepth = depth;

    int vis3 = danmakuPipelineStepFrame(&pipe, up3, 1, &noSnap, t0Ns + 22222222LL, 0.0111f,
                                        out, DANMAKU_MAX_ITEMS, &anyParallax);
    CHECK(vis3 == 2);
    CHECK_NEAR(out[0].uv[0], 0.33f, 1e-5f);
    CHECK_NEAR(out[1].uv[0], 0.22f, 1e-5f);

    // Frame 4: atlas clear followed by new upload (slot=5, gen=7) in same frame ->
    // clear wipes earlier slot 3/4 generations; only slot 5 gen=7 draws!
    DanmakuUploadSlotEvent up4[2] = {
        { 1, -1, 0 },
        { 0, 5, 7 }
    };
    DanmakuNativeItem items4[2] = {
        makeTestDanmakuItem(3, 2, 0.33f, 5.0f, 0.20f),
        makeTestDanmakuItem(5, 7, 0.55f, 5.0f, 0.20f)
    };
    DanmakuSnapshotInput snap4 = snap2;
    snap4.anchorTimelineMs = 5033;
    snap4.anchorMonoNs = t0Ns + 33333333LL;
    snap4.items = items4;

    int vis4 = danmakuPipelineStepFrame(&pipe, up4, 2, &snap4, t0Ns + 33333333LL, 0.0111f,
                                        out, DANMAKU_MAX_ITEMS, &anyParallax);
    CHECK(vis4 == 1);
    CHECK_NEAR(out[0].uv[0], 0.55f, 1e-5f);
}

static void testAnchorClockUnderPublishLatencyS1(void) {
    // S1 regression: worker steps every 50 ms, alternating 0 ms and 35 ms rasterization/publish
    // latency. When anchorMonoNs is captured at step() time (BEFORE rasterization), render-thread
    // speed stays rock-solid (~1.00x, < 1% spread). Compare against buggy late-sampled anchorMonoNs
    // (AFTER 35 ms rasterization), which introduces ~14% speed wobble!
    const int64_t t0Ns = 500000000000LL;
    const double dtSec = 1.0 / 90.0;
    const int64_t dtNs = 11111111LL;

    DanmakuClockTracker fixedClk;
    DanmakuClockTracker buggyClk;
    danmakuClockReset(&fixedClk);
    danmakuClockReset(&buggyClk);
    danmakuClockSetAnchor(&fixedClk, 10000, t0Ns, 0, 1);
    danmakuClockSetAnchor(&buggyClk, 10000, t0Ns, 0, 1);

    float prevFixed = danmakuClockSample(&fixedClk, t0Ns, 0.0f);
    float prevBuggy = danmakuClockSample(&buggyClk, t0Ns, 0.0f);
    double minFixedRate = 10.0, maxFixedRate = 0.0;
    double minBuggyRate = 10.0;

    int nextTickIdx = 1;
    for (int frame = 1; frame <= 90; frame++) {
        int64_t nowNs = t0Ns + (int64_t)frame * dtNs;
        // Worker stepped at tickStepNs = t0Ns + nextTickIdx * 50 ms, but published after
        // 35 ms lag on odd ticks (burst rasterization) and 0 ms on even ticks.
        int64_t stepNs = t0Ns + (int64_t)nextTickIdx * 50000000LL;
        int64_t lagNs = (nextTickIdx % 2 == 1) ? 35000000LL : 0LL;
        int64_t publishNs = stepNs + lagNs;
        if (nowNs >= publishNs) {
            int64_t stepTimelineMs = 10000 + (int64_t)nextTickIdx * 50LL;
            // Fixed S1: anchorMonoNs captured at step() time (stepNs)
            danmakuClockSetAnchor(&fixedClk, stepTimelineMs, stepNs, 0, 0);
            // Old buggy behavior: anchorMonoNs sampled at late publish time (publishNs)
            danmakuClockSetAnchor(&buggyClk, stepTimelineMs, publishNs, 0, 0);
            nextTickIdx++;
        }

        float curFixed = danmakuClockSample(&fixedClk, nowNs, (float)dtSec);
        float curBuggy = danmakuClockSample(&buggyClk, nowNs, (float)dtSec);
        double fixedRate = (double)(curFixed - prevFixed) / dtSec;
        double buggyRate = (double)(curBuggy - prevBuggy) / dtSec;
        if (fixedRate < minFixedRate) minFixedRate = fixedRate;
        if (fixedRate > maxFixedRate) maxFixedRate = fixedRate;
        if (buggyRate < minBuggyRate) minBuggyRate = buggyRate;
        prevFixed = curFixed;
        prevBuggy = curBuggy;
    }

    // With S1 fix: speed stays strictly steady at 1.00x (zero wobble despite 35 ms burst lag!)
    CHECK(minFixedRate >= 0.99);
    CHECK(maxFixedRate <= 1.01);
    CHECK_NEAR(prevFixed, 11.0f, 0.005f);
    // Contrast: late-sampled anchor dropped rate by > 10% (proving the exact S1 mechanism!)
    CHECK(minBuggyRate < 0.90);
}

static void testSubtitleDropLadderHigherPriorityThanDanmaku(void) {
    // 18-layer frame: 15 OTHER + 1 SUBTITLE + 2 DANMAKU -> drops BOTH DANMAKU first (16 left),
    // keeping SUBTITLE intact!
    int frame18[18];
    for (int i = 0; i < 15; i++) frame18[i] = OVERLAY_SLOT_OTHER;
    frame18[15] = OVERLAY_SLOT_DANMAKU;
    frame18[16] = OVERLAY_SLOT_DANMAKU;
    frame18[17] = OVERLAY_SLOT_SUBTITLE;
    int keep[24];
    int kept = overlayApplyLayerBudget(frame18, 18, 32, keep);
    CHECK(kept == 16);
    CHECK(keep[15] == 0 && keep[16] == 0); // danmaku dropped before subtitle
    CHECK(keep[17] == 1);                  // subtitle preserved!

    // 17-layer extreme frame: 16 OTHER + 1 SUBTITLE -> drops SUBTITLE only as last resort to hold <= 16
    int frame17[17];
    for (int i = 0; i < 16; i++) frame17[i] = OVERLAY_SLOT_OTHER;
    frame17[16] = OVERLAY_SLOT_SUBTITLE;
    kept = overlayApplyLayerBudget(frame17, 17, 32, keep);
    CHECK(kept == 16);
    CHECK(keep[16] == 0);
}

static void testSubtitleDepthTrackerMedianForwardOnlyAndCeilings(void) {
    SubtitleDepthTracker tr;
    subtitleDepthReset(&tr);

    // 1. §6.13 decoupling: subtitles ALWAYS sit at content + 0.10 deg regardless of danmaku float settings.
    // In 2D mode (content = 0), both floatAuto=1 and floatAuto=0 keep subtitle at 0.10 deg (~2.77 m)!
    float phi = -1.0f, pop = -1.0f;
    float dist = subtitleDepthStep(&tr, 1, 0, STEREO_SRC_AUTO, 0.40f, 1u, 1, 0, 0,
                                   3.0f, 0, 0.016f, &phi, &pop);
    CHECK_NEAR(phi, 0.10f, 1e-4f);
    CHECK_NEAR(dist, 2.77f, 0.02f);
    CHECK_NEAR(pop, 0.23f, 0.02f);

    subtitleDepthReset(&tr);
    dist = subtitleDepthStep(&tr, 1, 0, STEREO_SRC_AUTO, 0.40f, 1u, 0, 0, 0,
                             3.0f, 0, 0.016f, &phi, &pop);
    CHECK_NEAR(phi, 0.10f, 1e-4f);
    CHECK_NEAR(dist, 2.77f, 0.02f);
    CHECK_NEAR(pop, 0.23f, 0.02f);

    // 2. AI-3D mode cue #1 (T8-S3): 3 distinct depth maps reject single-map 0.80 deg outlier
    // WITH ZERO BACKWARD DEPTH HOP across all 3 permutations of {0.80, 0.20, 0.20} and {0.10, 0.50, 0.30}!
    const float perms[4][3] = {
        { 0.80f, 0.20f, 0.20f },
        { 0.20f, 0.80f, 0.20f },
        { 0.20f, 0.20f, 0.80f },
        { 0.10f, 0.50f, 0.30f },
    };
    const float expectedMedian[4] = { 0.20f, 0.20f, 0.20f, 0.30f };
    for (int p = 0; p < 4; p++) {
        subtitleDepthReset(&tr);
        float prevPhi = -1.0f;
        for (int s = 0; s < 3; s++) {
            for (int sub = 0; sub < 5; sub++) {
                dist = subtitleDepthStep(&tr, (uint32_t)(100 + p), 1, STEREO_SRC_AUTO,
                                         perms[p][s], (uint32_t)(s + 1), 1, 0, 0,
                                         3.0f, 0, 0.011f, &phi, &pop);
                if (prevPhi >= 0.0f) {
                    CHECK(phi >= prevPhi - 1e-5f); // strictly zero backward hop!
                }
                prevPhi = phi;
            }
        }
        // Finish 200 ms forward ease and verify final locked depth equals median + 0.10 deg
        dist = subtitleDepthStep(&tr, (uint32_t)(100 + p), 1, STEREO_SRC_AUTO,
                                 perms[p][2], 3u, 1, 0, 0, 3.0f, 0, 0.25f, &phi, &pop);
        CHECK(phi >= prevPhi - 1e-5f);
        CHECK_NEAR(phi, expectedMedian[p] + 0.10f, 1e-3f);
    }

    // Re-run canonical cue #1 {0.80, 0.20, 0.20} -> settles at 0.30 deg (~2.40 m)
    subtitleDepthReset(&tr);
    subtitleDepthStep(&tr, 1, 1, STEREO_SRC_AUTO, 0.80f, 1u, 1, 0, 0, 3.0f, 0, 0.011f, &phi, &pop);
    CHECK_NEAR(phi, 0.10f, 1e-3f); // sample 1 holds safe baseline 0.10 deg, never jumps to 0.90!
    subtitleDepthStep(&tr, 1, 1, STEREO_SRC_AUTO, 0.20f, 2u, 1, 0, 0, 3.0f, 0, 0.011f, &phi, &pop);
    subtitleDepthStep(&tr, 1, 1, STEREO_SRC_AUTO, 0.20f, 3u, 1, 0, 0, 3.0f, 0, 0.25f, &phi, &pop);
    dist = subtitleDepthStep(&tr, 1, 1, STEREO_SRC_AUTO, 0.20f, 3u, 1, 0, 0, 3.0f, 0, 0.011f, &phi, &pop);
    CHECK_NEAR(phi, 0.30f, 1e-3f);
    CHECK_NEAR(dist, 2.40f, 0.03f);
    CHECK_NEAR(pop, 3.0f - dist, 1e-3f);

    // 3. Forward-only during same cue #1 (S3): sudden foreground jump 0.20 -> 0.45 eases smoothly
    // over ~200 ms (NOT instant jump!), then settles at 0.55 deg; subsequent retreat 0.45 -> 0.05
    // stays at 0.55 deg (zero backward bounce!).
    subtitleDepthStep(&tr, 1, 1, STEREO_SRC_AUTO, 0.45f, 4u, 1, 0, 0, 3.0f, 0, 0.011f, &phi, &pop);
    CHECK(phi > 0.305f && phi < 0.45f); // easing, NOT an instant snap to 0.55!
    subtitleDepthStep(&tr, 1, 1, STEREO_SRC_AUTO, 0.45f, 4u, 1, 0, 0, 3.0f, 0, 0.22f, &phi, &pop);
    CHECK_NEAR(phi, 0.55f, 1e-3f);
    subtitleDepthStep(&tr, 1, 1, STEREO_SRC_AUTO, 0.05f, 5u, 1, 0, 0, 3.0f, 0, 0.011f, &phi, &pop);
    CHECK_NEAR(phi, 0.55f, 1e-3f);

    // 4. New cue #2 resets median & settles cleanly at shallower 0.10 + 0.10 = 0.20 deg
    subtitleDepthStep(&tr, 2, 1, STEREO_SRC_AUTO, 0.10f, 6u, 1, 0, 0, 3.0f, 0, 0.011f, &phi, &pop);
    subtitleDepthStep(&tr, 2, 1, STEREO_SRC_AUTO, 0.10f, 7u, 1, 0, 0, 3.0f, 0, 0.011f, &phi, &pop);
    subtitleDepthStep(&tr, 2, 1, STEREO_SRC_AUTO, 0.10f, 8u, 1, 0, 0, 3.0f, 0, 0.25f, &phi, &pop);
    CHECK_NEAR(phi, 0.20f, 1e-3f);

    // 5. Native SBS/OU mode uses 0.25 deg content depth floor -> 0.35 deg immediately on frame 1
    subtitleDepthReset(&tr);
    subtitleDepthStep(&tr, 3, 1, STEREO_SRC_SBS, 0.0f, 0u, 1, 0, 0, 3.0f, 0, 0.011f, &phi, &pop);
    CHECK_NEAR(phi, 0.35f, 1e-3f);

    // 6. §6.13 decoupling: changing danmaku float slider (+6) MUST NOT move subtitles!
    // Subtitle remains locked at content (0.25) + 0.10 = 0.35 deg.
    subtitleDepthStep(&tr, 3, 1, STEREO_SRC_SBS, 0.0f, 0u, 1, 6, 0, 3.0f, 1, 0.011f, &phi, &pop);
    subtitleDepthStep(&tr, 3, 1, STEREO_SRC_SBS, 0.0f, 0u, 1, 6, 0, 3.0f, 0, 0.05f, &phi, &pop);
    CHECK_NEAR(phi, 0.35f, 1e-3f);
    subtitleDepthStep(&tr, 3, 1, STEREO_SRC_SBS, 0.0f, 0u, 1, 6, 0, 3.0f, 0, 0.25f, &phi, &pop);
    CHECK_NEAR(phi, 0.35f, 1e-3f);

    // 7. Comfort ceilings hold across 2 m / 3 m / 5 m even under extreme disparity (3 maps)
    float distances[3] = { 2.0f, 3.0f, 5.0f };
    for (int i = 0; i < 3; i++) {
        subtitleDepthReset(&tr);
        subtitleDepthStep(&tr, 10 + i, 1, STEREO_SRC_AUTO, 0.95f, 1u, 1, 6, 0, distances[i], 0, 0.011f, &phi, &pop);
        subtitleDepthStep(&tr, 10 + i, 1, STEREO_SRC_AUTO, 0.95f, 2u, 1, 6, 0, distances[i], 0, 0.011f, &phi, &pop);
        dist = subtitleDepthStep(&tr, 10 + i, 1, STEREO_SRC_AUTO, 0.95f, 3u, 1, 6, 0,
                                 distances[i], 0, 0.25f, &phi, &pop);
        CHECK(phi <= OVERLAY_MAX_NEAR_PHI_DEG + 1e-4f);
        CHECK(phi <= overlayMaxPhiAtDistDeg(distances[i]) + 1e-4f);
        CHECK(dist >= OVERLAY_MIN_EYE_DIST_M - 1e-3f);
        CHECK(pop >= 0.0f && pop <= distances[i] - OVERLAY_MIN_EYE_DIST_M + 1e-3f);
    }
}

static void testSubtitleDepthSeqGatingAndForwardEaseS3(void) {
    // S3 + T8 regression: 90 Hz render loop calling subtitleDepthStep 5 times on the SAME depthSeq=10
    // (0.85 deg single-map outlier) must NOT duplicate the stale value into all 3 median slots AND
    // must NOT jump forward then hop backward!
    SubtitleDepthTracker tr;
    subtitleDepthReset(&tr);
    float phi = 0.0f, pop = 0.0f;
    float prevPhi = 0.0f;

    for (int f = 0; f < 5; f++) {
        subtitleDepthStep(&tr, 1, 1, STEREO_SRC_AUTO, 0.85f, 10u, 1, 0, 0,
                          3.0f, 0, 0.011f, &phi, &pop);
        CHECK_NEAR(phi, 0.10f, 1e-3f); // holds baseline, zero outlier spike!
        prevPhi = phi;
    }
    CHECK(tr.sampleCount == 1);

    // Depth maps 11 and 12 arrive with real depth 0.15 deg -> min(0.85,0.15)=0.15, median=0.15 -> eases forward to 0.25 deg!
    subtitleDepthStep(&tr, 1, 1, STEREO_SRC_AUTO, 0.15f, 11u, 1, 0, 0, 3.0f, 0, 0.011f, &phi, &pop);
    CHECK(tr.sampleCount == 2);
    CHECK(phi >= prevPhi - 1e-5f);
    prevPhi = phi;
    subtitleDepthStep(&tr, 1, 1, STEREO_SRC_AUTO, 0.15f, 12u, 1, 0, 0, 3.0f, 0, 0.25f, &phi, &pop);
    CHECK(tr.sampleCount == 3);
    CHECK(phi >= prevPhi - 1e-5f);
    CHECK_NEAR(phi, 0.25f, 1e-3f);

    // Settled cue forward move on depthSeq=13 (0.50 -> target 0.60): must ease smoothly over 200 ms
    // and never retreat even if depthSeq=14 drops to 0.05 mid-ease!
    subtitleDepthStep(&tr, 1, 1, STEREO_SRC_AUTO, 0.50f, 13u, 1, 0, 0, 3.0f, 0, 0.02f, &phi, &pop);
    float after20ms = phi;
    CHECK(after20ms > 0.26f && after20ms < 0.50f);
    subtitleDepthStep(&tr, 1, 1, STEREO_SRC_AUTO, 0.05f, 14u, 1, 0, 0, 3.0f, 0, 0.06f, &phi, &pop);
    CHECK(phi > after20ms && phi < 0.59f); // keeps advancing toward 0.60 despite retreat
    subtitleDepthStep(&tr, 1, 1, STEREO_SRC_AUTO, 0.05f, 14u, 1, 0, 0, 3.0f, 0, 0.20f, &phi, &pop);
    CHECK_NEAR(phi, 0.60f, 1e-3f);         // finishes cleanly at 0.60
}

static void testSubtitleFloorStabilisedAgainstHeadBobS4(void) {
    // S4 regression: under -16 deg floor clamp (giant screen vFov=56, center=0 -> effPos=12 deg),
    // oscillating head elevation by +/- 2.0 deg across 60 frames must cause ZERO drift on screen!
    SubtitleAvoidanceState av;
    subtitleAvoidanceReset(&av);
    float vTop0 = 0.0f, vBot0 = 0.0f, effPos0 = 0.0f;
    overlayStepSubtitlePlacement(&av, 80.0f, 56.0f, 0.0f, 2.0f, 4.0f,
                                 0, 0.0f, 0.0f, 0, 0.016f, &vTop0, &vBot0, &effPos0);
    CHECK_NEAR(effPos0, 12.0f, 1e-3f);
    CHECK(av.floorClamped == 1);

    for (int f = 0; f < 60; f++) {
        float bobElev = (f % 2 == 0) ? 2.0f : -2.0f;
        float vTop = 0.0f, vBot = 0.0f, effPos = 0.0f;
        overlayStepSubtitlePlacement(&av, 80.0f, 56.0f, bobElev, 2.0f, 4.0f,
                                     0, 0.0f, 0.0f, 0, 0.016f, &vTop, &vBot, &effPos);
        CHECK_NEAR(effPos, effPos0, 1e-4f);
        CHECK_NEAR(vBot, vBot0, 1e-4f);
        CHECK_NEAR(vTop, vTop0, 1e-4f);
    }

    // Real G1 screen drag up by +15 deg (centerElev=+15 -> rawBot=-13 -> natural=-11 > -15 hyst):
    // clamp releases and eases smoothly over ~200 ms back down to user pos 2.0 deg!
    float vTopMid = 0.0f, vBotMid = 0.0f, effPosMid = 0.0f;
    overlayStepSubtitlePlacement(&av, 80.0f, 56.0f, 15.0f, 2.0f, 4.0f,
                                 0, 0.0f, 0.0f, 0, 0.05f, &vTopMid, &vBotMid, &effPosMid);
    CHECK(av.floorClamped == 0);
    CHECK(effPosMid > 2.5f && effPosMid < 11.5f); // smooth mid-ease, not instant snap
    float vTopEnd = 0.0f, vBotEnd = 0.0f, effPosEnd = 0.0f;
    overlayStepSubtitlePlacement(&av, 80.0f, 56.0f, 15.0f, 2.0f, 4.0f,
                                 0, 0.0f, 0.0f, 0, 0.25f, &vTopEnd, &vBotEnd, &effPosEnd);
    CHECK_NEAR(effPosEnd, 2.0f, 1e-3f);

    // T8-S4: pinned-palette avoidance compares against the EXACT same stabilised elevation base!
    // When head bobs +/- 2.0 deg within the 2.5 deg deadband, both screenCenterElevDeg AND
    // occluder elevations shift together -> 0.000 deg mismatch in avoidance lift!
    subtitleAvoidanceReset(&av);
    float vt = 0.0f, vb = 0.0f, ep = 0.0f;
    overlayStepSubtitlePlacement(&av, 50.0f, 28.0f, 0.0f, 2.0f, 4.0f,
                                 1, -7.0f, -15.0f, 1, 0.25f, &vt, &vb, &ep);
    CHECK(av.avoiding == 1);
    CHECK_NEAR(ep, 8.0f, 1e-3f);
    for (int f = 0; f < 60; f++) {
        float bob = (f % 2 == 0) ? 2.0f : -2.0f;
        overlayStepSubtitlePlacement(&av, 50.0f, 28.0f, bob, 2.0f, 4.0f,
                                     1, -7.0f + bob, -15.0f + bob, 1, 0.016f, &vt, &vb, &ep);
        CHECK(av.avoiding == 1);
        CHECK_NEAR(ep, 8.0f, 1e-4f); // zero drift under +/-2 deg head bob!
    }

    // T8-S4 boundary: pinned palette sits 0.5 deg BELOW subtitle band (-12.5 vs -12.0).
    // Head bob of +2.0 deg shifts raw occluder top to -10.5 deg, but in stabilised frame it
    // stays -12.5 deg -> MUST NOT falsely trigger avoidance!
    subtitleAvoidanceReset(&av);
    overlayStepSubtitlePlacement(&av, 50.0f, 28.0f, 0.0f, 2.0f, 4.0f,
                                 1, -12.5f, -20.0f, 1, 0.016f, &vt, &vb, &ep);
    CHECK(av.avoiding == 0);
    CHECK_NEAR(ep, 2.0f, 1e-3f);
    overlayStepSubtitlePlacement(&av, 50.0f, 28.0f, 2.0f, 2.0f, 4.0f,
                                 1, -10.5f, -18.0f, 1, 0.25f, &vt, &vb, &ep);
    CHECK(av.avoiding == 0);
    CHECK_NEAR(ep, 2.0f, 1e-4f);
}

static void testSubtitlePlacementAndPinnedPaletteAvoidance(void) {
    SubtitleAvoidanceState av;
    subtitleAvoidanceReset(&av);

    // 1. Standard placement: screen vertical span [-14, +14] (vFov=28, centerElev=0),
    // userPosDeg = 2.0 deg -> baseBotElev = -14 + 2 = -12 deg (> -16 deg floor), effPos = 2.0 deg
    float vTop = 0.0f, vBot = 0.0f, effPos = 0.0f;
    overlayStepSubtitlePlacement(&av, 50.0f, 28.0f, 0.0f, 2.0f, 4.0f,
                                 0, 0.0f, 0.0f, 0, 0.016f, &vTop, &vBot, &effPos);
    CHECK_NEAR(effPos, 2.0f, 1e-3f);
    CHECK(av.avoiding == 0);

    // 2. Eye-level lower floor clamp (-16 deg): giant screen bottom at -28 deg (vFov=56, center=0)
    // -> natural baseBotElev = -28 + 2 = -26 deg -> clamped UP to -16 deg (effPos = 12.0 deg)!
    subtitleAvoidanceReset(&av);
    overlayStepSubtitlePlacement(&av, 80.0f, 56.0f, 0.0f, 2.0f, 4.0f,
                                 0, 0.0f, 0.0f, 0, 0.016f, &vTop, &vBot, &effPos);
    CHECK_NEAR(effPos, 12.0f, 1e-3f);

    // 3. Hand-mounted palette (occluderActive = 0) NEVER pushes subtitle up
    subtitleAvoidanceReset(&av);
    overlayStepSubtitlePlacement(&av, 50.0f, 28.0f, 0.0f, 2.0f, 4.0f,
                                 0, -5.0f, -15.0f, 1, 0.016f, &vTop, &vBot, &effPos);
    CHECK_NEAR(effPos, 2.0f, 1e-3f);
    CHECK(av.avoiding == 0);

    // 4. Pinned palette overlaps natural band [-12, -8] with occluder [-15, -7] and horiz overlap=1:
    // target bottom = -7 + 1.0 (margin) = -6 deg (lift = +6 deg -> effPos = 8.0 deg); eases over 200 ms!
    overlayStepSubtitlePlacement(&av, 50.0f, 28.0f, 0.0f, 2.0f, 4.0f,
                                 1, -7.0f, -15.0f, 1, 0.05f, &vTop, &vBot, &effPos);
    CHECK(av.avoiding == 1);
    CHECK(effPos > 2.1f && effPos < 7.9f); // mid-ease
    overlayStepSubtitlePlacement(&av, 50.0f, 28.0f, 0.0f, 2.0f, 4.0f,
                                 1, -7.0f, -15.0f, 1, 0.25f, &vTop, &vBot, &effPos);
    CHECK_NEAR(effPos, 8.0f, 1e-3f);       // settled at -6 deg (-14 + 8 = -6)

    // 5. Hysteresis (1.0 deg): moving occluder top down to -12.5 deg (0.5 deg below baseBotElev -12.0,
    // inside 1.0 deg hysteresis band) keeps avoiding without flapping!
    overlayStepSubtitlePlacement(&av, 50.0f, 28.0f, 0.0f, 2.0f, 4.0f,
                                 1, -12.5f, -20.0f, 1, 0.016f, &vTop, &vBot, &effPos);
    CHECK(av.avoiding == 1);

    // 6. Moving occluder top down to -13.5 deg (> 1.0 deg clear below baseBotElev -12.0 deg)
    // releases avoidance and eases cleanly back to natural effPos = 2.0 deg!
    overlayStepSubtitlePlacement(&av, 50.0f, 28.0f, 0.0f, 2.0f, 4.0f,
                                 1, -13.5f, -20.0f, 1, 0.25f, &vTop, &vBot, &effPos);
    CHECK(av.avoiding == 0);
    CHECK_NEAR(effPos, 2.0f, 1e-3f);
}

static void testG5aPercentageDepthModelAndThreeStepClamp(void) {
    OverlayDepthLayers dl;

    // 1. Default 3 m screen, f = 35%, s = 10% (medium spread), 2D content (0 deg):
    //    far = 25% -> 2.25 m, mid = 35% -> 1.95 m, near = 45% -> 1.65 m (all inside 1.50 m & 1.5 deg!)
    overlayComputeDepthLayersPct(0.0f, 1, 35.0f, 10.0f, 3.0f, DANMAKU_POS_CROSS, 0, &dl);
    CHECK_NEAR(dl.farPct, 25.0f, 1e-3f);
    CHECK_NEAR(dl.midPct, 35.0f, 1e-3f);
    CHECK_NEAR(dl.nearPct, 45.0f, 1e-3f);
    CHECK_NEAR(dl.farDistM, 2.25f, 0.01f);
    CHECK_NEAR(dl.midDistM, 1.95f, 0.01f);
    CHECK_NEAR(dl.nearDistM, 1.65f, 0.01f);
    CHECK(dl.clampedByDist == 0);
    CHECK(dl.clampedByInside == 0);

    // 2. 5 m screen, f = 35%, s = 10%: far 3.75 m, mid 3.25 m, near 2.75 m (never clamped)
    overlayComputeDepthLayersPct(0.0f, 1, 35.0f, 10.0f, 5.0f, DANMAKU_POS_CROSS, 0, &dl);
    CHECK_NEAR(dl.farDistM, 3.75f, 0.01f);
    CHECK_NEAR(dl.midDistM, 3.25f, 0.01f);
    CHECK_NEAR(dl.nearDistM, 2.75f, 0.01f);
    CHECK(dl.clampedByDist == 0);

    // 3. 2 m screen: 1.50 m floor gives maxFloatPct = 25.0%.
    //    With f = 35%, s = 10% -> step 1 halves s to 5% (near 40% > 25%),
    //    step 2 pushes all 3 back keeping s = 5% -> near = 25% (1.50 m), mid = 20% (1.60 m), far = 15% (1.70 m)!
    CHECK_NEAR(overlayMaxFloatPctAtDist(2.0f), 25.0f, 1e-2f);
    overlayComputeDepthLayersPct(0.0f, 1, 35.0f, 10.0f, 2.0f, DANMAKU_POS_CROSS, 0, &dl);
    CHECK(dl.clampedByDist == 1);
    CHECK_NEAR(dl.appliedSpreadPct, 5.0f, 1e-2f);
    CHECK_NEAR(dl.nearPct, 25.0f, 1e-2f);
    CHECK_NEAR(dl.midPct, 20.0f, 1e-2f);
    CHECK_NEAR(dl.farPct, 15.0f, 1e-2f);
    CHECK_NEAR(dl.nearDistM, 1.50f, 1e-2f);

    // 4. Step 3 extreme clamp: D = 1.56 m -> maxFloatPct = 3.85% (< 2 * 5% halved spread):
    //    stacks all 3 at ceiling (s = 0), nearDistM >= 1.50 m!
    overlayComputeDepthLayersPct(0.0f, 1, 35.0f, 10.0f, 1.56f, DANMAKU_POS_CROSS, 0, &dl);
    CHECK(dl.clampedByDist == 1);
    CHECK_NEAR(dl.appliedSpreadPct, 0.0f, 1e-3f);
    CHECK_NEAR(dl.farPct, dl.nearPct, 1e-3f);
    CHECK(dl.nearDistM >= OVERLAY_MIN_EYE_DIST_M - 1e-3f);

    // 5. INSIDE cap: f = 35%, s = 10% -> clamped to f = 10%, s = 5% (clampedByInside = 1);
    //    debugLiftInsideCap = 1 lifts it back to 35% / 10%!
    overlayComputeDepthLayersPct(0.0f, 1, 35.0f, 10.0f, 3.0f, DANMAKU_POS_INSIDE, 0, &dl);
    CHECK(dl.clampedByInside == 1);
    CHECK_NEAR(dl.midPct, 10.0f, 1e-2f);
    CHECK_NEAR(dl.appliedSpreadPct, 5.0f, 1e-2f);
    CHECK_NEAR(dl.farPct, 5.0f, 1e-2f);
    CHECK_NEAR(dl.nearPct, 15.0f, 1e-2f);

    overlayComputeDepthLayersPct(0.0f, 1, 35.0f, 10.0f, 3.0f, DANMAKU_POS_INSIDE, 1, &dl);
    CHECK(dl.clampedByInside == 0);
    CHECK_NEAR(dl.midPct, 35.0f, 1e-2f);
    CHECK_NEAR(dl.appliedSpreadPct, 10.0f, 1e-2f);

    // 6. Auto content push (+0.15 deg): when contentPhi = 0.50 deg at 3 m, far MUST sit >= 0.65 deg!
    overlayComputeDepthLayersPct(0.50f, 1, 20.0f, 5.0f, 3.0f, DANMAKU_POS_CROSS, 0, &dl);
    CHECK(dl.farPhiDeg >= 0.65f - 1e-3f);
    CHECK(dl.nearDistM >= OVERLAY_MIN_EYE_DIST_M - 1e-3f);
    CHECK(dl.nearPhiDeg <= OVERLAY_MAX_NEAR_PHI_DEG + 1e-3f);

    // 7. Manual mode (floatAuto = 0) ignores contentPhi push even at 0% (flat on screen)
    overlayComputeDepthLayersPct(0.50f, 0, 0.0f, 0.0f, 3.0f, DANMAKU_POS_CROSS, 0, &dl);
    CHECK_NEAR(dl.midPhiDeg, 0.0f, 1e-4f);
    CHECK_NEAR(dl.midDistM, 3.0f, 1e-4f);
}

static void testG5aDanmakuZoneLayoutNarrowingAndFallbacks(void) {
    OverlayDanmakuZoneConfig cfg;
    OverlayDanmakuZoneLayout lay;

    // 1. Default 50 deg flat screen at 3 m (V = 28.125 deg), CROSS, e = 10 deg, HALF
    memset(&cfg, 0, sizeof(cfg));
    cfg.requestedPos = DANMAKU_POS_CROSS;
    cfg.screenFovDeg = 50.0f;
    cfg.screenVFovDeg = 28.125f;
    cfg.screenCenterElevDeg = 0.0f;
    cfg.screenDistM = 3.0f;
    cfg.cylinderSupported = 1;
    cfg.roomOn = 0;
    cfg.area = 1; // HALF
    cfg.fontDeg = 1.4f;
    cfg.requestedOverhangDeg = 10.0f;
    cfg.requestedGapDeg = 1.0f;
    cfg.requestedRows = 3;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_CROSS);
    CHECK_NEAR(lay.widthDeg, 70.0f, 1e-2f);
    CHECK_NEAR(lay.overhangDeg, 10.0f, 1e-2f);
    CHECK(lay.isViewerCylinder == 1); // 70 > 50 + 10
    CHECK_NEAR(lay.featherDeg, OVERLAY_CROSS_FEATHER_DEG, 1e-3f);
    CHECK_NEAR(lay.picOverlapTopFrac, 0.0f, 1e-3f);
    CHECK_NEAR(lay.picOverlapBotFrac, 0.5f, 1e-2f);
    CHECK(lay.picU0 > 0.10f && lay.picU1 < 0.90f);
    CHECK(lay.texW <= DANMAKU_TEX_W && lay.texH <= DANMAKU_TEX_H);

    // 2. Narrow CROSS overhang = 4 deg -> W = 58 <= S + 10 -> isViewerCylinder == 0
    cfg.requestedOverhangDeg = 4.0f;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK_NEAR(lay.widthDeg, 58.0f, 1e-2f);
    CHECK(lay.isViewerCylinder == 0);

    // 3. ABOVE default (e = 4 deg, gap = +1.0 deg, R = 3): zero picture overlap!
    cfg.requestedPos = DANMAKU_POS_ABOVE;
    cfg.requestedOverhangDeg = 4.0f;
    cfg.requestedGapDeg = 1.0f;
    cfg.requestedRows = 3;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_ABOVE);
    CHECK_NEAR(lay.picOverlapBotFrac, 0.0f, 1e-4f);
    CHECK(lay.picU0 > lay.picU1); // no picture cutout
    CHECK(lay.botElevDeg > 14.5f && lay.topElevDeg <= OVERLAY_ABOVE_MAX_TOP_DEG + 1e-3f);
    CHECK(lay.rows == 3);

    // 4. A5: Negative requested gap (-2.0 deg) is clamped to >= +1.0 deg: strip NEVER overlaps picture!
    cfg.requestedGapDeg = -2.0f;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_ABOVE);
    CHECK_NEAR(lay.gapDeg, OVERLAY_STRIP_MIN_GAP_DEG, 1e-4f);
    CHECK_NEAR(lay.picOverlapBotFrac, 0.0f, 1e-4f);
    CHECK(lay.picU0 > lay.picU1);

    // 5. A5/A6: Elevated giant 80 deg screen (V = 45 deg, elev = +28 deg, top = +50.5 deg):
    //    only 4.5 deg left below +55 deg -> reduces rows (5 -> 1) while keeping gap >= 1 deg!
    cfg.screenFovDeg = 80.0f;
    cfg.screenVFovDeg = 45.0f;
    cfg.screenCenterElevDeg = 28.0f;
    cfg.requestedGapDeg = 2.0f;
    cfg.requestedRows = 5;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_ABOVE);
    CHECK(lay.topElevDeg + cfg.screenCenterElevDeg <= OVERLAY_ABOVE_MAX_TOP_DEG + 1e-2f);
    CHECK((lay.clampMask & DANMAKU_CLAMP_TOP_LIMIT) != 0);
    CHECK(lay.rows < 5);
    CHECK(lay.gapDeg >= OVERLAY_STRIP_MIN_GAP_DEG - 1e-4f);
    CHECK_NEAR(lay.picOverlapBotFrac, 0.0f, 1e-4f);

    // 6. A5/A6: BELOW on low giant 80 deg screen (elev = -26 deg, bot = -48.5 deg): cannot fit even
    //    1 row + 1 deg gap above -50 deg -> temporarily falls back to ABOVE with DANMAKU_CLAMP_FALLBACK_ABOVE!
    cfg.requestedPos = DANMAKU_POS_BELOW;
    cfg.screenCenterElevDeg = -26.0f;
    cfg.requestedGapDeg = 1.0f;
    cfg.requestedRows = 3;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_ABOVE);
    CHECK((lay.clampMask & DANMAKU_CLAMP_FALLBACK_ABOVE) != 0);
    CHECK_NEAR(lay.picOverlapBotFrac, 0.0f, 1e-4f);
    cfg.screenCenterElevDeg = 0.0f;

    // 7. BELOW on normal 50 deg screen (V = 28.125 deg, bot = -14.06 deg): fits cleanly & yields bar/toast!
    cfg.screenFovDeg = 50.0f;
    cfg.screenVFovDeg = 28.125f;
    cfg.requestedPos = DANMAKU_POS_BELOW;
    cfg.requestedGapDeg = 1.0f;
    cfg.requestedRows = 3;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_BELOW);
    CHECK(lay.botElevDeg >= OVERLAY_BELOW_MIN_BOT_DEG - 1e-2f);
    CHECK_NEAR(lay.picOverlapBotFrac, 0.0f, 1e-4f);
    float yieldV = overlayComputeControlBarYieldVFrac(1, lay.effectivePos, lay.botElevDeg,
                                                     50.0f, 28.125f, 0.0f);
    CHECK(yieldV > 0.15f);
    float toastDrop = overlayComputeToastDropDeg(1, lay.effectivePos, lay.botElevDeg, 18.0f);
    CHECK(toastDrop > 21.0f && toastDrop <= 26.0f + 1e-3f);
    // CROSS never yields bar or toast
    CHECK_NEAR(overlayComputeControlBarYieldVFrac(1, DANMAKU_POS_CROSS, lay.botElevDeg,
                                                  50.0f, 28.125f, 0.0f), 0.0f, 1e-5f);
    CHECK_NEAR(overlayComputeToastDropDeg(1, DANMAKU_POS_CROSS, lay.botElevDeg, 18.0f), 18.0f, 1e-4f);

    // 8a. !cylinderSupported on 50 deg screen (50 + 8 <= 60): stays CROSS flat quad capped at 60 deg
    cfg.requestedPos = DANMAKU_POS_CROSS;
    cfg.cylinderSupported = 0;
    cfg.requestedOverhangDeg = 10.0f;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_CROSS);
    CHECK((lay.clampMask & DANMAKU_CLAMP_NO_CYL) != 0);
    CHECK(lay.isViewerCylinder == 0);
    CHECK_NEAR(lay.widthDeg, 60.0f, 1e-2f);

    // 8b. !cylinderSupported on 62 deg screen (62 + 8 > 60): falls back to INSIDE with DANMAKU_CLAMP_NO_CYL
    cfg.screenFovDeg = 62.0f;
    cfg.screenVFovDeg = 62.0f * (9.0f / 16.0f);
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_INSIDE);
    CHECK((lay.clampMask & DANMAKU_CLAMP_NO_CYL) != 0);
    CHECK(lay.isViewerCylinder == 0);
    CHECK_NEAR(lay.widthDeg, 62.0f, 1e-2f);
    cfg.screenFovDeg = 50.0f;
    cfg.screenVFovDeg = 28.125f;

    // 9. B7: In-room mode keeps cylinder layers for CROSS (no false collapse to 60 deg / INSIDE),
    //    and applies roomMaxWidthDeg cap ONLY to widened ABOVE/BELOW strip ends!
    cfg.cylinderSupported = 1;
    cfg.roomOn = 1;
    cfg.roomMaxWidthDeg = 60.0f;
    cfg.requestedPos = DANMAKU_POS_CROSS;
    cfg.requestedOverhangDeg = 10.0f;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_CROSS);
    CHECK_NEAR(lay.widthDeg, 70.0f, 1e-2f);
    CHECK((lay.clampMask & DANMAKU_CLAMP_ROOM_WIDTH) == 0);
    CHECK(lay.isViewerCylinder == 1);

    // ABOVE strip in same 60 deg room wall IS capped to 60 deg with DANMAKU_CLAMP_ROOM_WIDTH!
    cfg.requestedPos = DANMAKU_POS_ABOVE;
    cfg.requestedOverhangDeg = 15.0f; // wants 80 deg
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_ABOVE);
    CHECK_NEAR(lay.widthDeg, 60.0f, 1e-2f);
    CHECK((lay.clampMask & DANMAKU_CLAMP_ROOM_WIDTH) != 0);
    CHECK_NEAR(lay.minWidthDeg, 58.0f, 1e-2f); // S + 8 deg minimum strip width!
}

static void testG5aZoneSurfaceBackingDirectDragAndShadowLadder(void) {
    // 1. Viewer-centred cylinder at real midDistM = 1.95 m
    XrPosef screen = identityPose(0.0f, 0.0f, -3.0f);
    float sw = screenFlatWidth(50.0f, 3.0f);
    float sh = sw * (9.0f / 16.0f);
    OverlayDanmakuZoneConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.requestedPos = DANMAKU_POS_CROSS;
    cfg.screenFovDeg = 50.0f;
    cfg.screenVFovDeg = 28.125f;
    cfg.screenDistM = 3.0f;
    cfg.cylinderSupported = 1;
    cfg.area = 1;
    cfg.fontDeg = 1.4f;
    cfg.requestedOverhangDeg = 10.0f;
    OverlayDanmakuZoneLayout lay;
    overlayResolveDanmakuZone(&cfg, &lay);

    OverlaySurfaceGeom surf;
    CHECK(overlayComputeDanmakuZoneSurface(screen, sw, sh, 0.0f, 0, 1, 0,
                                           3.0f, 0.0f, 1.95f, &lay, &surf) == 1);
    CHECK(surf.useCylinder == 1);
    CHECK_NEAR(surf.radius, 1.95f, 1e-3f);
    CHECK_NEAR(surf.centralAngle, 70.0f * (float)M_PI / 180.0f, 1e-3f);

    // 2. Off-picture soft dark backing opacity & 300 ms ease (§6.13)
    CHECK_NEAR(overlayComputeBackingTargetAlpha(DANMAKU_BACKING_AUTO, 0, 0.0f), 0.40f, 1e-4f);
    CHECK_NEAR(overlayComputeBackingTargetAlpha(DANMAKU_BACKING_AUTO, 0, 0.58f), 0.0f, 1e-4f);
    CHECK_NEAR(overlayComputeBackingTargetAlpha(DANMAKU_BACKING_AUTO, 1, 0.0f), 0.0f, 1e-4f);
    CHECK_NEAR(overlayComputeBackingTargetAlpha(DANMAKU_BACKING_OFF, 0, 0.0f), 0.0f, 1e-4f);
    CHECK_NEAR(overlayComputeBackingTargetAlpha(DANMAKU_BACKING_ON, 1, 0.58f), 0.40f, 1e-4f);
    float midAlpha = overlayStepBackingAlpha(0.0f, 0.40f, 0.15f);
    CHECK(midAlpha > 0.15f && midAlpha < 0.25f);
    CHECK_NEAR(overlayStepBackingAlpha(midAlpha, 0.40f, 0.20f), 0.40f, 1e-4f);

    // 3. Direct ray hit test: picture center MUST BE EXCLUDED, right overhang (+30 deg yaw, +7 deg pitch) HITS!
    XrPosef aimCenter = identityPose(0.0f, 0.0f, 0.0f);
    Vec3 xAxis = { 1.0f, 0.0f, 0.0f };
    Vec3 yAxis = { 0.0f, 1.0f, 0.0f };
    aimCenter.orientation = axisAngleQuat(xAxis, 7.0f * (float)M_PI / 180.0f);
    float hu = 0.0f, hv = 0.0f;
    Vec3 hWorld = { 0.0f, 0.0f, 0.0f };
    CHECK(overlayDanmakuZoneRayHit(aimCenter, &surf, &lay, 0, &hu, &hv, &hWorld) == 0); // inside picture!

    XrPosef aimOverhang = identityPose(0.0f, 0.0f, 0.0f);
    aimOverhang.orientation = quatMul(axisAngleQuat(yAxis, -30.0f * (float)M_PI / 180.0f),
                                      axisAngleQuat(xAxis, 7.0f * (float)M_PI / 180.0f));
    CHECK(overlayDanmakuZoneRayHit(aimOverhang, &surf, &lay, 0, &hu, &hv, &hWorld) == 1);
    CHECK(hu > lay.picU1 && hu <= 1.0f);

    // 4. Direct drag state machine: grip widens overhang + stick Y steps rows + B undoes & consumes B!
    DanmakuZoneDragState ds;
    danmakuZoneDragInit(&ds);
    DanmakuZoneDragInput din;
    DanmakuZoneDragOutput dout;
    memset(&din, 0, sizeof(din));
    cfg.requestedPos = DANMAKU_POS_ABOVE;
    cfg.requestedOverhangDeg = 4.0f;
    cfg.requestedGapDeg = 1.0f;
    cfg.requestedRows = 3;
    overlayResolveDanmakuZone(&cfg, &din.layout);
    din.eligible = 1;
    din.triggerAdjustEnabled = 1;
    din.rayHitsOffPictureZone = 1;
    din.curOverhangDeg = 4.0f;
    din.curGapDeg = 1.0f;
    din.curRows = 3;
    din.nowNs = 1000000000LL;
    din.dt = 0.016f;
    din.aimElevDeg = 18.0f;

    // Hover frame
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK(dout.hover == 1 && dout.active == 0 && dout.claimRay == 1);

    // Press grip -> starts drag
    din.nowNs += 16000000LL;
    din.gripDown = 1;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK(dout.active == 1 && dout.started == 1);

    // Push stick X right for 0.5 s + raise aim by +2 deg -> widens overhang & raises gap
    din.nowNs += 500000000LL;
    din.dt = 0.5f;
    din.rStickX = 1.0f;
    din.rStickY = 0.0f;
    din.aimElevDeg = 20.0f;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK(dout.active == 1);
    CHECK(dout.overhangDeg > 4.5f);
    CHECK(dout.gapDeg > 2.5f);

    // Next frame: flick stick Y up (dominant Y axis) -> +1 row
    din.nowNs += 16000000LL;
    din.dt = 0.016f;
    din.rStickX = 0.0f;
    din.rStickY = 0.8f;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK(dout.active == 1);
    CHECK(dout.rows == 4);

    // Press B mid-drag -> undoes ALL changes AND consumes B so palette/exit never see it!
    din.nowNs += 16000000LL;
    din.dt = 0.016f;
    din.btnB = 1;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK(dout.active == 0 && dout.undone == 1 && dout.consumeB == 1);
    CHECK_NEAR(dout.overhangDeg, 4.0f, 1e-3f);
    CHECK_NEAR(dout.gapDeg, 1.0f, 1e-3f);
    CHECK(dout.rows == 3);

    // 5. Shadow layer drops BEFORE danmaku in the 16-layer drop ladder
    int frame17[17];
    for (int i = 0; i < 14; i++) frame17[i] = OVERLAY_SLOT_OTHER;
    frame17[14] = OVERLAY_SLOT_DANMAKU_SHADOW;
    frame17[15] = OVERLAY_SLOT_DANMAKU;
    frame17[16] = OVERLAY_SLOT_DANMAKU;
    int keep[24];
    int kept = overlayApplyLayerBudget(frame17, 17, 16, keep);
    CHECK(kept == 16);
    CHECK(keep[14] == 0);                 // shadow dropped first
    CHECK(keep[15] == 1 && keep[16] == 1); // danmaku eyes preserved!
}

// A2 + F3: Shared golden table at horizon (elev=0) plus F3 bidirectional elevation fallback
// when the screen is placed high (+10/+30 deg -> ABOVE falls back to BELOW) or low (-10 deg -> BELOW falls back to ABOVE).
static void testA2ZoneElevationLimitsAndF3BidirectionalFallback(void) {
    FILE* fp = fopen("../resources/a2_zone_expected.csv", "r");
    CHECK(fp != NULL);
    if (fp == NULL) {
        return;
    }
    char line[256];
    int rowsChecked = 0;
    while (fgets(line, sizeof(line), fp) != NULL) {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') {
            continue;
        }
        int pos = 0, area = 0, reqRows = 0, expEffPos = 0, expTracks = 0, expClamp = 0;
        float S = 0.0f, V = 0.0f, font = 0.0f, reqOvh = 0.0f, reqGap = 0.0f;
        float expTop = 0.0f, expBot = 0.0f, expWidth = 0.0f;
        int parsed = sscanf(line, "%d,%f,%f,%d,%f,%f,%f,%d,%d,%f,%f,%d,%f,%d",
                            &pos, &S, &V, &area, &font, &reqOvh, &reqGap, &reqRows,
                            &expEffPos, &expTop, &expBot, &expTracks, &expWidth, &expClamp);
        CHECK(parsed == 14);
        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = pos;
        cfg.screenFovDeg = S;
        cfg.screenVFovDeg = V;
        cfg.screenCenterElevDeg = 0.0f;
        cfg.screenDistM = 3.0f;
        cfg.cylinderSupported = 1;
        cfg.area = area;
        cfg.fontDeg = font;
        cfg.requestedOverhangDeg = reqOvh;
        cfg.requestedGapDeg = reqGap;
        cfg.requestedRows = reqRows;

        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        CHECK(lay.effectivePos == expEffPos);
        CHECK_NEAR(lay.topElevDeg, expTop, 1e-3f);
        CHECK_NEAR(lay.botElevDeg, expBot, 1e-3f);
        CHECK(lay.trackCount == expTracks);
        CHECK_NEAR(lay.widthDeg, expWidth, 1e-3f);
        CHECK(lay.clampMask == expClamp);
        rowsChecked++;
    }
    fclose(fp);
    CHECK(rowsChecked == 4);

    // F3: Invalid/unset pos defaults to ABOVE, strip default overhang is S+20 deg (overhang=10 deg)
    CHECK_NEAR(OVERLAY_STRIP_DEFAULT_OVERHANG_DEG, 10.0f, 1e-4f);
    OverlayDanmakuZoneConfig f3;
    memset(&f3, 0, sizeof(f3));
    f3.requestedPos = -1;
    f3.screenFovDeg = 50.0f;
    f3.screenVFovDeg = 28.125f;
    f3.screenDistM = 3.0f;
    f3.cylinderSupported = 1;
    f3.fontDeg = 1.4f;
    f3.requestedOverhangDeg = OVERLAY_STRIP_DEFAULT_OVERHANG_DEG;
    f3.requestedGapDeg = OVERLAY_STRIP_DEFAULT_GAP_DEG;
    f3.requestedRows = OVERLAY_STRIP_DEFAULT_ROWS;
    OverlayDanmakuZoneLayout flay;
    overlayResolveDanmakuZone(&f3, &flay);
    CHECK(flay.effectivePos == DANMAKU_POS_ABOVE);
    CHECK_NEAR(flay.widthDeg, 70.0f, 1e-2f);
    CHECK(flay.rows == 3);
    CHECK_NEAR(flay.picOverlapBotFrac, 0.0f, 1e-4f);

    // F3 + A5/A6: High screen (elev = +38 deg, top = +52.06 deg) -> ABOVE lacks room below +55 deg
    // for even 1 row + 1 deg gap -> falls back to BELOW!
    f3.requestedPos = DANMAKU_POS_ABOVE;
    f3.screenCenterElevDeg = 38.0f;
    overlayResolveDanmakuZone(&f3, &flay);
    CHECK(flay.effectivePos == DANMAKU_POS_BELOW);
    CHECK((flay.clampMask & DANMAKU_CLAMP_FALLBACK_BELOW) != 0);
    CHECK((flay.clampMask & DANMAKU_CLAMP_TOP_LIMIT) != 0);
    CHECK_NEAR(flay.topElevDeg, -15.0625f, 1e-3f);
    CHECK_NEAR(flay.botElevDeg, -21.0225f, 1e-3f);
    CHECK_NEAR(flay.picOverlapBotFrac, 0.0f, 1e-4f);

    // Direct-drag during ABOVE->BELOW fallback locks gap & rows axes while keeping width drag active!
    DanmakuZoneDragState ds;
    danmakuZoneDragInit(&ds);
    DanmakuZoneDragInput din;
    DanmakuZoneDragOutput dout;
    memset(&din, 0, sizeof(din));
    din.eligible = 1;
    din.triggerAdjustEnabled = 1;
    din.rayHitsOffPictureZone = 1;
    din.layout = flay;
    din.curOverhangDeg = 10.0f;
    din.curGapDeg = 1.0f;
    din.curRows = 3;
    din.nowNs = 1000000000LL;
    din.dt = 0.016f;
    din.aimElevDeg = -18.0f;
    din.gripDown = 1;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK(dout.active == 1);
    din.nowNs += 200000000LL;
    din.dt = 0.2f;
    din.aimElevDeg = -22.0f;
    din.rStickY = 0.9f;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK_NEAR(dout.gapDeg, 1.0f, 1e-4f);
    CHECK(dout.rows == 3);
    din.nowNs += 200000000LL;
    din.rStickY = 0.0f;
    din.rStickX = 1.0f;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK(dout.overhangDeg > 10.5f);

    // F3 + A5/A6: Low screen (elev = -34 deg, bot = -48.06 deg) -> BELOW lacks room above -50 deg
    // for even 1 row + 1 deg gap -> falls back to ABOVE!
    f3.requestedPos = DANMAKU_POS_BELOW;
    f3.screenCenterElevDeg = -34.0f;
    overlayResolveDanmakuZone(&f3, &flay);
    CHECK(flay.effectivePos == DANMAKU_POS_ABOVE);
    CHECK((flay.clampMask & DANMAKU_CLAMP_FALLBACK_ABOVE) != 0);
    CHECK((flay.clampMask & DANMAKU_CLAMP_BOT_LIMIT) != 0);
    CHECK_NEAR(flay.topElevDeg, 21.0225f, 1e-3f);
    CHECK_NEAR(flay.botElevDeg, 15.0625f, 1e-3f);

    // F2: Danmaku zone ray hit has ZERO outer pad / sticky hover hysteresis (strict bounds!)
    XrPosef screen = identityPose(0.0f, 0.0f, -3.0f);
    float sw = screenFlatWidth(50.0f, 3.0f);
    float sh = sw * (9.0f / 16.0f);
    f3.requestedPos = DANMAKU_POS_ABOVE;
    f3.screenCenterElevDeg = 0.0f;
    overlayResolveDanmakuZone(&f3, &flay); // W = 70 deg (±35 deg yaw), elev +15.06..+21.02 deg
    OverlaySurfaceGeom surf;
    CHECK(overlayComputeDanmakuZoneSurface(screen, sw, sh, 0.0f, 0, 1, 0,
                                           3.0f, 0.0f, 1.95f, &flay, &surf) == 1);
    Vec3 xAxis = { 1.0f, 0.0f, 0.0f };
    Vec3 yAxis = { 0.0f, 1.0f, 0.0f };
    float midElevRad = ((flay.topElevDeg + flay.botElevDeg) * 0.5f) * (float)M_PI / 180.0f;
    // Just inside right edge (34.5 deg yaw) -> HITS
    XrPosef aimIn = identityPose(0.0f, 0.0f, 0.0f);
    aimIn.orientation = quatMul(axisAngleQuat(yAxis, -34.5f * (float)M_PI / 180.0f),
                                axisAngleQuat(xAxis, midElevRad));
    CHECK(overlayDanmakuZoneRayHit(aimIn, &surf, &flay, 0, NULL, NULL, NULL) == 1);
    // Just 0.3 deg outside right edge (35.3 deg yaw) -> MISSES even when wasHovered == 1!
    XrPosef aimOutYaw = identityPose(0.0f, 0.0f, 0.0f);
    aimOutYaw.orientation = quatMul(axisAngleQuat(yAxis, -35.3f * (float)M_PI / 180.0f),
                                    axisAngleQuat(xAxis, midElevRad));
    CHECK(overlayDanmakuZoneRayHit(aimOutYaw, &surf, &flay, 0, NULL, NULL, NULL) == 0);
    CHECK(overlayDanmakuZoneRayHit(aimOutYaw, &surf, &flay, 1, NULL, NULL, NULL) == 0);
    // Just 0.3 deg above top edge -> MISSES even when wasHovered == 1!
    XrPosef aimOutTop = identityPose(0.0f, 0.0f, 0.0f);
    aimOutTop.orientation = axisAngleQuat(xAxis, (flay.topElevDeg + 0.3f) * (float)M_PI / 180.0f);
    CHECK(overlayDanmakuZoneRayHit(aimOutTop, &surf, &flay, 1, NULL, NULL, NULL) == 0);
}

// A4: Direct drag when saved overhang exceeds display cap must emit LIMIT and never overwrite saved overhang.
static void testA4DirectDragDoesNotOverwriteSavedOverhangBeyondCap(void) {
    OverlayDanmakuZoneConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.requestedPos = DANMAKU_POS_CROSS;
    cfg.screenFovDeg = 50.0f;
    cfg.screenVFovDeg = 28.125f;
    cfg.screenDistM = 3.0f;
    cfg.cylinderSupported = 0; // Caps display width to 60 deg -> maxOverhang = 5.0 deg
    cfg.area = 1;
    cfg.fontDeg = 1.4f;
    cfg.requestedOverhangDeg = 20.0f; // Saved 90 deg width (overhang = 20 deg)

    OverlayDanmakuZoneLayout lay;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK_NEAR(lay.maxWidthDeg, 60.0f, 1e-2f);

    DanmakuZoneDragState ds;
    danmakuZoneDragInit(&ds);
    DanmakuZoneDragInput din;
    DanmakuZoneDragOutput dout;
    memset(&din, 0, sizeof(din));
    din.eligible = 1;
    din.triggerAdjustEnabled = 1;
    din.rayHitsOffPictureZone = 1;
    din.layout = lay;
    din.curOverhangDeg = 20.0f;
    din.curGapDeg = 1.0f;
    din.curRows = 3;
    din.nowNs = 1000000000LL;
    din.dt = 0.016f;

    // Enter drag with grip + push stick right (wider) -> LIMIT haptic, saved 20.0 deg MUST NOT be overwritten!
    din.gripDown = 1;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK(dout.active == 1);

    din.nowNs += 100000000LL;
    din.dt = 0.1f;
    din.rStickX = 1.0f;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK(dout.hapticEvent == SCREEN_HAPTIC_LIMIT);
    CHECK_NEAR(dout.overhangDeg, 20.0f, 1e-3f);

    // Release -> saved overhang stays 20.0 deg
    din.nowNs += 16000000LL;
    din.dt = 0.016f;
    din.gripDown = 0;
    din.rStickX = 0.0f;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK_NEAR(dout.overhangDeg, 20.0f, 1e-3f);
}

// A5: Dragging during BELOW->ABOVE fallback must disable gap & rows axes so saved BELOW gap/rows are never overwritten.
static void testA5FallbackAboveDisablesGapAndRowsDragAxes(void) {
    OverlayDanmakuZoneConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.requestedPos = DANMAKU_POS_BELOW;
    cfg.screenFovDeg = 80.0f;
    cfg.screenVFovDeg = 45.0f;
    cfg.screenCenterElevDeg = -26.0f;
    cfg.screenDistM = 3.0f;
    cfg.cylinderSupported = 1;
    cfg.area = 1;
    cfg.fontDeg = 1.4f;
    cfg.requestedOverhangDeg = 4.0f;
    cfg.requestedGapDeg = 1.5f;
    cfg.requestedRows = 3;

    OverlayDanmakuZoneLayout lay;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_ABOVE);
    CHECK((lay.clampMask & DANMAKU_CLAMP_FALLBACK_ABOVE) != 0);

    DanmakuZoneDragState ds;
    danmakuZoneDragInit(&ds);
    DanmakuZoneDragInput din;
    DanmakuZoneDragOutput dout;
    memset(&din, 0, sizeof(din));
    din.eligible = 1;
    din.triggerAdjustEnabled = 1;
    din.rayHitsOffPictureZone = 1;
    din.layout = lay;
    din.curOverhangDeg = 4.0f;
    din.curGapDeg = 1.5f;
    din.curRows = 3;
    din.nowNs = 1000000000LL;
    din.dt = 0.016f;
    din.aimElevDeg = 22.0f;

    // Grip down + move aim up +3 deg -> gap MUST NOT change!
    din.gripDown = 1;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK(dout.active == 1);

    din.nowNs += 200000000LL;
    din.dt = 0.2f;
    din.aimElevDeg = 25.0f;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK_NEAR(dout.gapDeg, 1.5f, 1e-4f);

    // Push stick Y up -> rows MUST NOT change!
    din.nowNs += 16000000LL;
    din.dt = 0.016f;
    din.rStickY = 0.9f;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK(dout.rows == 3);
    CHECK_NEAR(dout.gapDeg, 1.5f, 1e-4f);

    // Push stick X right -> width drag still works!
    din.nowNs += 200000000LL;
    din.dt = 0.2f;
    din.rStickY = 0.0f;
    din.rStickX = 1.0f;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK(dout.overhangDeg > 4.5f);
    CHECK_NEAR(dout.gapDeg, 1.5f, 1e-4f);
    CHECK(dout.rows == 3);
}

// B2, B3, B4, B5, B6, B7 pure-C regression suite
static void testG5aReviewRound1ShouldFixB2ToB7(void) {
    // B2: Depth reference distance uses placement distance (independent of head leaning)
    XrPosef screen = identityPose(0.0f, 0.0f, -3.0f);
    float sw = screenFlatWidth(50.0f, 3.0f);
    float sh = sw * (9.0f / 16.0f);
    float placedDist = 3.0f;
    OverlayDepthLayers dPlaced, dLeaning;
    overlayComputeDepthLayersPct(0.0f, 1, 35.0f, 10.0f, placedDist, DANMAKU_POS_CROSS, 0, &dPlaced);
    // Leaning head +0.5 m forward changes live head-to-screen distance to 2.5 m, but using
    // placedDist keeps depth layers & cylinder radius anchored at 1.95 m!
    overlayComputeDepthLayersPct(0.0f, 1, 35.0f, 10.0f, placedDist, DANMAKU_POS_CROSS, 0, &dLeaning);
    CHECK_NEAR(dPlaced.midDistM, 1.95f, 1e-3f);
    CHECK_NEAR(dLeaning.midDistM, dPlaced.midDistM, 1e-5f);
    OverlayDanmakuZoneConfig zcfg;
    memset(&zcfg, 0, sizeof(zcfg));
    zcfg.requestedPos = DANMAKU_POS_CROSS;
    zcfg.screenFovDeg = 50.0f;
    zcfg.screenVFovDeg = overlayVerticalFovDeg(50.0f, 9.0f / 16.0f);
    zcfg.screenDistM = placedDist;
    zcfg.cylinderSupported = 1;
    zcfg.area = 1;
    zcfg.fontDeg = 1.4f;
    zcfg.requestedOverhangDeg = 10.0f;
    OverlayDanmakuZoneLayout zlay;
    overlayResolveDanmakuZone(&zcfg, &zlay);
    OverlaySurfaceGeom surfA, surfB;
    CHECK(overlayComputeDanmakuZoneSurface(screen, sw, sh, 0.0f, 0, 1, 0,
                                           placedDist, 0.0f, dPlaced.midDistM, &zlay, &surfA) == 1);
    CHECK(overlayComputeDanmakuZoneSurface(screen, sw, sh, 0.0f, 0, 1, 0,
                                           placedDist, 0.0f, dLeaning.midDistM, &zlay, &surfB) == 1);
    CHECK_NEAR(surfA.radius, surfB.radius, 1e-5f);
    CHECK_NEAR(surfA.axisPose.position.z, surfB.axisPose.position.z, 1e-5f);

    // B3: Exact ux-spec.md L1347 example: D = 3.0 m, content = 0.50 deg, f = 35%, s = 10%, auto ON
    //     Auto-push anchors far layer -> 1.95 / 1.80 / 1.65 m (NOT 1.80 / 1.65 / 1.50 m)!
    OverlayDepthLayers b3;
    overlayComputeDepthLayersPct(0.50f, 1, 35.0f, 10.0f, 3.0f, DANMAKU_POS_CROSS, 0, &b3);
    CHECK_NEAR(b3.farDistM, 1.95f, 0.01f);
    CHECK_NEAR(b3.midDistM, 1.80f, 0.01f);
    CHECK_NEAR(b3.nearDistM, 1.65f, 0.01f);
    CHECK_NEAR(b3.appliedSpreadPct, 5.0f, 0.05f);

    // B4: GL init gate stays 0 when wantEnabled == 0 even if outlineMode > 0
    CHECK(overlayShouldInitDanmakuGl(0, DANMAKU_OUTLINE_NONE) == 0);
    CHECK(overlayShouldInitDanmakuGl(0, DANMAKU_OUTLINE_IDLE) == 0);
    CHECK(overlayShouldInitDanmakuGl(0, DANMAKU_OUTLINE_GRAB) == 0);
    CHECK(overlayShouldInitDanmakuGl(1, DANMAKU_OUTLINE_NONE) == 1);
    CHECK(overlayShouldInitDanmakuGl(1, DANMAKU_OUTLINE_IDLE) == 1);

    // B4: Bucketed swapchain sizing saves significant memory and never recreates mid-drag
    int bw = 0, bh = 0;
    CHECK(overlaySelectDanmakuSwapchainBucket(2320, 320, 0, 0, 0, &bw, &bh) == 1);
    CHECK(bw == 2560 && bh == 384); // ABOVE/BELOW 3 rows: 23.6 MB vs 84.9 MB (-72%)
    CHECK(overlaySelectDanmakuSwapchainBucket(2800, 680, 0, 0, 0, &bw, &bh) == 1);
    CHECK(bw == 2816 && bh == 704); // CROSS 70 deg HALF: 47.6 MB vs 84.9 MB (-44%)
    // Mid-drag: width jumps to 3072 -> holds current 2816x704 allocation until drag releases!
    CHECK(overlaySelectDanmakuSwapchainBucket(3072, 704, 2816, 704, 1, &bw, &bh) == 0);
    CHECK(bw == 2816 && bh == 704);
    // After drag releases: upgrades cleanly to 3072x704
    CHECK(overlaySelectDanmakuSwapchainBucket(3072, 704, 2816, 704, 0, &bw, &bh) == 1);
    CHECK(bw == 3072 && bh == 704);

    // B5: Failed eye 1 acquire must skip frame (return 0), never submit eye 0 as mono
    CHECK(overlayResolveSubmittedDanmakuEyes(2, 2) == 2);
    CHECK(overlayResolveSubmittedDanmakuEyes(2, 1) == 0);
    CHECK(overlayResolveSubmittedDanmakuEyes(2, 0) == 0);
    CHECK(overlayResolveSubmittedDanmakuEyes(1, 1) == 1);
    CHECK(overlayResolveSubmittedDanmakuEyes(1, 0) == 0);

    // B6a: Exact vertical FOV 2*atan(tan(H/2)*h/w)
    float vf50 = overlayVerticalFovDeg(50.0f, 9.0f / 16.0f);
    CHECK_NEAR(vf50, 29.393f, 0.02f);
    float vf80 = overlayVerticalFovDeg(80.0f, 9.0f / 16.0f);
    CHECK_NEAR(vf80, 50.534f, 0.02f);

    // B6b: Flat-quad fallback picU0/picU1 uses tan(S/2)/tan(W/2) (not linear angle ratio)
    OverlayDanmakuZoneConfig flatCfg = zcfg;
    flatCfg.cylinderSupported = 0; // flat quad, 50 deg screen, W = 60 deg
    flatCfg.screenCurved = 0;
    flatCfg.requestedOverhangDeg = 5.0f;
    OverlayDanmakuZoneLayout flatLay;
    overlayResolveDanmakuZone(&flatCfg, &flatLay);
    CHECK(flatLay.isViewerCylinder == 0);
    float expTanRatio = tanf(25.0f * (float)M_PI / 180.0f) / tanf(30.0f * (float)M_PI / 180.0f);
    CHECK_NEAR(flatLay.picU0, 0.5f * (1.0f - expTanRatio), 1e-4f);
    CHECK_NEAR(flatLay.picU1, 0.5f * (1.0f + expTanRatio), 1e-4f);
    // Differs meaningfully from angle ratio (5/60 = 0.0833 vs tan ratio ~ 0.0962)
    CHECK(fabsf(flatLay.picU0 - (5.0f / 60.0f)) > 0.01f);

    // B6c: +2 deg vertical texture margin included in texH & texMarginV
    CHECK(zlay.texMarginV > 0.05f && zlay.texMarginV < 0.15f);
    float density = (float)zlay.texW / zlay.widthDeg;
    int expTexH = ((int)roundf(density * (zlay.heightDeg + OVERLAY_ZONE_TEX_MARGIN_DEG)) + 3) & ~3;
    CHECK(zlay.texH == expTexH);

    // B6d: Position switch performs 200 ms fade-out (1.0 -> 0.0) holding new snapshot, then adopts at 1.0
    DanmakuPosFadeState pf;
    overlayPosFadeInit(&pf);
    CHECK(pf.fadingOut == 0 && fabsf(pf.alpha - 1.0f) < 1e-5f);
    // Switch CROSS -> ABOVE with active flying items: holds snapshot & starts fading out!
    CHECK(overlayPosFadeStep(&pf, 1, 1, DANMAKU_POS_ABOVE, DANMAKU_POS_CROSS, 1, 0, 0.05f) == 0);
    CHECK(pf.fadingOut == 1);
    CHECK_NEAR(pf.alpha, 0.75f, 1e-3f);
    CHECK(overlayPosFadeStep(&pf, 1, 1, DANMAKU_POS_ABOVE, DANMAKU_POS_CROSS, 1, 0, 0.10f) == 0);
    CHECK_NEAR(pf.alpha, 0.25f, 1e-3f);
    // Reaching 200 ms finishes fade-out and adopts new position at alpha = 1.0!
    CHECK(overlayPosFadeStep(&pf, 1, 1, DANMAKU_POS_ABOVE, DANMAKU_POS_CROSS, 1, 0, 0.06f) == 1);
    CHECK(pf.fadingOut == 0 && fabsf(pf.alpha - 1.0f) < 1e-5f);
    // When no active items exist, position switches immediately with zero delay
    CHECK(overlayPosFadeStep(&pf, 1, 1, DANMAKU_POS_BELOW, DANMAKU_POS_ABOVE, 0, 0, 0.016f) == 1);
    // Seek/clearAtlasPending aborts an active fade immediately
    CHECK(overlayPosFadeStep(&pf, 1, 1, DANMAKU_POS_CROSS, DANMAKU_POS_BELOW, 1, 0, 0.05f) == 0);
    CHECK(pf.fadingOut == 1);
    CHECK(overlayPosFadeStep(&pf, 1, 1, DANMAKU_POS_CROSS, DANMAKU_POS_BELOW, 1, 1, 0.016f) == 1);
    CHECK(pf.fadingOut == 0);

    // B7: ABOVE/BELOW minimum width is S + 8 deg (STRIP_MIN_OVERHANG_DEG = 4.0)
    OverlayDanmakuZoneConfig stripCfg = zcfg;
    stripCfg.requestedPos = DANMAKU_POS_ABOVE;
    stripCfg.requestedOverhangDeg = 0.0f; // below minimum -> clamps up to S + 8 = 58 deg
    stripCfg.requestedGapDeg = 1.0f;
    stripCfg.requestedRows = 3;
    OverlayDanmakuZoneLayout stripLay;
    overlayResolveDanmakuZone(&stripCfg, &stripLay);
    CHECK_NEAR(stripLay.minWidthDeg, 58.0f, 1e-2f);
    CHECK_NEAR(stripLay.widthDeg, 58.0f, 1e-2f);
    CHECK_NEAR(stripLay.overhangDeg, 4.0f, 1e-2f);
}

// M1: Placed distance != real viewer distance: ignores light head lean while strictly enforcing
// the 1.50 m comfort floor and 1.5 deg vergence cap against the real viewer distance!
static void testM1PlacedVsViewerDistanceComfortFloor(void) {
    // 1. Light head lean (placed=3.0 m, viewer=2.85 m, f=35%, s=10% -> popNear = 1.35 m):
    //    viewerDist - 1.35 = 1.50 m -> NOT clamped, midDistM stays 1.95 m (lean ignored!).
    OverlayDepthLayers dLight;
    overlayComputeDepthLayersPctForViewer(0.0f, 1, 35.0f, 10.0f, 3.0f, 2.85f,
                                          DANMAKU_POS_CROSS, 0, &dLight);
    CHECK(dLight.clampedByDist == 0);
    CHECK_NEAR(dLight.midDistM, 1.95f, 1e-3f);
    CHECK_NEAR(dLight.nearDistM, 1.65f, 1e-3f);

    // 2. Deep head lean (placed=3.0 m, viewer=2.0 m, f=35%, s=10%):
    //    Real viewer is 2.0 m away, so max safe pop is 0.50 m (real near dist >= 1.50 m)!
    OverlayDepthLayers dDeep;
    overlayComputeDepthLayersPctForViewer(0.0f, 1, 35.0f, 10.0f, 3.0f, 2.0f,
                                          DANMAKU_POS_CROSS, 0, &dDeep);
    float popNearM = 3.0f - dDeep.nearDistM;
    float realViewerNearM = 2.0f - popNearM;
    CHECK(dDeep.clampedByDist == 1);
    CHECK(realViewerNearM >= 1.50f - 1e-3f);
    CHECK_NEAR(realViewerNearM, 1.50f, 0.01f);

    // 3. Viewer inside 1.50 m comfort floor (placed=3.0 m, viewer=1.40 m): zero pop-out!
    OverlayDepthLayers dTooClose;
    overlayComputeDepthLayersPctForViewer(0.0f, 1, 35.0f, 10.0f, 3.0f, 1.40f,
                                          DANMAKU_POS_CROSS, 0, &dTooClose);
    CHECK(dTooClose.clampedByDist == 1);
    CHECK_NEAR(dTooClose.nearPct, 0.0f, 1e-4f);
    CHECK_NEAR(dTooClose.midPct, 0.0f, 1e-4f);
    CHECK_NEAR(dTooClose.farPct, 0.0f, 1e-4f);

    // 4. Viewer leaning BACK (placed=2.0 m, viewer=2.6 m): placed 2.0 m cap (25%) still holds
    OverlayDepthLayers dBack;
    overlayComputeDepthLayersPctForViewer(0.0f, 1, 35.0f, 10.0f, 2.0f, 2.6f,
                                          DANMAKU_POS_CROSS, 0, &dBack);
    CHECK(dBack.clampedByDist == 1);
    CHECK(dBack.nearDistM >= 1.50f - 1e-3f);
}

// S1: ~5% shrink hysteresis, palette slider drag suppression, and failed-recreate fallback before glFailed
static void testS1BucketHysteresisPaletteDragSuppressionAndFallback(void) {
    // 1. ~5% shrink hysteresis on width (2560 -> 2048 threshold = 1945) & height (704 -> 384 threshold = 364)
    int bw = 0, bh = 0;
    CHECK(overlaySelectDanmakuSwapchainBucket(2000, 704, 2560, 704, 0, &bw, &bh) == 0);
    CHECK(bw == 2560 && bh == 704); // within 5% below 2048 -> hold 2560!
    CHECK(overlaySelectDanmakuSwapchainBucket(1940, 704, 2560, 704, 0, &bw, &bh) == 1);
    CHECK(bw == 2048 && bh == 704); // > 5% below 2048 -> shrink cleanly to 2048!
    // Growing crosses upward immediately (never clips viewport)
    CHECK(overlaySelectDanmakuSwapchainBucket(2049, 704, 2048, 704, 0, &bw, &bh) == 1);
    CHECK(bw == 2560 && bh == 704);
    // Height shrink hysteresis
    CHECK(overlaySelectDanmakuSwapchainBucket(2560, 376, 2560, 704, 0, &bw, &bh) == 0);
    CHECK(bw == 2560 && bh == 704); // within 5% below 384 -> hold 704!
    CHECK(overlaySelectDanmakuSwapchainBucket(2560, 360, 2560, 704, 0, &bw, &bh) == 1);
    CHECK(bw == 2560 && bh == 384);

    // 2. Palette slider drags (controller slider, hand row drag, stick row repeat) count as dragging
    CHECK(overlayIsDanmakuBucketDragActive(0, 0, 0, 0, 0, 0) == 0);
    CHECK(overlayIsDanmakuBucketDragActive(0, 0, 0, 1, 0, 0) == 1); // palette slider drag
    CHECK(overlayIsDanmakuBucketDragActive(0, 0, 0, 0, 1, 0) == 1); // hand row drag
    CHECK(overlayIsDanmakuBucketDragActive(0, 0, 0, 0, 0, 1) == 1); // stick row hold
    CHECK(overlayIsDanmakuBucketDragActive(0, 0, 1, 0, 0, 0) == 1); // screen GRAB_MOVE

    // 3. Failed recreate falls back to previous bucket instead of latching glFailed;
    //    latches glFailed ONLY when fallback ALSO fails (or initial alloc fails)!
    DanmakuBucketState bs;
    overlayDanmakuBucketInit(&bs);
    int64_t t0 = 1000000000LL;
    int tw = 0, th = 0;
    CHECK(overlayDanmakuBucketShouldResize(&bs, 2320, 320, 0, t0, &tw, &th) == 1);
    CHECK(tw == 2560 && th == 384);
    overlayDanmakuBucketBeginResize(&bs, tw, th);
    overlayDanmakuBucketOnAllocReady(&bs);
    CHECK(bs.curW == 2560 && bs.curH == 384 && bs.glFailed == 0);

    // Upgrade to 3072x704 fails -> fallback to 2560x384, glFailed stays 0!
    CHECK(overlayDanmakuBucketShouldResize(&bs, 3000, 680, 0, t0 + 1000000000LL, &tw, &th) == 1);
    CHECK(tw == 3072 && th == 704);
    overlayDanmakuBucketBeginResize(&bs, tw, th);
    CHECK(overlayDanmakuBucketOnAllocFail(&bs, t0 + 1000000000LL) == 1);
    CHECK(bs.curW == 2560 && bs.curH == 384);
    CHECK(bs.inFallback == 1 && bs.glFailed == 0);
    // Fallback succeeds -> ready again, and does NOT thrash retrying failed 3072x704 during back-off!
    overlayDanmakuBucketOnAllocReady(&bs);
    CHECK(bs.inFallback == 0 && bs.glFailed == 0);
    CHECK(overlayDanmakuBucketShouldResize(&bs, 3000, 680, 0, t0 + 2000000000LL, &tw, &th) == 0);
    CHECK(tw == 2560 && th == 384);

    // If a resize fails AND fallback ALSO fails -> latches glFailed!
    CHECK(overlayDanmakuBucketShouldResize(&bs, 2700, 680, 0, t0 + 2000000000LL, &tw, &th) == 1);
    overlayDanmakuBucketBeginResize(&bs, tw, th);
    CHECK(overlayDanmakuBucketOnAllocFail(&bs, t0 + 2000000000LL) == 1); // enter fallback
    CHECK(bs.glFailed == 0);
    CHECK(overlayDanmakuBucketOnAllocFail(&bs, t0 + 2000000000LL) == 0); // fallback also fails -> latch!
    CHECK(bs.glFailed == 1);

    // Initial allocation failure (no previous bucket) latches glFailed immediately
    DanmakuBucketState bsInit;
    overlayDanmakuBucketInit(&bsInit);
    overlayDanmakuBucketBeginResize(&bsInit, 2560, 384);
    CHECK(overlayDanmakuBucketOnAllocFail(&bsInit, t0) == 0);
    CHECK(bsInit.glFailed == 1);
}

// T5: Transient swapchain allocation failure retries after back-off (5 s -> 30 s, max 3 tries),
// never during a drag, and clears failedTargetW/H once a retry succeeds!
static void testT5BucketRetryBackoffDragGuardAndMaxTries(void) {
    const int64_t SEC = 1000000000LL;
    DanmakuBucketState bs;
    overlayDanmakuBucketInit(&bs);
    int tw = 0, th = 0;

    // Initial 2560x384 alloc succeeds at t = 1 s
    CHECK(overlayDanmakuBucketShouldResize(&bs, 2320, 320, 0, 1 * SEC, &tw, &th) == 1);
    overlayDanmakuBucketBeginResize(&bs, tw, th);
    overlayDanmakuBucketOnAllocReady(&bs);
    CHECK(bs.curW == 2560 && bs.curH == 384);

    // Try 1: resize to 3072x704 fails at t = 10 s -> falls back to 2560x384, back-off 5 s
    CHECK(overlayDanmakuBucketShouldResize(&bs, 3000, 680, 0, 10 * SEC, &tw, &th) == 1);
    CHECK(tw == 3072 && th == 704);
    overlayDanmakuBucketBeginResize(&bs, tw, th);
    CHECK(overlayDanmakuBucketOnAllocFail(&bs, 10 * SEC) == 1);
    overlayDanmakuBucketOnAllocReady(&bs); // fallback ready (MUST keep failedTargetW/H & failCount=1!)
    CHECK(bs.failCount == 1);
    CHECK(bs.failedTargetW == 3072 && bs.failedTargetH == 704);

    // Inside 5 s back-off (t = 14.9 s) -> no retry
    CHECK(overlayDanmakuBucketShouldResize(&bs, 3000, 680, 0, 14 * SEC + 900000000LL, &tw, &th) == 0);
    // At 5 s (t = 15 s) while DRAGGING -> MUST NOT retry during drag!
    CHECK(overlayDanmakuBucketShouldResize(&bs, 3000, 680, 1, 15 * SEC, &tw, &th) == 0);
    // Drag ends at t = 15.1 s -> Try 2 allowed!
    CHECK(overlayDanmakuBucketShouldResize(&bs, 3000, 680, 0, 15 * SEC + 100000000LL, &tw, &th) == 1);
    CHECK(tw == 3072 && th == 704);

    // Try 2 fails at t = 15.1 s -> back-off extends to 30 s (nextRetry = 45.1 s)
    overlayDanmakuBucketBeginResize(&bs, tw, th);
    CHECK(overlayDanmakuBucketOnAllocFail(&bs, 15 * SEC + 100000000LL) == 1);
    overlayDanmakuBucketOnAllocReady(&bs);
    CHECK(bs.failCount == 2);
    CHECK(overlayDanmakuBucketShouldResize(&bs, 3000, 680, 0, 20 * SEC, &tw, &th) == 0);
    CHECK(overlayDanmakuBucketShouldResize(&bs, 3000, 680, 0, 45 * SEC, &tw, &th) == 0);
    // At 45.1 s while dragging -> still blocked!
    CHECK(overlayDanmakuBucketShouldResize(&bs, 3000, 680, 1, 45 * SEC + 100000000LL, &tw, &th) == 0);
    // At 45.1 s outside drag -> Try 3 allowed!
    CHECK(overlayDanmakuBucketShouldResize(&bs, 3000, 680, 0, 45 * SEC + 100000000LL, &tw, &th) == 1);
    CHECK(tw == 3072 && th == 704);

    // Try 3 fails at t = 45.1 s -> max 3 tries exhausted; stays capped even an hour later!
    overlayDanmakuBucketBeginResize(&bs, tw, th);
    CHECK(overlayDanmakuBucketOnAllocFail(&bs, 45 * SEC + 100000000LL) == 1);
    overlayDanmakuBucketOnAllocReady(&bs);
    CHECK(bs.failCount == 3);
    CHECK(overlayDanmakuBucketShouldResize(&bs, 3000, 680, 0, 4000 * SEC, &tw, &th) == 0);
    CHECK(bs.glFailed == 0);

    // Recovery: transient failure on Try 1, succeeds on Try 2 after 5 s -> clears failedTargetW/H!
    DanmakuBucketState bsRec;
    overlayDanmakuBucketInit(&bsRec);
    overlayDanmakuBucketBeginResize(&bsRec, 2560, 384);
    overlayDanmakuBucketOnAllocReady(&bsRec);
    CHECK(overlayDanmakuBucketShouldResize(&bsRec, 3000, 680, 0, 10 * SEC, &tw, &th) == 1);
    overlayDanmakuBucketBeginResize(&bsRec, tw, th);
    CHECK(overlayDanmakuBucketOnAllocFail(&bsRec, 10 * SEC) == 1);
    overlayDanmakuBucketOnAllocReady(&bsRec);
    CHECK(overlayDanmakuBucketShouldResize(&bsRec, 3000, 680, 0, 15 * SEC, &tw, &th) == 1);
    overlayDanmakuBucketBeginResize(&bsRec, tw, th);
    overlayDanmakuBucketOnAllocReady(&bsRec); // Try 2 SUCCEEDS!
    CHECK(bsRec.curW == 3072 && bsRec.curH == 704);
    CHECK(bsRec.failedTargetW == 0 && bsRec.failedTargetH == 0 && bsRec.failCount == 0);
}

// T4: 跨屏 detents follow ux-spec L1459 — S+8 / S+20 / max only; S+40 applies to 上方/下方 only.
static void testT4CrossDetentsSPlus8SPlus20MaxOnlyStripIncludesSPlus40(void) {
    // 1. CROSS (S=50, maxW=100): S+20 (70 deg, e=10) fires detent, S+40 (90 deg, e=20) MUST NOT!
    OverlayDanmakuZoneConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.requestedPos = DANMAKU_POS_CROSS;
    cfg.screenFovDeg = 50.0f;
    cfg.screenVFovDeg = overlayVerticalFovDeg(50.0f, 9.0f / 16.0f);
    cfg.screenDistM = 3.0f;
    cfg.cylinderSupported = 1;
    cfg.area = 1;
    cfg.fontDeg = 1.4f;
    cfg.requestedOverhangDeg = 8.0f; // W = 66 deg (just below S+20 = 70 deg)

    OverlayDanmakuZoneLayout lay;
    overlayResolveDanmakuZone(&cfg, &lay);

    DanmakuZoneDragState ds;
    danmakuZoneDragInit(&ds);
    DanmakuZoneDragInput din;
    DanmakuZoneDragOutput dout;
    memset(&din, 0, sizeof(din));
    din.eligible = 1;
    din.rayHitsOffPictureZone = 1;
    din.gripDown = 1;
    din.layout = lay;
    din.curOverhangDeg = 8.0f;
    din.nowNs = 1000000000LL;
    din.dt = 0.016f;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK(dout.active == 1);

    // Push stick X right across 70 deg (S+20) -> MUST hit detent at overhang=10.0 deg!
    int hitDetent70 = 0;
    for (int i = 0; i < 30; i++) {
        din.nowNs += 20000000LL;
        din.dt = 0.02f;
        din.rStickX = 1.0f;
        overlayStepDanmakuZoneDrag(&ds, &din, &dout);
        if (dout.hapticEvent == SCREEN_HAPTIC_DETENT && fabsf(dout.overhangDeg - 10.0f) < 0.1f) {
            hitDetent70 = 1;
            break;
        }
    }
    CHECK(hitDetent70 == 1);

    // Start at W = 86 deg (overhang=18) in CROSS and push across 90 deg (S+40) -> MUST NOT hit detent!
    cfg.requestedOverhangDeg = 18.0f;
    overlayResolveDanmakuZone(&cfg, &lay);
    danmakuZoneDragInit(&ds);
    memset(&din, 0, sizeof(din));
    din.eligible = 1;
    din.rayHitsOffPictureZone = 1;
    din.gripDown = 1;
    din.layout = lay;
    din.curOverhangDeg = 18.0f;
    din.nowNs = 2000000000LL;
    din.dt = 0.016f;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    int hitDetent90Cross = 0;
    for (int i = 0; i < 20; i++) {
        din.nowNs += 20000000LL;
        din.dt = 0.02f;
        din.rStickX = 1.0f;
        overlayStepDanmakuZoneDrag(&ds, &din, &dout);
        if (dout.hapticEvent == SCREEN_HAPTIC_DETENT && fabsf(dout.overhangDeg - 20.0f) < 0.2f) {
            hitDetent90Cross = 1;
        }
    }
    CHECK(hitDetent90Cross == 0);
    CHECK(dout.overhangDeg > 21.0f); // crossed 90 deg cleanly without 300 ms detent hold!

    // 2. ABOVE (S=50, maxW=100): both S+20 (F3 default, e=10) AND S+40 (e=20) fire detents!
    cfg.requestedPos = DANMAKU_POS_ABOVE;
    cfg.requestedGapDeg = 1.0f;
    cfg.requestedRows = 3;
    cfg.requestedOverhangDeg = 8.0f; // W = 66 deg
    overlayResolveDanmakuZone(&cfg, &lay);
    danmakuZoneDragInit(&ds);
    memset(&din, 0, sizeof(din));
    din.eligible = 1;
    din.rayHitsOffPictureZone = 1;
    din.gripDown = 1;
    din.layout = lay;
    din.curOverhangDeg = 8.0f;
    din.nowNs = 3000000000LL;
    din.dt = 0.016f;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    int hitDetent70Above = 0;
    for (int i = 0; i < 30; i++) {
        din.nowNs += 20000000LL;
        din.dt = 0.02f;
        din.rStickX = 1.0f;
        overlayStepDanmakuZoneDrag(&ds, &din, &dout);
        if (dout.hapticEvent == SCREEN_HAPTIC_DETENT && fabsf(dout.overhangDeg - 10.0f) < 0.1f) {
            hitDetent70Above = 1;
            break;
        }
    }
    CHECK(hitDetent70Above == 1);

    cfg.requestedOverhangDeg = 18.0f; // W = 86 deg
    overlayResolveDanmakuZone(&cfg, &lay);
    danmakuZoneDragInit(&ds);
    memset(&din, 0, sizeof(din));
    din.eligible = 1;
    din.rayHitsOffPictureZone = 1;
    din.gripDown = 1;
    din.layout = lay;
    din.curOverhangDeg = 18.0f;
    din.nowNs = 4000000000LL;
    din.dt = 0.016f;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    int hitDetent90Above = 0;
    for (int i = 0; i < 30; i++) {
        din.nowNs += 20000000LL;
        din.dt = 0.02f;
        din.rStickX = 1.0f;
        overlayStepDanmakuZoneDrag(&ds, &din, &dout);
        if (dout.hapticEvent == SCREEN_HAPTIC_DETENT && fabsf(dout.overhangDeg - 20.0f) < 0.1f) {
            hitDetent90Above = 1;
            break;
        }
    }
    CHECK(hitDetent90Above == 1);
}

// S6: Control-bar yield conversion in tangent space preserves 1.3 deg gap at S=30 deg, BELOW, 5 rows!
static void testS6ControlBarYieldTangentSpaceExactGap(void) {
    const float S = 30.0f;
    const float V = overlayVerticalFovDeg(S, 9.0f / 16.0f);
    const float fonts[2] = { 1.4f, 1.7f }; // MEDIUM and LARGE
    for (int fi = 0; fi < 2; fi++) {
        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_BELOW;
        cfg.screenFovDeg = S;
        cfg.screenVFovDeg = V;
        cfg.screenDistM = 3.0f;
        cfg.cylinderSupported = 1;
        cfg.fontDeg = fonts[fi];
        cfg.requestedOverhangDeg = 4.0f;
        cfg.requestedGapDeg = 1.0f;
        cfg.requestedRows = 5;

        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        CHECK(lay.effectivePos == DANMAKU_POS_BELOW);
        CHECK(lay.rows == 5);

        float yieldV = overlayComputeControlBarYieldVFrac(1, lay.effectivePos, lay.botElevDeg,
                                                          S, V, 0.0f);
        CHECK(yieldV > 0.5f && yieldV <= TRANSPORT_YIELD_VFRAC_MAX);

        // Reconstruct actual bar top elevation from addTransportLayer's exact tangent-space placement
        float tanHalfV = tanf((V * 0.5f) * (float)M_PI / 180.0f);
        float twoTanHalfV = 2.0f * tanHalfV;
        float aspectWOverH = tanf((S * 0.5f) * (float)M_PI / 180.0f) / tanHalfV;
        float marginFracH = TRANSPORT_MARGIN_FRAC * aspectWOverH;
        float barHFracH = (1.0f - 2.0f * TRANSPORT_MARGIN_FRAC)
                * ((float)TRANSPORT_HEIGHT / (float)TRANSPORT_WIDTH) * aspectWOverH;
        float normalTopFrac = -0.5f + marginFracH + barHFracH;
        float actualTopFrac = normalTopFrac - yieldV;
        float actualTopElevDeg = atanf(actualTopFrac * twoTanHalfV) * (180.0f / (float)M_PI);
        float actualGapDeg = lay.botElevDeg - actualTopElevDeg;
        CHECK_NEAR(actualGapDeg, OVERLAY_BAR_YIELD_GAP_DEG, 0.02f);
    }

    // Extreme low zone clamps bar bottom at exact -30 deg in tangent space
    float yieldClamp = overlayComputeControlBarYieldVFrac(1, DANMAKU_POS_BELOW, -29.0f, S, V, 0.0f);
    float tanHalfV = tanf((V * 0.5f) * (float)M_PI / 180.0f);
    float twoTanHalfV = 2.0f * tanHalfV;
    float aspectWOverH = tanf((S * 0.5f) * (float)M_PI / 180.0f) / tanHalfV;
    float marginFracH = TRANSPORT_MARGIN_FRAC * aspectWOverH;
    float barBotFrac = (-0.5f + marginFracH) - yieldClamp;
    float actualBotElevDeg = atanf(barBotFrac * twoTanHalfV) * (180.0f / (float)M_PI);
    CHECK_NEAR(actualBotElevDeg, OVERLAY_BAR_YIELD_MIN_BOT_DEG, 0.05f);
}

// S7: B6 cylinder check requires screenRadius > 0, and resize fallback (BELOW <-> ABOVE) uses 200 ms fade
static void testS7ResizeFallbackFadeAndScreenRadiusZeroCylinderCheck(void) {
    // 1. B6 cylinder check: screenCurved == 1 with screenRadius == 0 must treat surface as flat quad
    OverlayDanmakuZoneConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.requestedPos = DANMAKU_POS_CROSS;
    cfg.screenFovDeg = 50.0f;
    cfg.screenVFovDeg = overlayVerticalFovDeg(50.0f, 9.0f / 16.0f);
    cfg.screenDistM = 3.0f;
    cfg.cylinderSupported = 1;
    cfg.screenCurved = 1;
    cfg.screenRadius = 0.0f; // zero radius => flat quad fallback!
    cfg.area = 1;
    cfg.fontDeg = 1.4f;
    cfg.requestedOverhangDeg = 5.0f; // W = 60 <= S+10 -> isViewerCylinder == 0

    OverlayDanmakuZoneLayout flatLay, cylLay;
    overlayResolveDanmakuZone(&cfg, &flatLay);
    float expTanRatio = tanf(25.0f * (float)M_PI / 180.0f) / tanf(30.0f * (float)M_PI / 180.0f);
    CHECK(flatLay.isViewerCylinder == 0);
    CHECK_NEAR(flatLay.picU0, 0.5f * (1.0f - expTanRatio), 1e-4f);
    CHECK_NEAR(flatLay.picU1, 0.5f * (1.0f + expTanRatio), 1e-4f);

    // With screenRadius > 0, coaxial cylinder applies -> linear angle ratio e/W = 5/60
    cfg.screenRadius = 3.0f;
    overlayResolveDanmakuZone(&cfg, &cylLay);
    CHECK_NEAR(cylLay.picU0, 5.0f / 60.0f, 1e-4f);
    CHECK_NEAR(cylLay.picU1, 55.0f / 60.0f, 1e-4f);

    // 2. Resize fallback (BELOW -> ABOVE -> BELOW) uses 200 ms fade-out holding previous layout
    DanmakuPosFadeState pf;
    overlayPosFadeInit(&pf);
    // Initial frame at BELOW establishes committedEffPos = BELOW with alpha = 1.0
    CHECK(overlayPosFadeStepEffective(&pf, DANMAKU_POS_BELOW, 1, 0, 1, 0.016f) == 0);
    CHECK(pf.committedEffPos == DANMAKU_POS_BELOW && fabsf(pf.alpha - 1.0f) < 1e-5f);

    // Screen resized larger -> effectivePos flips BELOW -> ABOVE with flying items: 200 ms fade-out!
    CHECK(overlayPosFadeStepEffective(&pf, DANMAKU_POS_ABOVE, 1, 0, 1, 0.05f) == 1);
    CHECK(pf.effFadeActive == 1);
    CHECK_NEAR(pf.alpha, 0.75f, 1e-3f);
    CHECK(pf.committedEffPos == DANMAKU_POS_BELOW); // still holding BELOW!

    CHECK(overlayPosFadeStepEffective(&pf, DANMAKU_POS_ABOVE, 1, 0, 1, 0.10f) == 1);
    CHECK_NEAR(pf.alpha, 0.25f, 1e-3f);

    // At 200 ms total: switches to ABOVE cleanly at alpha = 1.0!
    CHECK(overlayPosFadeStepEffective(&pf, DANMAKU_POS_ABOVE, 1, 0, 1, 0.06f) == 0);
    CHECK(pf.effFadeActive == 0);
    CHECK(pf.committedEffPos == DANMAKU_POS_ABOVE);
    CHECK_NEAR(pf.alpha, 1.0f, 1e-5f);

    // Shrinking screen back (ABOVE -> BELOW) mid-fade canceled if user resizes back to ABOVE:
    // T3: MUST ramp smoothly back toward 1.0 (NOT snap to 1.0 in one frame!).
    CHECK(overlayPosFadeStepEffective(&pf, DANMAKU_POS_BELOW, 1, 0, 1, 0.05f) == 1);
    CHECK_NEAR(pf.alpha, 0.75f, 1e-3f);
    CHECK(overlayPosFadeStepEffective(&pf, DANMAKU_POS_ABOVE, 1, 0, 1, 0.016f) == 0);
    CHECK(pf.effFadeActive == 0);
    CHECK(pf.alpha > 0.75f && pf.alpha < 0.90f); // smooth ramp (~0.83), NOT snapped to 1.0!
    CHECK(overlayPosFadeStepEffective(&pf, DANMAKU_POS_ABOVE, 1, 0, 1, 0.05f) == 0);
    CHECK_NEAR(pf.alpha, 1.0f, 1e-5f);

    // T3: Manual switch during an active effective-position fade MUST NOT snap alpha to 1.0!
    CHECK(overlayPosFadeStepEffective(&pf, DANMAKU_POS_BELOW, 1, 0, 1, 0.10f) == 1);
    CHECK_NEAR(pf.alpha, 0.50f, 1e-3f);
    CHECK(overlayPosFadeStep(&pf, 1, 1, DANMAKU_POS_CROSS, DANMAKU_POS_BELOW, 1, 0, 0.02f) == 0);
    CHECK(pf.fadingOut == 1);
    CHECK_NEAR(pf.alpha, 0.40f, 1e-3f); // continued down from 0.50 -> 0.40, NEVER snapped to 1.0!
    // Must also continue holding old layout while manual fade finishes!
    CHECK(overlayPosFadeStepEffective(&pf, DANMAKU_POS_BELOW, 1, 0, 1, 0.02f) == 1);
    // Finish manual fade
    CHECK(overlayPosFadeStep(&pf, 1, 1, DANMAKU_POS_CROSS, DANMAKU_POS_BELOW, 1, 0, 0.10f) == 1);
    overlayPosFadeSyncEffective(&pf, DANMAKU_POS_CROSS);
    CHECK_NEAR(pf.alpha, 1.0f, 1e-5f);

    // T3: Flipping back mid-manual-fade MUST NOT snap alpha to 1.0 for a frame!
    CHECK(overlayPosFadeStep(&pf, 1, 1, DANMAKU_POS_ABOVE, DANMAKU_POS_CROSS, 1, 0, 0.10f) == 0);
    CHECK(pf.fadingOut == 1 && fabsf(pf.alpha - 0.50f) < 1e-3f);
    // User flips back to CROSS while fading out -> smooth recovery ramp (0.50 -> 0.58), NOT 1.0!
    CHECK(overlayPosFadeStep(&pf, 1, 1, DANMAKU_POS_CROSS, DANMAKU_POS_CROSS, 1, 0, 0.016f) == 1);
    CHECK(pf.fadingOut == 0);
    CHECK(pf.alpha > 0.50f && pf.alpha < 0.70f);
    CHECK(overlayPosFadeStep(&pf, 0, 1, DANMAKU_POS_CROSS, DANMAKU_POS_CROSS, 1, 0, 0.10f) == 1);
    CHECK_NEAR(pf.alpha, 1.0f, 1e-5f);

    // Empty screen switches immediately with zero fade delay
    CHECK(overlayPosFadeStepEffective(&pf, DANMAKU_POS_BELOW, 0, 0, 1, 0.016f) == 0);
    CHECK(pf.committedEffPos == DANMAKU_POS_BELOW && fabsf(pf.alpha - 1.0f) < 1e-5f);
}

// T3: During the 200 ms position fade, published lastLayout MUST stay on the held layout so
// control-bar yield, toast/readout drop, zone hit test, and exported readout never switch 200 ms early.
static void testT3PositionFadeHeldLayoutControlBarHitTestAndReadout(void) {
    XrPosef screenPose = { { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, -3.0f } };
    float sSmall = 50.0f;
    float vSmall = overlayVerticalFovDeg(sSmall, 9.0f / 16.0f);
    float sBig = 80.0f;
    float vBig = overlayVerticalFovDeg(sBig, 9.0f / 16.0f);

    // Frame 0: S=50 BELOW at elev=-26 deg fits below screen (bot=-40.06, -40.06-1-5.96=-47.02 >= -50)
    OverlayDanmakuZoneConfig cfgBelow;
    memset(&cfgBelow, 0, sizeof(cfgBelow));
    cfgBelow.requestedPos = DANMAKU_POS_BELOW;
    cfgBelow.screenFovDeg = sSmall;
    cfgBelow.screenVFovDeg = vSmall;
    cfgBelow.screenCenterElevDeg = -26.0f;
    cfgBelow.screenDistM = 3.0f;
    cfgBelow.cylinderSupported = 1;
    cfgBelow.fontDeg = 1.4f;
    cfgBelow.requestedOverhangDeg = 10.0f; // W = S+20 -> viewer cylinder for both BELOW and ABOVE
    cfgBelow.requestedGapDeg = 1.0f;
    cfgBelow.requestedRows = 3;
    OverlayDanmakuZoneLayout belowLay;
    overlayResolveDanmakuZone(&cfgBelow, &belowLay);
    CHECK(belowLay.effectivePos == DANMAKU_POS_BELOW);

    // Frame 1: Screen grows to S=80 at elev=-26 deg (bot=-48.5 deg) -> BELOW falls back to ABOVE!
    OverlayDanmakuZoneConfig cfgAbove = cfgBelow;
    cfgAbove.screenFovDeg = sBig;
    cfgAbove.screenVFovDeg = vBig;
    OverlayDanmakuZoneLayout aboveLay;
    overlayResolveDanmakuZone(&cfgAbove, &aboveLay);
    CHECK(aboveLay.effectivePos == DANMAKU_POS_ABOVE);

    DanmakuPosFadeState pf;
    overlayPosFadeInit(&pf);
    OverlayDepthLayers depth;
    memset(&depth, 0, sizeof(depth));
    depth.midDistM = 1.95f;

    // Commit initial BELOW frame
    int useHeld0 = overlayPosFadeStepEffective(&pf, belowLay.effectivePos, 1, 0, 1, 0.016f);
    CHECK(useHeld0 == 0);
    OverlayDanmakuZoneLayout heldLay = belowLay;
    OverlayDanmakuZoneLayout lastLayout;
    overlayPublishDanmakuLayout(&belowLay, &heldLay, useHeld0, 1, &depth, &lastLayout);
    CHECK(lastLayout.effectivePos == DANMAKU_POS_BELOW);

    // Mid-fade (50 ms into 200 ms fade): useHeld == 1 -> published lastLayout MUST stay BELOW!
    int useHeldMid = overlayPosFadeStepEffective(&pf, aboveLay.effectivePos, 1, 0, 1, 0.05f);
    CHECK(useHeldMid == 1);
    overlayPublishDanmakuLayout(&aboveLay, &heldLay, useHeldMid, 1, &depth, &lastLayout);
    CHECK(lastLayout.effectivePos == DANMAKU_POS_BELOW);
    CHECK_NEAR(lastLayout.botElevDeg, belowLay.botElevDeg, 1e-4f);
    CHECK_NEAR(lastLayout.widthDeg, belowLay.widthDeg, 1e-4f);

    // Control-bar yield & toast/readout drop MUST still yield for BELOW mid-fade!
    float yieldMid = overlayComputeControlBarYieldVFrac(1, lastLayout.effectivePos,
                                                        lastLayout.botElevDeg, sBig, vBig, 0.0f);
    CHECK(yieldMid > 0.0f);
    float toastDropMid = overlayComputeToastDropDeg(1, lastLayout.effectivePos,
                                                    lastLayout.botElevDeg, 18.0f);
    CHECK(toastDropMid > 18.0f);

    // Zone ray hit test against surface built with lastLayout hits BELOW (negative elev), misses ABOVE!
    float sw = screenFlatWidth(sBig, 3.0f);
    float sh = sw * (9.0f / 16.0f);
    OverlaySurfaceGeom surfMid;
    CHECK(overlayComputeDanmakuZoneSurface(screenPose, sw, sh, 0.0f, 0, 1, 0, 3.0f, 0.0f,
                                           depth.midDistM, &lastLayout, &surfMid) == 1);
    float belowMidRad = ((belowLay.topElevDeg + belowLay.botElevDeg) * 0.5f) * (float)M_PI / 180.0f;
    float aboveMidRad = ((aboveLay.topElevDeg + aboveLay.botElevDeg) * 0.5f) * (float)M_PI / 180.0f;
    XrPosef aimBelow = { { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    Vec3 xAxis = { 1.0f, 0.0f, 0.0f };
    Vec3 yAxis = { 0.0f, 1.0f, 0.0f };
    aimBelow.orientation = axisAngleQuat(xAxis, belowMidRad);
    // At S=80 deg, ABOVE (W=100 deg) overlaps the upper picture (±40 deg), so aim at off-picture wing (+45 deg yaw)
    XrPosef aimAbove = { { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    aimAbove.orientation = quatMul(axisAngleQuat(yAxis, -45.0f * (float)M_PI / 180.0f),
                                   axisAngleQuat(xAxis, aboveMidRad));
    CHECK(overlayDanmakuZoneRayHit(aimBelow, &surfMid, &lastLayout, 0, NULL, NULL, NULL) == 1);
    CHECK(overlayDanmakuZoneRayHit(aimAbove, &surfMid, &lastLayout, 0, NULL, NULL, NULL) == 0);

    // Fade-out completes at 200 ms -> useHeld == 0 -> all consumers switch together to ABOVE!
    int useHeldDone = overlayPosFadeStepEffective(&pf, aboveLay.effectivePos, 1, 0, 1, 0.16f);
    CHECK(useHeldDone == 0);
    overlayPublishDanmakuLayout(&aboveLay, &heldLay, useHeldDone, 1, &depth, &lastLayout);
    CHECK(lastLayout.effectivePos == DANMAKU_POS_ABOVE);
    CHECK_NEAR(overlayComputeControlBarYieldVFrac(1, lastLayout.effectivePos,
                                                  lastLayout.botElevDeg, sBig, vBig, 0.0f),
               0.0f, 1e-5f);
    CHECK_NEAR(overlayComputeToastDropDeg(1, lastLayout.effectivePos,
                                          lastLayout.botElevDeg, 18.0f),
               18.0f, 1e-5f);
    OverlaySurfaceGeom surfDone;
    CHECK(overlayComputeDanmakuZoneSurface(screenPose, sw, sh, 0.0f, 0, 1, 0, 3.0f, 0.0f,
                                           depth.midDistM, &lastLayout, &surfDone) == 1);
    CHECK(overlayDanmakuZoneRayHit(aimAbove, &surfDone, &lastLayout, 0, NULL, NULL, NULL) == 1);
    CHECK(overlayDanmakuZoneRayHit(aimBelow, &surfDone, &lastLayout, 0, NULL, NULL, NULL) == 0);
}

// Part A A5 + A6: Strip never overlaps picture (min gap 1 deg; reduce rows first, then fallback
// to other side, then 1 row on default side with 1 deg gap); elevation limits (+55 / -50 deg)
// computed relative to the screen's own tilted plane orientation.
static void testPartAA5NonOverlapOrderAndA6TiltedScreenPlaneLimits(void) {
    OverlayDanmakuZoneConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.requestedPos = DANMAKU_POS_ABOVE;
    cfg.screenFovDeg = 50.0f;
    cfg.screenVFovDeg = 28.125f;
    cfg.screenDistM = 3.0f;
    cfg.cylinderSupported = 1;
    cfg.fontDeg = 1.4f;
    cfg.requestedOverhangDeg = 10.0f;
    cfg.requestedGapDeg = 1.0f;
    cfg.requestedRows = 3;

    OverlayDanmakuZoneLayout lay;

    // 1. A5 step 1: Tighten space gradually -> reduces rows 3 -> 2 -> 1 FIRST, never overlapping picture!
    //    V/2 = 14.0625 deg; 3 rows = 5.96 deg, 2 rows = 4.14 deg, 1 row = 2.32 deg.
    //    At elev = +35.0 deg: relTopLimit = 55 - 35 = 20.0 deg; budget above pic = 20.0 - 14.0625 = 5.9375 deg.
    //    With 1 deg gap: 3 rows needs 6.96 (no), 2 rows needs 5.14 (fits!).
    cfg.screenCenterElevDeg = 35.0f;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_ABOVE);
    CHECK(lay.rows == 2);
    CHECK_NEAR(lay.gapDeg, 1.0f, 1e-4f);
    CHECK_NEAR(lay.picOverlapBotFrac, 0.0f, 1e-4f);
    CHECK(lay.botElevDeg >= 14.0625f + 1.0f - 1e-3f);

    // At elev = +37.0 deg: budget above pic = 18.0 - 14.0625 = 3.9375 deg.
    // 2 rows + 1 deg = 5.14 (no), 1 row + 1 deg = 3.32 (fits!).
    cfg.screenCenterElevDeg = 37.0f;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_ABOVE);
    CHECK(lay.rows == 1);
    CHECK_NEAR(lay.gapDeg, 1.0f, 1e-4f);
    CHECK_NEAR(lay.picOverlapBotFrac, 0.0f, 1e-4f);

    // 2. A5 step 2: At elev = +38.0 deg: budget above pic = 17.0 - 14.0625 = 2.9375 deg < 3.32 deg ->
    //    falls back to BELOW with full 3 rows and 1 deg gap!
    cfg.screenCenterElevDeg = 38.0f;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_BELOW);
    CHECK((lay.clampMask & DANMAKU_CLAMP_FALLBACK_BELOW) != 0);
    CHECK(lay.rows == 3);
    CHECK_NEAR(lay.gapDeg, 1.0f, 1e-4f);
    CHECK_NEAR(lay.picOverlapBotFrac, 0.0f, 1e-4f);

    // 3. A5 step 3: Neither side fits (huge screen filling [-49 deg, +54 deg] -> V = 103 deg, elev = +2.5 deg) ->
    //    stays on requested/default side (ABOVE) with 1 row and exact 1.0 deg gap (never overlaps picture!).
    cfg.requestedPos = DANMAKU_POS_ABOVE;
    cfg.screenFovDeg = 90.0f;
    cfg.screenVFovDeg = 103.0f;
    cfg.screenCenterElevDeg = 2.5f;
    cfg.requestedRows = 3;
    cfg.requestedGapDeg = 1.0f;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_ABOVE);
    CHECK(lay.rows == 1);
    CHECK_NEAR(lay.gapDeg, 1.0f, 1e-4f);
    CHECK_NEAR(lay.picOverlapBotFrac, 0.0f, 1e-4f);
    CHECK_NEAR(lay.botElevDeg, 51.5f + 1.0f, 1e-3f);

    // 4. A6: Screen-plane relative limits depend on actual screen pitch:
    //    At elev = +35 deg, screen facing viewer (pitch = -35 deg) gives relLimit = 55 - 35 = 20.0 deg -> 2 rows fit.
    //    Vertical screen at same elev = +35 deg (pitch = 0 deg) has tan(alpha) = sin(20)/cos(55) ->
    //    alpha = atan(0.3420 / 0.5736) = 30.80 deg -> all 3 rows fit cleanly inside +55 deg world elevation!
    memset(&cfg, 0, sizeof(cfg));
    cfg.requestedPos = DANMAKU_POS_ABOVE;
    cfg.screenFovDeg = 50.0f;
    cfg.screenVFovDeg = 28.125f;
    cfg.screenCenterElevDeg = 35.0f;
    cfg.hasScreenPitch = 1;
    cfg.screenPitchDeg = -35.0f; // tilted toward viewer (G2 ON)
    cfg.screenDistM = 3.0f;
    cfg.cylinderSupported = 1;
    cfg.fontDeg = 1.4f;
    cfg.requestedOverhangDeg = 10.0f;
    cfg.requestedGapDeg = 1.0f;
    cfg.requestedRows = 3;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_ABOVE);
    CHECK(lay.rows == 2);

    cfg.screenPitchDeg = 0.0f; // vertical screen (G2 OFF)
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_ABOVE);
    CHECK(lay.rows == 3);
    CHECK_NEAR(lay.gapDeg, 1.0f, 1e-4f);

    // Tilted screen surface hinges ABOVE strip about screen's +X axis to face viewer origin (0,0,0)
    Vec3 xLocal = { 1.0f, 0.0f, 0.0f };
    Vec3 zLocal = { 0.0f, 0.0f, 1.0f };
    float elevRad = 30.0f * (float)M_PI / 180.0f;
    XrPosef tiltedScreen = {
        axisAngleQuat(xLocal, elevRad), // screenPosePitch == -30 deg, normal points at (0,0,0)
        { 0.0f, 3.0f * sinf(elevRad), -3.0f * cosf(elevRad) }
    };
    cfg.screenCenterElevDeg = 30.0f;
    cfg.screenPitchDeg = -30.0f;
    overlayResolveDanmakuZone(&cfg, &lay);
    float sw = screenFlatWidth(50.0f, 3.0f);
    float sh = sw * (9.0f / 16.0f);
    OverlaySurfaceGeom surf;
    CHECK(overlayComputeDanmakuZoneSurface(tiltedScreen, sw, sh, 0.0f, 0, 1, 0,
                                           3.0f, 30.0f, 2.0f, &lay, &surf) == 1);
    XrPosef stripPose = surf.useCylinder ? surf.axisPose : surf.quadPose;
    Vec3 stripN = quatRotate(stripPose.orientation, zLocal);
    Vec3 centerPos = { stripPose.position.x, stripPose.position.y, stripPose.position.z };
    Vec3 toViewer = vecNorm(vecSub((Vec3){ 0.0f, 0.0f, 0.0f }, centerPos));
    // Hinged strip centre normal points directly at viewer origin (< 1 deg error)
    CHECK(vecDot(stripN, toViewer) > cosf(1.0f * (float)M_PI / 180.0f));
}

// Part B (S1/S2): Surround danmaku band around viewer below screen — radius rule, vertical placement,
// head anchor (> 0.5 m re-anchor / recentre), 150 deg span, 12 deg end fades, real depth (no pop-out),
// ray pass-through, and N flat segments (<= 6 deg each) fallback.
static void testPartBSurroundDanmakuGeometryAnchorSegmentsAndHitPassThrough(void) {
    // 1. Radius rule (R6): R = clamp(screenDist - 0.4, 0.8, 1.8)
    CHECK_NEAR(overlaySurroundRadiusM(2.0f), 1.6f, 1e-4f);
    CHECK_NEAR(overlaySurroundRadiusM(2.2f), 1.8f, 1e-4f);
    CHECK_NEAR(overlaySurroundRadiusM(4.0f), 1.8f, 1e-4f);
    CHECK_NEAR(overlaySurroundRadiusM(8.0f), 1.8f, 1e-4f);
    CHECK_NEAR(overlaySurroundRadiusM(1.5f), 1.1f, 1e-4f);
    CHECK_NEAR(overlaySurroundRadiusM(1.2f), 0.8f, 1e-4f);
    CHECK_NEAR(overlaySurroundRadiusM(1.0f), 0.8f, 1e-4f);
    CHECK_NEAR(overlaySurroundRadiusM(0.8f), 0.8f, 1e-4f);

    // 2. Vertical placement vs screen bottom (3 rows, fontDeg = 1.4 -> height = 5.96 deg, halfH = 2.98 deg)
    float center = 0.0f, top = 0.0f, bot = 0.0f;
    // Centred screen (bot = -14.06 deg): top -25.02 <= -18.06 -> keeps default -28 deg centre
    overlayComputeSurroundVerticalBounds(-14.0625f, 3, 1.4f, &center, &top, &bot);
    CHECK_NEAR(center, -28.0f, 1e-3f);
    CHECK(top <= -14.0625f - OVERLAY_SURROUND_SCREEN_CLEARANCE_DEG + 1e-3f);
    CHECK_NEAR(top - bot, 5.96f, 1e-2f);

    // Raised screen (bot = +5.0 deg): keeps default -28 deg centre
    overlayComputeSurroundVerticalBounds(5.0f, 3, 1.4f, &center, &top, &bot);
    CHECK_NEAR(center, -28.0f, 1e-3f);

    // Lowered screen (bot = -28.0 deg): the top must stay <= -32.0 deg for the band levelled at any
    // head yaw within the 10 deg gaze margin, i.e. exactly -32.0 deg 10 deg off the band's level
    // azimuth -> centre -35.41 deg (top -32.43 deg at the gaze; -34.98 deg before the margin)
    overlayComputeSurroundVerticalBounds(-28.0f, 3, 1.4f, &center, &top, &bot);
    CHECK_NEAR(overlaySurroundWorldElevAtAzimuth(center, 0.5f * (top - bot),
                                                 OVERLAY_SURROUND_AUTO_GAZE_MARGIN_DEG, NULL), -32.0f, 1e-2f);
    CHECK_NEAR(top, -32.43f, 1e-2f);
    CHECK_NEAR(center, -35.41f, 1e-2f);
    CHECK(center > OVERLAY_SURROUND_MIN_CENTER_DEG);

    // Low screen (bot = -42.9 deg): with no margin 3 rows fit at centre -49.88 deg; the margin would
    // need more than the -50 deg floor, so it gives way: still 3 rows, centre at the floor.
    {
        OverlaySurroundEdgeProfile lowProf;
        memset(&lowProf, 0, sizeof(lowProf));
        lowProf.count = 1;
        lowProf.worldElevDeg[0] = -42.9f;
        int lowRows = 0;
        overlayComputeSurroundVerticalBoundsFromProfiles(&lowProf, NULL, 3, 1.4f, &lowRows, &center, &top, &bot);
        CHECK(lowRows == 3);
        CHECK_NEAR(center, OVERLAY_SURROUND_MIN_CENTER_DEG, 1e-4f);
        CHECK(top <= -42.9f - OVERLAY_SURROUND_SCREEN_CLEARANCE_DEG + 1e-3f);
    }

    // Extremely low screen (bot = -48.0 deg): clamps centre at -50.0 deg and accepts overlap
    overlayComputeSurroundVerticalBounds(-48.0f, 3, 1.4f, &center, &top, &bot);
    CHECK_NEAR(center, OVERLAY_SURROUND_MIN_CENTER_DEG, 1e-3f);

    // 3. Layout resolution: 150 deg span, 12 deg end fades, reuses strip rows (default 3), zero pic cutout
    OverlayDanmakuZoneConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.requestedPos = DANMAKU_POS_SURROUND;
    cfg.screenFovDeg = 50.0f;
    cfg.screenVFovDeg = 28.125f;
    cfg.screenCenterElevDeg = 0.0f;
    cfg.screenDistM = 3.0f;
    cfg.cylinderSupported = 1;
    cfg.fontDeg = 1.4f;
    cfg.requestedRows = 3;
    OverlayDanmakuZoneLayout lay;
    overlayResolveDanmakuZone(&cfg, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_SURROUND);
    CHECK_NEAR(lay.widthDeg, 150.0f, 1e-3f);
    CHECK_NEAR(lay.featherDeg, 12.0f, 1e-3f);
    CHECK(lay.rows == 3 && lay.trackCount == 3);
    CHECK(lay.isViewerCylinder == 1);
    CHECK(lay.picU0 > lay.picU1);

    // 4. Stereo depth: real geometry depth at surround radius, zero extra pop-out!
    OverlayDepthLayers dl;
    overlayComputeDepthLayersPctForViewer(0.60f, 1, 35.0f, 10.0f, 2.0f, 2.0f,
                                          DANMAKU_POS_SURROUND, 0, &dl);
    CHECK_NEAR(dl.farDistM, 1.6f, 1e-4f);
    CHECK_NEAR(dl.midDistM, 1.6f, 1e-4f);
    CHECK_NEAR(dl.nearDistM, 1.6f, 1e-4f);
    CHECK_NEAR(dl.farPhiDeg, 0.0f, 1e-5f);
    CHECK_NEAR(dl.midPhiDeg, 0.0f, 1e-5f);
    CHECK_NEAR(dl.nearPhiDeg, 0.0f, 1e-5f);

    // 5. Head anchor: does NOT move on <= 0.5 m head motion; re-anchors on > 0.5 m or forceReanchor (recentre)
    OverlaySurroundAnchor anchor;
    memset(&anchor, 0, sizeof(anchor));
    Vec3 h0 = { 0.0f, 1.5f, 0.0f };
    overlayUpdateSurroundAnchor(&anchor, h0, 1, 0);
    CHECK(anchor.valid == 1);
    CHECK_NEAR(anchor.pos.y, 1.5f, 1e-5f);

    Vec3 hSmall = { 0.30f, 1.60f, 0.20f }; // dist ~ 0.374 m <= 0.5 m
    overlayUpdateSurroundAnchor(&anchor, hSmall, 1, 0);
    CHECK_NEAR(anchor.pos.x, 0.0f, 1e-5f);

    Vec3 hFar = { 0.60f, 1.50f, 0.0f }; // dist = 0.60 m > 0.5 m
    overlayUpdateSurroundAnchor(&anchor, hFar, 1, 0);
    CHECK_NEAR(anchor.pos.x, 0.60f, 1e-5f);

    Vec3 hRecentre = { 0.65f, 1.52f, -0.05f }; // small move, but forceReanchor = 1
    overlayUpdateSurroundAnchor(&anchor, hRecentre, 1, 1);
    CHECK_NEAR(anchor.pos.x, 0.65f, 1e-5f);

    // 6. Surround surface: great-circle band centred on anchor in band frame B = yaw(az) * pitch(e).
    //    When cylinderSupported == 1, submits directly as a native pitched cylinder layer (no
    //    projection pass); when cylinderSupported == 0, uses the segmented projection path.
    Vec3 anchorPos = { 0.0f, 1.5f, 0.0f };
    float screenYaw = -30.0f * (float)M_PI / 180.0f; // screen 30 deg to right (+X, -Z)
    XrPosef screenRight = {
        axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, screenYaw),
        { 3.0f * sinf(-screenYaw), 1.5f, -3.0f * cosf(-screenYaw) }
    };
    OverlaySurfaceGeom surf;
    CHECK(overlayComputeSurroundSurface(anchorPos, screenRight, 3.0f, 1, &lay, &surf) == 1);
    CHECK(surf.useCylinder == 1 && surf.useConicalProjection == 0);
    OverlaySurfaceGeom surfNoCyl;
    CHECK(overlayComputeSurroundSurface(anchorPos, screenRight, 3.0f, 0, &lay, &surfNoCyl) == 1);
    CHECK(surfNoCyl.useCylinder == 0 && surfNoCyl.useConicalProjection == 1);
    CHECK_NEAR(surf.radius, 1.8f, 1e-4f);
    // The texture covers the band angles of the 150 deg (world azimuth) content window:
    // 2 atan(tan 75 cos 28) = 146.2 deg for a viewer facing its centre.
    CHECK_NEAR(surf.centralAngle, expectSurroundBandWidthDeg(-28.0f, 0.0f) * (float)M_PI / 180.0f, 1e-4f);
    CHECK_NEAR(expectSurroundBandWidthDeg(-28.0f, 0.0f), 146.23f, 0.02f);
    CHECK(surf.centralAngle < CYLINDER_MAX_ANGLE);
    CHECK_NEAR(surf.axisPose.position.x, anchorPos.x, 1e-4f);
    CHECK_NEAR(surf.axisPose.position.y, anchorPos.y, 1e-4f);
    CHECK_NEAR(surf.axisPose.position.z, anchorPos.z, 1e-4f);
    float bandElevRad = -28.0f * (float)M_PI / 180.0f;
    // Band axisPose is B = yaw(-30 deg) * pitch(-28 deg): band +X is horizontal, band +Y is pitched up
    Vec3 bandRight = quatRotate(surf.axisPose.orientation, (Vec3){ 1.0f, 0.0f, 0.0f });
    Vec3 bandUp = quatRotate(surf.axisPose.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });
    CHECK_NEAR(bandRight.y, 0.0f, 1e-4f);
    CHECK_NEAR(bandUp.x, sinf(screenYaw) * sinf(bandElevRad), 1e-4f);
    CHECK_NEAR(bandUp.y, cosf(bandElevRad), 1e-4f);
    CHECK_NEAR(bandUp.z, cosf(screenYaw) * sinf(bandElevRad), 1e-4f);
    // Band centre pose (quadPose) sits at 30 deg right, -28 deg elevation, distance r, facing anchorPos
    Vec3 bandCenter = { surf.quadPose.position.x, surf.quadPose.position.y, surf.quadPose.position.z };
    Vec3 fromAnchor = vecSub(bandCenter, anchorPos);
    CHECK_NEAR(sqrtf(vecDot(fromAnchor, fromAnchor)), surf.radius, 1e-3f);
    CHECK_NEAR(fromAnchor.x, surf.radius * cosf(bandElevRad) * sinf(30.0f * (float)M_PI / 180.0f), 1e-3f);
    CHECK_NEAR(fromAnchor.y, surf.radius * sinf(bandElevRad), 1e-3f);
    CHECK_NEAR(fromAnchor.z, -surf.radius * cosf(bandElevRad) * cosf(30.0f * (float)M_PI / 180.0f), 1e-3f);
    Vec3 toHead = vecNorm(vecSub(anchorPos, bandCenter));
    Vec3 bandNrm = quatRotate(surf.quadPose.orientation, (Vec3){ 0.0f, 0.0f, 1.0f });
    CHECK_NEAR(vecDot(bandNrm, toHead), 1.0f, 1e-4f);

    // 7. Pointer rays hit SURROUND 1:1 on the opaque text rows' band area (excluding headroom margin),
    //    and trigger press starts sphere drag (grip alone does not).
    XrPosef aimAtBand = identityPose(0.0f, 1.5f, 0.0f);
    aimAtBand.orientation = quatMul(
            axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, screenYaw),
            axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, -28.0f * (float)M_PI / 180.0f));
    float hitU = -1.0f, hitV = -1.0f;
    CHECK(overlayDanmakuZoneRayHit(aimAtBand, &surf, &lay, 0, &hitU, &hitV, NULL) == 1);
    CHECK_NEAR(hitU, 0.5f, 0.01f);
    CHECK_NEAR(hitV, 0.5f, 0.01f);

    // Ray aimed at the transparent +1 deg top headroom margin above topElevDeg MUST miss
    XrPosef aimHeadroom = identityPose(0.0f, 1.5f, 0.0f);
    aimHeadroom.orientation = quatMul(
            axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, screenYaw),
            axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, (lay.topElevDeg + 0.6f) * (float)M_PI / 180.0f));
    CHECK(overlayDanmakuZoneRayHit(aimHeadroom, &surf, &lay, 0, NULL, NULL, NULL) == 0);

    DanmakuZoneDragState ds;
    danmakuZoneDragInit(&ds);
    DanmakuZoneDragInput din;
    DanmakuZoneDragOutput dout;
    memset(&din, 0, sizeof(din));
    din.eligible = 1;
    din.triggerAdjustEnabled = 1;
    din.rayHitsOffPictureZone = 1;
    din.gripDown = 1; // grip alone hovers SURROUND, does not start trigger sphere drag
    din.aimPose = aimAtBand;
    din.aimPoseValid = 1;
    din.surroundAnchorPos = anchorPos;
    din.screenYawDeg = -30.0f;
    din.layout = lay;
    din.nowNs = 1000000000LL;
    din.dt = 0.016f;
    overlayStepDanmakuZoneDrag(&ds, &din, &dout);
    CHECK(dout.active == 0 && dout.hover == 1 && dout.claimRay == 1);

    // 8. Great-circle flat segments: 146.2 deg / 1.875 deg -> 78 watertight rectangular segments,
    //    distance R, midline in the great-circle plane through anchorPos (sin(elev) = sin(e)*cos(theta)),
    //    normal facing anchorPos everywhere, and glyph up == bandUp (zero roll relative to band)!
    OverlaySurroundSegment segs[OVERLAY_SURROUND_MAX_SEGMENTS];
    int nSeg = overlayBuildSurroundFlatSegments(&surf, segs, OVERLAY_SURROUND_MAX_SEGMENTS);
    CHECK(nSeg == 78);
    CHECK_NEAR(segs[0].u0, 0.0f, 1e-5f);
    CHECK_NEAR(segs[nSeg - 1].u1, 1.0f, 1e-5f);
    for (int i = 0; i < nSeg; i++) {
        CHECK_NEAR(segs[i].u1 - segs[i].u0, 1.0f / (float)nSeg, 1e-5f);
        CHECK(segs[i].width > 0.0f && segs[i].height > 0.0f);
        CHECK_NEAR(segs[i].topWidth, segs[i].botWidth, 1e-5f);
        CHECK_NEAR(segs[i].topWidth, segs[i].width, 1e-5f);
        // 3D distance from viewer anchor equals exact radius R = 1.8 m & great-circle midline y = R * sin(e) * cos(theta)
        float uMid = 0.5f * (segs[i].u0 + segs[i].u1);
        float thetaRad = (uMid - 0.5f) * surf.centralAngle;
        Vec3 segPos = { segs[i].pose.position.x, segs[i].pose.position.y, segs[i].pose.position.z };
        Vec3 segFromAnchor = vecSub(segPos, anchorPos);
        CHECK_NEAR(sqrtf(vecDot(segFromAnchor, segFromAnchor)), surf.radius, 1e-3f);
        CHECK_NEAR(segFromAnchor.y, surf.radius * sinf(bandElevRad) * cosf(thetaRad), 1e-3f);
        // Segment front normal (+Z rotated) points directly at viewer anchor!
        Vec3 nrm = quatRotate(segs[i].pose.orientation, (Vec3){ 0.0f, 0.0f, 1.0f });
        Vec3 toAnchor = vecNorm(vecSub(anchorPos, segPos));
        CHECK_NEAR(vecDot(nrm, toAnchor), 1.0f, 1e-3f);
        // Segment up (+Y rotated) matches band frame +Y (zero roll relative to great-circle band)
        Vec3 segUp = quatRotate(segs[i].pose.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });
        CHECK_NEAR(vecDot(segUp, bandUp), 1.0f, 1e-4f);
    }
}

// Part C (C4): ABOVE/BELOW danmaku strip and subtitles keep physical size relative to the screen
// during a distance push (receding with it), and keep position during a size change.
static void testPartCC4StripPhysicalSizeAndSubtitlePositionOnDistancePush(void) {
    // 1. ABOVE strip at D=3 m (S=50 deg, W_phys=2.798 m) pushed to D=6 m (S=26.25 deg, same W_phys):
    //    angular strip height, gap, and overhang halve so physical size in metres stays constant!
    float wPhys = screenFlatWidth(50.0f, 3.0f);
    float s6 = screenFovFromFlatWidth(wPhys, 6.0f);
    float v3 = overlayVerticalFovDeg(50.0f, 9.0f / 16.0f);
    float v6 = overlayVerticalFovDeg(s6, 9.0f / 16.0f);

    OverlayDanmakuZoneConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.requestedPos = DANMAKU_POS_ABOVE;
    cfg.screenFovDeg = 50.0f;
    cfg.screenVFovDeg = v3;
    cfg.screenDistM = 3.0f;
    cfg.cylinderSupported = 1;
    cfg.fontDeg = 1.4f;
    cfg.requestedOverhangDeg = 10.0f;
    cfg.requestedGapDeg = 1.0f;
    cfg.requestedRows = 3;

    OverlayDanmakuZoneLayout lay3, lay6;
    overlayResolveDanmakuZone(&cfg, &lay3);

    cfg.screenFovDeg = s6;
    cfg.screenVFovDeg = v6;
    cfg.screenDistM = 6.0f;
    overlayResolveDanmakuZone(&cfg, &lay6);

    CHECK(lay3.effectivePos == DANMAKU_POS_ABOVE && lay6.effectivePos == DANMAKU_POS_ABOVE);
    CHECK(lay3.rows == 3 && lay6.rows == 3);
    CHECK_NEAR(lay6.heightDeg, lay3.heightDeg * 0.5f, 1e-3f);
    CHECK_NEAR(lay6.gapDeg, lay3.gapDeg * 0.5f, 1e-3f);
    CHECK_NEAR(lay6.overhangDeg, lay3.overhangDeg * 0.5f, 1e-3f);
    CHECK_NEAR(lay6.texMarginV, lay3.texMarginV, 1e-4f);
    // Physical strip height at screen distance (D * heightRad) stays constant!
    float physH3 = 3.0f * (lay3.heightDeg * (float)M_PI / 180.0f);
    float physH6 = 6.0f * (lay6.heightDeg * (float)M_PI / 180.0f);
    CHECK_NEAR(physH6, physH3, 1e-3f);

    // 2. Subtitle physical position (vBotFrac / vTopFrac) stays constant across distance push 3 m -> 6 m
    SubtitleAvoidanceState av3, av6;
    subtitleAvoidanceReset(&av3);
    subtitleAvoidanceReset(&av6);
    float vt3 = 0.0f, vb3 = 0.0f, vt6 = 0.0f, vb6 = 0.0f;
    float aspect = 9.0f / 16.0f;
    float boxH3 = 50.0f * ((float)SUBTITLE_TEX_H / (float)SUBTITLE_TEX_W);
    float boxH6 = s6 * ((float)SUBTITLE_TEX_H / (float)SUBTITLE_TEX_W);
    float refFov3 = screenPhysicalRefFovDeg(50.0f, 3.0f);
    float refFov6 = screenPhysicalRefFovDeg(s6, 6.0f);
    CHECK_NEAR(refFov3, refFov6, 1e-3f);
    float effPos3 = 2.0f * ((50.0f * aspect) / (refFov3 * aspect));
    float effPos6 = 2.0f * ((s6 * aspect) / (refFov6 * aspect));
    overlayStepSubtitlePlacement(&av3, 50.0f, 50.0f * aspect, 0.0f, effPos3, boxH3,
                                 0, 0.0f, 0.0f, 0, 0.016f, &vt3, &vb3, NULL);
    overlayStepSubtitlePlacement(&av6, s6, s6 * aspect, 0.0f, effPos6, boxH6,
                                 0, 0.0f, 0.0f, 0, 0.016f, &vt6, &vb6, NULL);
    CHECK_NEAR(vb3, vb6, 1e-4f);
    CHECK_NEAR(vt3, vt6, 1e-4f);
}

// Round the viewer the dim over the sphere has a slot of its own: short of
// layers it goes right after the toast, before anything else optional, and
// never takes the sphere, the panel's furniture or the controls with it
static void testImmersiveDimDropsAfterToast(void) {
    enum {
        I_SPHERE_L = 0, I_SPHERE_R, I_DIM, I_SUBTITLE, I_BAR, I_PALETTE, I_MODEL,
        I_BADGE, I_RAY, I_CURSOR, I_TOAST, I_COUNT
    };
    int frame[I_COUNT];
    frame[I_SPHERE_L] = OVERLAY_SLOT_OTHER;
    frame[I_SPHERE_R] = OVERLAY_SLOT_OTHER;
    frame[I_DIM] = OVERLAY_SLOT_IMMERSIVE_DIM;
    frame[I_SUBTITLE] = OVERLAY_SLOT_SUBTITLE;
    frame[I_BAR] = OVERLAY_SLOT_OTHER;
    frame[I_PALETTE] = OVERLAY_SLOT_OTHER;
    frame[I_MODEL] = OVERLAY_SLOT_MODELS;
    frame[I_BADGE] = OVERLAY_SLOT_STICK_BADGE;
    frame[I_RAY] = OVERLAY_SLOT_OTHER;
    frame[I_CURSOR] = OVERLAY_SLOT_OTHER;
    frame[I_TOAST] = OVERLAY_SLOT_TOAST;
    int keep[I_COUNT];
    // All fit: all kept
    CHECK(overlayApplyLayerBudget(frame, I_COUNT, I_COUNT, keep) == I_COUNT);
    for (int i = 0; i < I_COUNT; i++) {
        CHECK(keep[i] == 1);
    }
    // One short: the toast
    CHECK(overlayApplyLayerBudget(frame, I_COUNT, I_COUNT - 1, keep) == I_COUNT - 1);
    CHECK(keep[I_TOAST] == 0 && keep[I_DIM] == 1);
    // Two short: the dim next, the models and the rest still up
    CHECK(overlayApplyLayerBudget(frame, I_COUNT, I_COUNT - 2, keep) == I_COUNT - 2);
    CHECK(keep[I_TOAST] == 0 && keep[I_DIM] == 0);
    CHECK(keep[I_MODEL] == 1 && keep[I_SUBTITLE] == 1 && keep[I_BADGE] == 1);
    CHECK(keep[I_SPHERE_L] == 1 && keep[I_SPHERE_R] == 1 && keep[I_BAR] == 1
          && keep[I_PALETTE] == 1 && keep[I_RAY] == 1 && keep[I_CURSOR] == 1);
    // Three short: then the ladder as before (the models)
    CHECK(overlayApplyLayerBudget(frame, I_COUNT, I_COUNT - 3, keep) == I_COUNT - 3);
    CHECK(keep[I_MODEL] == 0 && keep[I_SUBTITLE] == 1);
    // Without a toast in the frame the dim is the first to go
    frame[I_TOAST] = OVERLAY_SLOT_OTHER;
    CHECK(overlayApplyLayerBudget(frame, I_COUNT, I_COUNT - 1, keep) == I_COUNT - 1);
    CHECK(keep[I_DIM] == 0 && keep[I_TOAST] == 1 && keep[I_MODEL] == 1);
    // And before the contact glow of the flat screen's furniture
    int flat[3] = { OVERLAY_SLOT_GROUND_GLOW, OVERLAY_SLOT_IMMERSIVE_DIM, OVERLAY_SLOT_OTHER };
    int keep3[3];
    CHECK(overlayApplyLayerBudget(flat, 3, 2, keep3) == 2);
    CHECK(keep3[0] == 1 && keep3[1] == 0 && keep3[2] == 1);
}

// The probe of a frame turned down with the sphere in: the sphere's own
// layers alone, the dim left out wherever it is in the list
static void testKeepSphereAlone(void) {
    // [dimmer][sphere L][sphere R][dim][bar][ray]: the sphere at 1..3
    int frame[6] = { OVERLAY_SLOT_OTHER, OVERLAY_SLOT_OTHER, OVERLAY_SLOT_OTHER,
                     OVERLAY_SLOT_IMMERSIVE_DIM, OVERLAY_SLOT_OTHER, OVERLAY_SLOT_OTHER };
    int keep[6];
    CHECK(overlayKeepSphereAlone(frame, 6, 1, 3, keep) == 2);
    CHECK(keep[0] == 0 && keep[1] == 1 && keep[2] == 1);
    CHECK(keep[3] == 0 && keep[4] == 0 && keep[5] == 0);
    // A span that reaches over the dim still leaves it out
    CHECK(overlayKeepSphereAlone(frame, 6, 1, 4, keep) == 2);
    CHECK(keep[1] == 1 && keep[2] == 1 && keep[3] == 0);
    // A one-layer sphere (mono) at the front of the list
    int mono[3] = { OVERLAY_SLOT_OTHER, OVERLAY_SLOT_IMMERSIVE_DIM, OVERLAY_SLOT_TOAST };
    int keep3[3];
    CHECK(overlayKeepSphereAlone(mono, 3, 0, 1, keep3) == 1);
    CHECK(keep3[0] == 1 && keep3[1] == 0 && keep3[2] == 0);
    // An empty span keeps nothing
    CHECK(overlayKeepSphereAlone(frame, 6, 2, 2, keep) == 0);
    for (int i = 0; i < 6; i++) {
        CHECK(keep[i] == 0);
    }
    // A span past the list keeps only what is in it
    CHECK(overlayKeepSphereAlone(frame, 6, 4, 9, keep) == 2);
    CHECK(keep[3] == 0 && keep[4] == 1 && keep[5] == 1);
    // Nothing to go on
    CHECK(overlayKeepSphereAlone(NULL, 6, 1, 3, keep) == 0);
    CHECK(overlayKeepSphereAlone(frame, 6, 1, 3, NULL) == 0);
    CHECK(overlayKeepSphereAlone(frame, 0, 0, 1, keep) == 0);
}

// The models' layer with the ray drawn into it has a slot of its own: the ray
// and the cursor would go with it, which as quads of their own are never
// dropped, so a short frame never gives it up either, down to the last drop
// level; the pass that drew the ray into it left the quads out, so dropping
// it would leave no ray at all. The models alone still go where they always
// did. The probe of the sphere alone leaves it out like everything else
// outside the sphere.
static void testRayKeptAtEveryDropLevel(void) {
    enum {
        I_SPHERE_L = 0, I_SPHERE_R, I_DIM, I_SUBTITLE, I_PALETTE, I_DOCK, I_TOAST, I_MODELS,
        I_BADGE, I_COUNT
    };
    int frame[I_COUNT];
    frame[I_SPHERE_L] = OVERLAY_SLOT_OTHER;
    frame[I_SPHERE_R] = OVERLAY_SLOT_OTHER;
    frame[I_DIM] = OVERLAY_SLOT_IMMERSIVE_DIM;
    frame[I_SUBTITLE] = OVERLAY_SLOT_SUBTITLE;
    frame[I_PALETTE] = OVERLAY_SLOT_OTHER;
    frame[I_DOCK] = OVERLAY_SLOT_OTHER;
    frame[I_TOAST] = OVERLAY_SLOT_TOAST;
    frame[I_MODELS] = OVERLAY_SLOT_MODELS_POINTER;
    frame[I_BADGE] = OVERLAY_SLOT_STICK_BADGE;
    int keep[I_COUNT];
    CHECK(overlayApplyLayerBudget(frame, I_COUNT, I_COUNT, keep) == I_COUNT);
    // Toast, dim, subtitle, badge: four short and the models are still up
    CHECK(overlayApplyLayerBudget(frame, I_COUNT, I_COUNT - 4, keep) == I_COUNT - 4);
    CHECK(keep[I_TOAST] == 0 && keep[I_DIM] == 0 && keep[I_SUBTITLE] == 0
          && keep[I_BADGE] == 0);
    CHECK(keep[I_MODELS] == 1);
    // Every limit down to one, the last drop level and past it: every
    // optional layer goes, the models with the ray never do, and what is
    // left over the limit is only what is never dropped (the sphere, the
    // palette, the dock, the models with the ray)
    const int neverDropped = 5;
    for (int limit = I_COUNT; limit >= 1; limit--) {
        int kept = overlayApplyLayerBudget(frame, I_COUNT, limit, keep);
        CHECK(keep[I_MODELS] == 1);
        CHECK(kept == (limit > neverDropped ? limit : neverDropped));
        CHECK(keep[I_SPHERE_L] == 1 && keep[I_SPHERE_R] == 1 && keep[I_PALETTE] == 1
              && keep[I_DOCK] == 1);
    }
    CHECK(keep[I_TOAST] == 0 && keep[I_DIM] == 0 && keep[I_SUBTITLE] == 0
          && keep[I_BADGE] == 0);

    // Where the models could not carry it the ray is its own two quads, never
    // dropped either, and the models alone go: at every level there is a ray,
    // and at the last the quads cost one layer more than the models with it
    enum { Q_BEAM = I_COUNT, Q_DOT, Q_COUNT };
    int quads[Q_COUNT];
    for (int i = 0; i < I_COUNT; i++) {
        quads[i] = frame[i];
    }
    quads[I_MODELS] = OVERLAY_SLOT_MODELS;
    quads[Q_BEAM] = OVERLAY_SLOT_OTHER;
    quads[Q_DOT] = OVERLAY_SLOT_OTHER;
    int keepQ[Q_COUNT];
    for (int limit = Q_COUNT; limit >= 1; limit--) {
        int kept = overlayApplyLayerBudget(quads, Q_COUNT, limit, keepQ);
        CHECK(keepQ[Q_BEAM] == 1 && keepQ[Q_DOT] == 1);
        CHECK(kept == (limit > neverDropped + 1 ? limit : neverDropped + 1));
    }
    CHECK(keepQ[I_MODELS] == 0);
    // One short: the toast, never the models
    CHECK(overlayApplyLayerBudget(frame, I_COUNT, I_COUNT - 1, keep) == I_COUNT - 1);
    CHECK(keep[I_TOAST] == 0 && keep[I_MODELS] == 1 && keep[I_BADGE] == 1);

    // The models without the ray go where they always did: after the dim,
    // before the subtitle and the badge
    frame[I_MODELS] = OVERLAY_SLOT_MODELS;
    CHECK(overlayApplyLayerBudget(frame, I_COUNT, I_COUNT - 3, keep) == I_COUNT - 3);
    CHECK(keep[I_TOAST] == 0 && keep[I_DIM] == 0 && keep[I_MODELS] == 0);
    CHECK(keep[I_SUBTITLE] == 1 && keep[I_BADGE] == 1);

    // The sphere alone: the models, ray and all, are left out with the rest
    frame[I_MODELS] = OVERLAY_SLOT_MODELS_POINTER;
    CHECK(overlayKeepSphereAlone(frame, I_COUNT, I_SPHERE_L, I_SPHERE_R + 1, keep) == 2);
    CHECK(keep[I_SPHERE_L] == 1 && keep[I_SPHERE_R] == 1);
    CHECK(keep[I_MODELS] == 0 && keep[I_DIM] == 0 && keep[I_TOAST] == 0 && keep[I_BADGE] == 0);

    // The fullest frame of xr_layers.c's count: the head locked screen tab
    // with the models carrying the ray and the toast is 19, and sheds the
    // toast, the hover ring and the cog button to make 16, the models kept
    int tab[19];
    for (int i = 0; i < 19; i++) {
        tab[i] = OVERLAY_SLOT_OTHER;
    }
    tab[14] = OVERLAY_SLOT_COG_BUTTON;
    tab[15] = OVERLAY_SLOT_COG_CLOCK;
    tab[16] = OVERLAY_SLOT_COG_HOVER;
    tab[17] = OVERLAY_SLOT_MODELS_POINTER;
    tab[18] = OVERLAY_SLOT_TOAST;
    int keep19[19];
    CHECK(overlayApplyLayerBudget(tab, 19, 16, keep19) == 16);
    CHECK(keep19[18] == 0 && keep19[16] == 0 && keep19[14] == 0);
    CHECK(keep19[15] == 1 && keep19[17] == 1);
}

// Review Round 2 fixes: R2 (exact 16-layer adjusting budget & drop order with stick badge last),
// R6 (surround radius min 0.8 m), R7 (surround horizontal cos(elev) compensation),
// and R9 (ABOVE & BELOW strip physical invariance + subtitle bottom-anchored far legibility scaling).
static void testReviewRound2R2R6R7R9(void) {
    // --- R2: Layer budget with dimmer, ground grid, contact glow, ambilight glow, video (2),
    //         danmaku (3: shadow + 2 eyes), subtitles, palette, controller model, stick badge,
    //         ray + cursor (2), toast = 16 layers, plus sweep verifying exact drop order ---
    enum {
        IDX_DIMMER = 0,
        IDX_GROUND_GRID = 1,
        IDX_CONTACT_GLOW = 2,
        IDX_AMBI_GLOW = 3,
        IDX_VIDEO_L = 4,
        IDX_VIDEO_R = 5,
        IDX_DM_SHADOW = 6,
        IDX_DM_L = 7,
        IDX_DM_R = 8,
        IDX_SUBTITLE = 9,
        IDX_PALETTE = 10,
        IDX_CTRL_MODEL = 11,
        IDX_STICK_BADGE = 12,
        IDX_RAY = 13,
        IDX_CURSOR = 14,
        IDX_TOAST = 15,
        IDX_EXTRA_REQUIRED = 16
    };
    int scene16[16];
    scene16[IDX_DIMMER]       = OVERLAY_SLOT_OTHER;
    scene16[IDX_GROUND_GRID]  = OVERLAY_SLOT_GROUND_GRID;
    scene16[IDX_CONTACT_GLOW] = OVERLAY_SLOT_GROUND_GLOW;
    scene16[IDX_AMBI_GLOW]    = OVERLAY_SLOT_OTHER;
    scene16[IDX_VIDEO_L]      = OVERLAY_SLOT_OTHER;
    scene16[IDX_VIDEO_R]      = OVERLAY_SLOT_OTHER;
    scene16[IDX_DM_SHADOW]    = OVERLAY_SLOT_DANMAKU_SHADOW;
    scene16[IDX_DM_L]         = OVERLAY_SLOT_DANMAKU;
    scene16[IDX_DM_R]         = OVERLAY_SLOT_DANMAKU;
    scene16[IDX_SUBTITLE]     = OVERLAY_SLOT_SUBTITLE;
    scene16[IDX_PALETTE]      = OVERLAY_SLOT_OTHER;
    scene16[IDX_CTRL_MODEL]   = OVERLAY_SLOT_MODELS;
    scene16[IDX_STICK_BADGE]  = OVERLAY_SLOT_STICK_BADGE;
    scene16[IDX_RAY]          = OVERLAY_SLOT_OTHER;
    scene16[IDX_CURSOR]       = OVERLAY_SLOT_OTHER;
    scene16[IDX_TOAST]        = OVERLAY_SLOT_TOAST;

    int keep[24];
    // At hardware ceiling (16), all 16 layers fit cleanly!
    CHECK(overlayApplyLayerBudget(scene16, 16, 16, keep) == 16);
    for (int i = 0; i < 16; i++) {
        CHECK(keep[i] == 1);
    }

    // Drop 1 (budget 15): TOAST drops first; contact glow, ground grid, badge all kept
    CHECK(overlayApplyLayerBudget(scene16, 16, 15, keep) == 15);
    CHECK(keep[IDX_TOAST] == 0);
    CHECK(keep[IDX_CONTACT_GLOW] == 1 && keep[IDX_GROUND_GRID] == 1 && keep[IDX_STICK_BADGE] == 1);

    // Drop 2 (budget 14): CONTACT GLOW drops second; ground grid & badge kept
    CHECK(overlayApplyLayerBudget(scene16, 16, 14, keep) == 14);
    CHECK(keep[IDX_TOAST] == 0 && keep[IDX_CONTACT_GLOW] == 0);
    CHECK(keep[IDX_GROUND_GRID] == 1 && keep[IDX_STICK_BADGE] == 1);

    // Drop 3 (budget 13): GROUND GRID drops third; models & badge kept
    CHECK(overlayApplyLayerBudget(scene16, 16, 13, keep) == 13);
    CHECK(keep[IDX_TOAST] == 0 && keep[IDX_CONTACT_GLOW] == 0 && keep[IDX_GROUND_GRID] == 0);
    CHECK(keep[IDX_CTRL_MODEL] == 1 && keep[IDX_STICK_BADGE] == 1);

    // Drop 4 (budget 12): CONTROLLER MODEL drops fourth
    CHECK(overlayApplyLayerBudget(scene16, 16, 12, keep) == 12);
    CHECK(keep[IDX_CTRL_MODEL] == 0);
    CHECK(keep[IDX_DM_SHADOW] == 1 && keep[IDX_STICK_BADGE] == 1);

    // Drop 5 (budget 11): DANMAKU SHADOW drops fifth
    CHECK(overlayApplyLayerBudget(scene16, 16, 11, keep) == 11);
    CHECK(keep[IDX_DM_SHADOW] == 0);
    CHECK(keep[IDX_DM_L] == 1 && keep[IDX_DM_R] == 1 && keep[IDX_STICK_BADGE] == 1);

    // Drop 6..7 (budget 9): both DANMAKU eyes drop next; subtitles & badge kept
    CHECK(overlayApplyLayerBudget(scene16, 16, 9, keep) == 9);
    CHECK(keep[IDX_DM_L] == 0 && keep[IDX_DM_R] == 0);
    CHECK(keep[IDX_SUBTITLE] == 1 && keep[IDX_STICK_BADGE] == 1);

    // Drop 8 (budget 8): SUBTITLE drops before stick badge; STICK BADGE is STILL KEPT!
    CHECK(overlayApplyLayerBudget(scene16, 16, 8, keep) == 8);
    CHECK(keep[IDX_SUBTITLE] == 0);
    CHECK(keep[IDX_STICK_BADGE] == 1);

    // Drop 9 (budget 7): STICK BADGE drops LAST among all optional layers; required core (7) remains!
    CHECK(overlayApplyLayerBudget(scene16, 16, 7, keep) == 7);
    CHECK(keep[IDX_STICK_BADGE] == 0);
    CHECK(keep[IDX_DIMMER] == 1 && keep[IDX_AMBI_GLOW] == 1 && keep[IDX_VIDEO_L] == 1
          && keep[IDX_VIDEO_R] == 1 && keep[IDX_PALETTE] == 1
          && keep[IDX_RAY] == 1 && keep[IDX_CURSOR] == 1);

    // Realistic 17-layer overflow (e.g. second controller model or extra core layer at 16 cap):
    // TOAST drops first, NEVER the stick badge!
    int scene17[17];
    memcpy(scene17, scene16, sizeof(scene16));
    scene17[IDX_EXTRA_REQUIRED] = OVERLAY_SLOT_OTHER;
    CHECK(overlayApplyLayerBudget(scene17, 17, 16, keep) == 16);
    CHECK(keep[IDX_TOAST] == 0);
    CHECK(keep[IDX_STICK_BADGE] == 1 && keep[IDX_GROUND_GRID] == 1 && keep[IDX_CONTACT_GLOW] == 1);

    // --- R7 (great circle): midline arc length stays r * centralAngle (1:1 aspect, no cos(e) shrink);
    //     the central angle is the band-angle image of the 150 deg world-azimuth content window ---
    {
        const float testElevs[3] = { 0.0f, -28.0f, -50.0f };
        float refArcW = -1.0f;
        for (int ei = 0; ei < 3; ei++) {
            OverlayDanmakuZoneConfig sc;
            memset(&sc, 0, sizeof(sc));
            sc.requestedPos = DANMAKU_POS_SURROUND;
            sc.screenFovDeg = 50.0f;
            sc.screenVFovDeg = overlayVerticalFovDeg(50.0f, 9.0f / 16.0f);
            sc.screenDistM = 3.0f;
            sc.cylinderSupported = 1;
            sc.fontDeg = 1.4f;
            sc.requestedRows = 3;
            sc.surroundManual = 1;
            sc.surroundElevDeg = testElevs[ei];
            sc.surroundRadiusM = 1.8f;
            OverlayDanmakuZoneLayout sl;
            overlayResolveDanmakuZone(&sc, &sl);
            OverlaySurfaceGeom ss;
            CHECK(overlayComputeSurroundSurface((Vec3){ 0.0f, 1.5f, 0.0f },
                                                identityPose(0.0f, 1.5f, -3.0f),
                                                3.0f, 1, &sl, &ss) == 1);
            CHECK_NEAR(ss.quadWidth, 1.8f * ss.centralAngle, 1e-4f);
            CHECK_NEAR(ss.centralAngle,
                       expectSurroundBandWidthDeg(testElevs[ei], 0.0f) * ((float)M_PI / 180.0f), 1e-4f);
            if (refArcW < 0.0f) refArcW = ss.quadWidth;
            (void)refArcW;
        }
    }

    // --- R9: BOTH ABOVE and BELOW strips keep physical height & width across 2..12 m pushes ---
    float wPhys = screenFlatWidth(50.0f, 3.0f);
    float hPhys = wPhys * (9.0f / 16.0f);
    const int stripPositions[2] = { DANMAKU_POS_ABOVE, DANMAKU_POS_BELOW };
    const float testDists[5] = { 2.0f, 3.0f, 6.0f, 10.0f, 12.0f };
    for (int pi = 0; pi < 2; pi++) {
        float refPhysH = 0.0f;
        float refPhysW = 0.0f;
        for (int di = 0; di < 5; di++) {
            float d = testDists[di];
            float sFov = screenFovFromFlatWidth(wPhys, d);
            float vFov = overlayVerticalFovDeg(sFov, 9.0f / 16.0f);
            OverlayDanmakuZoneConfig cfg;
            memset(&cfg, 0, sizeof(cfg));
            cfg.requestedPos = stripPositions[pi];
            cfg.screenFovDeg = sFov;
            cfg.screenVFovDeg = vFov;
            cfg.screenDistM = d;
            cfg.cylinderSupported = 1;
            cfg.fontDeg = 1.4f;
            cfg.requestedOverhangDeg = 10.0f;
            cfg.requestedGapDeg = 1.5f;
            cfg.requestedRows = 3;

            OverlayDanmakuZoneLayout lay;
            overlayResolveDanmakuZone(&cfg, &lay);
            CHECK(lay.effectivePos == stripPositions[pi]);
            CHECK(lay.rows == 3);

            XrPosef sp = identityPose(0.0f, 0.0f, -d);
            OverlaySurfaceGeom surf;
            CHECK(overlayComputeDanmakuZoneSurface(sp, wPhys, hPhys, 0.0f, 0, 1, 0,
                                                   d, 0.0f, d - 0.05f, &lay, &surf) == 1);
            float physH = d * (lay.heightDeg * (float)M_PI / 180.0f);
            float physGap = d * (lay.gapDeg * (float)M_PI / 180.0f);
            float physOvh = d * (lay.overhangDeg * (float)M_PI / 180.0f);
            float physW = d * (lay.widthDeg * (float)M_PI / 180.0f);
            float expectedPhysW = d * (sFov * (float)M_PI / 180.0f) + 2.0f * physOvh;
            CHECK_NEAR(physW, expectedPhysW, 1e-3f);
            if (di == 0) {
                refPhysH = physH;
                refPhysW = physOvh;
            }
            CHECK_NEAR(physH, refPhysH, 1e-3f);
            CHECK_NEAR(physOvh, refPhysW, 1e-3f);
            CHECK_NEAR(physGap, 3.0f * (1.5f * (float)M_PI / 180.0f), 1e-3f);
        }
    }

    // Even 1-row SMALL (1.15 deg) strip at 12 m (heightDeg ~ 0.499 deg) still builds a valid surface!
    {
        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_ABOVE;
        cfg.screenFovDeg = screenFovFromFlatWidth(wPhys, 12.0f);
        cfg.screenVFovDeg = overlayVerticalFovDeg(cfg.screenFovDeg, 9.0f / 16.0f);
        cfg.screenDistM = 12.0f;
        cfg.cylinderSupported = 1;
        cfg.fontDeg = 1.15f;
        cfg.requestedOverhangDeg = 10.0f;
        cfg.requestedGapDeg = 1.0f;
        cfg.requestedRows = 1;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        OverlaySurfaceGeom surf;
        CHECK(overlayComputeDanmakuZoneSurface(identityPose(0.0f, 0.0f, -12.0f),
                                               wPhys, hPhys, 0.0f, 0, 1, 0,
                                               12.0f, 0.0f, 11.9f, &lay, &surf) == 1);
    }

    // --- R9: Subtitle bottom-anchored scaling on flat quad & curved cylinder at 8 m and 12 m ---
    for (int curved = 0; curved <= 1; curved++) {
        float d = 12.0f;
        float curFov = screenFovFromFlatWidth(wPhys, d);
        float scale = screenSubtitlePhysicalScale(curFov, d);
        CHECK(scale > 2.2f); // at 12 m, curFov/refFov ~ 0.26 -> scale ~ 2.3x to hit 0.6x angular floor!
        XrPosef sp = identityPose(0.0f, 0.2f, -d);
        float scrR = curved ? screenCurvatureRadius(d, 0.5f) : 0.0f;
        float scrW = curved ? screenCurvedArcWidth(curFov, d, 0.5f) : wPhys;
        float scrH = scrW * (9.0f / 16.0f);

        OverlaySurfaceGeom sBase, sGrown;
        CHECK(overlayComputeSurface(sp, scrW, scrH, scrR, curved, 1, 0, 0, 0.0f,
                                    d, 0.55f, 0.96f, 0.02f, &sBase) == 1);
        sGrown = sBase;
        overlayScaleSubtitleSurfaceBottomAnchored(sp, &sGrown, scale);

        CHECK_NEAR(sGrown.aspectRatio, sBase.aspectRatio, 1e-4f); // exact 1440:400 aspect preserved
        if (!curved) {
            CHECK(sGrown.useCylinder == 0);
            CHECK_NEAR(sGrown.quadWidth, sBase.quadWidth * scale, 1e-4f);
            CHECK_NEAR(sGrown.quadHeight, sBase.quadHeight * scale, 1e-4f);
            // Bottom edge Y is strictly anchored!
            float baseBotY = sBase.quadPose.position.y - sBase.quadHeight * 0.5f;
            float grownBotY = sGrown.quadPose.position.y - sGrown.quadHeight * 0.5f;
            CHECK_NEAR(grownBotY, baseBotY, 1e-4f);
        } else {
            CHECK(sGrown.useCylinder == 1);
            CHECK_NEAR(sGrown.centralAngle, sBase.centralAngle * scale, 1e-3f);
            float baseH = (sBase.radius * sBase.centralAngle) / sBase.aspectRatio;
            float grownH = (sGrown.radius * sGrown.centralAngle) / sGrown.aspectRatio;
            CHECK_NEAR(grownH, baseH * scale, 1e-3f);
            float baseBotY = sBase.axisPose.position.y - baseH * 0.5f;
            float grownBotY = sGrown.axisPose.position.y - grownH * 0.5f;
            CHECK_NEAR(grownBotY, baseBotY, 1e-3f);
        }
    }
}

static void testSubtitlesBelowScreenStackingFallbackAndCenterBugRegression(void) {
    const float aspect = 9.0f / 16.0f;
    const float distM = 3.0f;
    const float fovDeg = 50.0f;
    const float vFovDeg = overlayVerticalFovDeg(fovDeg, aspect);
    const float flatW = screenFlatWidth(fovDeg, distM);
    const float flatH = flatW * aspect;

    // 1. Flat screen: below-screen placement, 0.6 deg gap, width == screen width, zero extra pop-out
    {
        XrPosef sp = identityPose(0.0f, 0.0f, -distM);
        OverlaySubtitlePlacementConfig scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.posMode = SUBTITLE_POS_BELOW;
        scfg.active = 1;
        scfg.visible = 1;
        scfg.screenFovDeg = fovDeg;
        scfg.screenVFovDeg = vFovDeg;
        scfg.screenCenterElevDeg = 0.0f;
        scfg.screenPitchDeg = 0.0f;
        scfg.screenDistM = distM;
        scfg.contentHeightFrac = 0.36f;

        OverlaySubtitlePlacementLayout lay;
        overlayResolveSubtitleBelowPlacement(&scfg, &lay);
        CHECK(lay.placedBelow == 1);
        CHECK(lay.fallbackAbove == 0);
        CHECK_NEAR(lay.gapDeg, 0.6f, 1e-4f);
        CHECK_NEAR(lay.contentTopElevDeg, -vFovDeg * 0.5f - 0.6f, 1e-3f);
        CHECK(lay.contentBotElevDeg < lay.contentTopElevDeg);
        CHECK_NEAR(lay.belowReserveDeg, lay.gapDeg + lay.contentHeightDeg, 1e-4f);

        OverlaySurfaceGeom surf;
        CHECK(overlayComputeSubtitlePlaneSurface(sp, flatW, flatH, 0.0f, 0, 1, 0,
                                                 distM, &lay, &surf) == 1);
        CHECK(surf.useCylinder == 0);
        CHECK_NEAR(surf.quadWidth, flatW, 1e-4f); // max width == screen width
        CHECK_NEAR(surf.quadHeight, flatW * ((float)SUBTITLE_TEX_H / (float)SUBTITLE_TEX_W), 1e-4f);
        // Zero extra pop-out (stays strictly at screen plane depth + OVERLAY_PROUD_M)
        CHECK_NEAR(surf.quadPose.position.z, sp.position.z + OVERLAY_PROUD_M, 1e-4f);
        CHECK_NEAR(surf.quadPose.position.x, sp.position.x, 1e-4f);
        // Orientation matches screen plane exactly
        CHECK_NEAR(surf.quadPose.orientation.w, sp.orientation.w, 1e-4f);
        CHECK_NEAR(surf.quadPose.orientation.x, sp.orientation.x, 1e-4f);
        CHECK_NEAR(surf.quadPose.orientation.y, sp.orientation.y, 1e-4f);
        CHECK_NEAR(surf.quadPose.orientation.z, sp.orientation.z, 1e-4f);
        // Top of panel sits exactly 0.6 deg below screen bottom edge
        float quadTopY = surf.quadPose.position.y + surf.quadHeight * 0.5f;
        float expectedTopY = distM * tanf(atanf(-(flatH * 0.5f) / distM) - (0.6f * (float)M_PI / 180.0f));
        CHECK_NEAR(quadTopY, expectedTopY, 1e-4f);
        CHECK(quadTopY < -flatH * 0.5f); // strictly below picture!
    }

    // 2. Curved screen: coaxial cylinder matching screen curve, zero extra pop-out, exact 0.6 deg gap
    {
        float curve = 0.60f;
        float scrR = screenCurvatureRadius(distM, curve);
        float scrW = screenCurvedArcWidth(fovDeg, distM, curve);
        float scrH = scrW * aspect;
        float fit = cylinderFit(scrW, scrR);
        float drawnH = scrH * fit;
        float curFov = screenFovFromPlacement(scrW, distM, scrR, 1);
        // The picture's vertical angle as the renderer takes it (curved: the drawn height), whose
        // bottom is the drawn edge's; the flat formula off the curved horizontal angle is not
        float curVFov = overlayPictureVFovDeg(curFov, aspect, scrW, scrR, 1, distM);
        CHECK_NEAR(-0.5f * curVFov, atanf(-(drawnH * 0.5f) / distM) * 180.0f / (float)M_PI, 1e-3f);
        CHECK(fabsf(overlayVerticalFovDeg(curFov, aspect) - curVFov) > 1.0f);
        XrPosef sp = identityPose(0.0f, 0.0f, -distM);

        OverlaySubtitlePlacementConfig scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.posMode = SUBTITLE_POS_BELOW;
        scfg.active = 1;
        scfg.visible = 1;
        scfg.screenFovDeg = curFov;
        scfg.screenVFovDeg = curVFov;
        scfg.screenDistM = distM;
        scfg.contentHeightFrac = 0.36f;

        OverlaySubtitlePlacementLayout lay;
        overlayResolveSubtitleBelowPlacement(&scfg, &lay);
        CHECK(lay.placedBelow == 1);

        OverlaySurfaceGeom surf;
        CHECK(overlayComputeSubtitlePlaneSurface(sp, scrW, scrH, scrR, 1, 1, 0,
                                                 distM, &lay, &surf) == 1);
        CHECK(surf.useCylinder == 1);
        CHECK_NEAR(surf.radius, scrR - OVERLAY_PROUD_M, 1e-4f); // zero extra pop-out
        CHECK_NEAR(surf.centralAngle, cylinderAngle(scrW, scrR), 1e-4f); // matches screen width
        float cylH = (surf.radius * surf.centralAngle) / surf.aspectRatio;
        float cylTopY = surf.axisPose.position.y + cylH * 0.5f;
        float scale = surf.radius / scrR;
        float expectedTopY = distM * tanf(atanf(-(drawnH * 0.5f) / distM) - (0.6f * (float)M_PI / 180.0f)) * scale;
        CHECK_NEAR(cylTopY, expectedTopY, 1e-3f);
        CHECK(cylTopY < -(drawnH * 0.5f) * scale);
    }

    // 3. Tilted screen (G2 face-viewer: elev = +20 deg, pitch = -20 deg): follows screen plane orientation
    {
        float elevRad = 20.0f * (float)M_PI / 180.0f;
        XrPosef sp;
        sp.position.x = 0.0f;
        sp.position.y = distM * sinf(elevRad);
        sp.position.z = -distM * cosf(elevRad);
        // Real G2 face-viewer orientation at +20 deg elevation -> screen normal pitches -20 deg down toward viewer
        sp.orientation = screenComputeFacingOrientation(
                (Vec3){ sp.position.x, sp.position.y, sp.position.z },
                (Vec3){ 0.0f, 0.0f, 0.0f }, 0.0f, 0.0f, 0.0f);

        float outD = 0.0f, outFov = 0.0f, outVFov = 0.0f, outElev = 0.0f, outPitch = 0.0f;
        overlayComputeSubtitleScreenContext(sp, 0, 0, (Vec3){ 0.0f, 0.5f, 0.0f },
                                            flatW, aspect, 0.0f, 0, distM,
                                            &outD, &outFov, &outVFov, &outElev, &outPitch);
        CHECK_NEAR(outElev, 20.0f, 0.1f);
        CHECK_NEAR(outPitch, -20.0f, 0.1f);

        OverlaySubtitlePlacementConfig scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.posMode = SUBTITLE_POS_BELOW;
        scfg.active = 1;
        scfg.visible = 1;
        scfg.screenFovDeg = outFov;
        scfg.screenVFovDeg = outVFov;
        scfg.screenCenterElevDeg = outElev;
        scfg.screenPitchDeg = outPitch;
        scfg.screenDistM = outD;
        scfg.contentHeightFrac = 0.36f;

        OverlaySubtitlePlacementLayout lay;
        overlayResolveSubtitleBelowPlacement(&scfg, &lay);
        CHECK(lay.placedBelow == 1);

        OverlaySurfaceGeom surf;
        CHECK(overlayComputeSubtitlePlaneSurface(sp, flatW, flatH, 0.0f, 0, 1, 0,
                                                 outD, &lay, &surf) == 1);
        CHECK(surf.useCylinder == 0);
        // Subtitle quad shares the tilted screen's exact orientation
        CHECK_NEAR(surf.quadPose.orientation.x, sp.orientation.x, 1e-4f);
        CHECK_NEAR(surf.quadPose.orientation.w, sp.orientation.w, 1e-4f);
        // Offset from screenPose along screen's local normal (+Z rotated) is exactly OVERLAY_PROUD_M (zero extra pop-out)
        Vec3 delta = {
            surf.quadPose.position.x - sp.position.x,
            surf.quadPose.position.y - sp.position.y,
            surf.quadPose.position.z - sp.position.z,
        };
        Vec3 localFwd = quatRotate(sp.orientation, (Vec3){ 0.0f, 0.0f, 1.0f });
        float normalDot = delta.x * localFwd.x + delta.y * localFwd.y + delta.z * localFwd.z;
        CHECK_NEAR(normalDot, OVERLAY_PROUD_M, 1e-4f);
        // Offset along screen's local down (-Y rotated) is strictly positive (sits below tilted screen)
        Vec3 localUp = quatRotate(sp.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });
        float upDot = delta.x * localUp.x + delta.y * localUp.y + delta.z * localUp.z;
        CHECK(upDot < -flatH * 0.5f);
    }

    // 4. Stacking order below screen: Picture -> Subtitles -> BELOW danmaku -> Transport bar (zero overlap!)
    {
        OverlaySubtitlePlacementConfig scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.posMode = SUBTITLE_POS_BELOW;
        scfg.active = 1;
        scfg.visible = 1;
        scfg.screenFovDeg = fovDeg;
        scfg.screenVFovDeg = vFovDeg;
        scfg.screenDistM = distM;
        scfg.contentHeightFrac = 0.36f;

        OverlaySubtitlePlacementLayout subLay;
        overlayResolveSubtitleBelowPlacement(&scfg, &subLay);
        CHECK(subLay.placedBelow == 1);

        OverlayDanmakuZoneConfig dcfg;
        memset(&dcfg, 0, sizeof(dcfg));
        dcfg.requestedPos = DANMAKU_POS_BELOW;
        dcfg.screenFovDeg = fovDeg;
        dcfg.screenVFovDeg = vFovDeg;
        dcfg.screenDistM = distM;
        dcfg.cylinderSupported = 1;
        dcfg.fontDeg = 1.4f;
        dcfg.requestedOverhangDeg = 10.0f;
        dcfg.requestedGapDeg = 1.0f;
        dcfg.requestedRows = 3;
        dcfg.belowTopOffsetDeg = subLay.belowReserveDeg;

        OverlayDanmakuZoneLayout dmLay;
        overlayResolveDanmakuZone(&dcfg, &dmLay);
        CHECK(dmLay.effectivePos == DANMAKU_POS_BELOW);
        // Picture bottom > Subtitle top > Subtitle bottom > BELOW danmaku top > BELOW danmaku bottom
        float picBot = -vFovDeg * 0.5f;
        CHECK(subLay.contentTopElevDeg < picBot - 0.5f);
        CHECK(dmLay.topElevDeg <= subLay.contentBotElevDeg - 0.95f);
        CHECK(dmLay.botElevDeg < dmLay.topElevDeg);

        // Transport bar yields below BOTH subtitles and BELOW danmaku (no overlap!)
        float yieldWithDm = overlayComputeControlBarYieldVFracWithSubtitle(
                1, dmLay.effectivePos, dmLay.botElevDeg,
                subLay.placedBelow, subLay.contentBotElevDeg,
                fovDeg, vFovDeg, 0.0f);
        CHECK(yieldWithDm > 0.0f && yieldWithDm <= TRANSPORT_YIELD_VFRAC_MAX);
        // Verify bar top in angular elevation sits strictly below dmLay.botElevDeg
        float stripHFrac = (1.0f - 2.0f * TRANSPORT_MARGIN_FRAC)
                * ((float)TRANSPORT_HEIGHT / (float)TRANSPORT_WIDTH) * (16.0f / 9.0f);
        float barTopV = 1.0f - TRANSPORT_MARGIN_FRAC * (16.0f / 9.0f) - stripHFrac + yieldWithDm;
        float tanHalfV = tanf((vFovDeg * 0.5f) * (float)M_PI / 180.0f);
        float barTopElev = atanf((1.0f - 2.0f * barTopV) * tanHalfV) * (180.0f / (float)M_PI);
        CHECK(barTopElev < dmLay.botElevDeg - 0.5f);

        // Without BELOW danmaku, transport bar still yields strictly below subtitles!
        float yieldSubOnly = overlayComputeControlBarYieldVFracWithSubtitle(
                0, DANMAKU_POS_ABOVE, 0.0f,
                subLay.placedBelow, subLay.contentBotElevDeg,
                fovDeg, vFovDeg, 0.0f);
        CHECK(yieldSubOnly > 0.0f && yieldSubOnly < yieldWithDm);
        float barTopVSub = 1.0f - TRANSPORT_MARGIN_FRAC * (16.0f / 9.0f) - stripHFrac + yieldSubOnly;
        float barTopElevSub = atanf((1.0f - 2.0f * barTopVSub) * tanHalfV) * (180.0f / (float)M_PI);
        CHECK(barTopElevSub < subLay.contentBotElevDeg - 0.5f);
    }

    // 5. Fallback ABOVE when below hits -50 deg world limit (alone AND above ABOVE danmaku strip)
    {
        // Lowered screen at -33 deg (tilted to face viewer, pitch = +33 deg):
        // picBot world elevation = -33 - 14.76 = -47.76 deg -> only ~2.24 deg room above -50 deg!
        OverlaySubtitlePlacementConfig scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.posMode = SUBTITLE_POS_BELOW;
        scfg.active = 1;
        scfg.visible = 1;
        scfg.screenFovDeg = fovDeg;
        scfg.screenVFovDeg = vFovDeg;
        scfg.screenCenterElevDeg = -33.0f;
        scfg.screenPitchDeg = 33.0f;
        scfg.screenDistM = distM;
        scfg.contentHeightFrac = 0.36f;

        OverlaySubtitlePlacementLayout layAlone;
        overlayResolveSubtitleBelowPlacement(&scfg, &layAlone);
        CHECK(layAlone.placedBelow == 0);
        CHECK(layAlone.fallbackAbove == 1);
        CHECK(layAlone.aboveDanmakuAnchored == 0);
        CHECK_NEAR(layAlone.belowReserveDeg, 0.0f, 1e-4f);
        CHECK_NEAR(layAlone.contentBotElevDeg, vFovDeg * 0.5f + layAlone.gapDeg, 1e-3f);

        // With active ABOVE danmaku strip, subtitles stack ABOVE the ABOVE danmaku strip!
        OverlayDanmakuZoneConfig dcfg;
        memset(&dcfg, 0, sizeof(dcfg));
        dcfg.requestedPos = DANMAKU_POS_ABOVE;
        dcfg.screenFovDeg = fovDeg;
        dcfg.screenVFovDeg = vFovDeg;
        dcfg.screenCenterElevDeg = -33.0f;
        dcfg.screenPitchDeg = 33.0f;
        dcfg.screenDistM = distM;
        dcfg.cylinderSupported = 1;
        dcfg.fontDeg = 1.4f;
        dcfg.requestedOverhangDeg = 10.0f;
        dcfg.requestedGapDeg = 1.0f;
        dcfg.requestedRows = 3;
        OverlayDanmakuZoneLayout dmAbove;
        overlayResolveDanmakuZone(&dcfg, &dmAbove);
        CHECK(dmAbove.effectivePos == DANMAKU_POS_ABOVE);

        scfg.aboveDanmakuActive = 1;
        scfg.aboveDanmakuTopElevDeg = dmAbove.topElevDeg;
        OverlaySubtitlePlacementLayout layAboveDm;
        overlayResolveSubtitleBelowPlacement(&scfg, &layAboveDm);
        CHECK(layAboveDm.placedBelow == 0);
        CHECK(layAboveDm.fallbackAbove == 1);
        CHECK(layAboveDm.aboveDanmakuAnchored == 1);
        CHECK_NEAR(layAboveDm.contentBotElevDeg, dmAbove.topElevDeg + layAboveDm.gapDeg, 1e-3f);
        CHECK(layAboveDm.contentBotElevDeg > dmAbove.topElevDeg + 0.5f);

        // Verify surface places visible text bottom strictly above the ABOVE danmaku strip
        XrPosef sp = identityPose(0.0f, 0.0f, -distM);
        OverlaySurfaceGeom surfAbove;
        CHECK(overlayComputeSubtitlePlaneSurface(sp, flatW, flatH, 0.0f, 0, 1, 0,
                                                 distM, &layAboveDm, &surfAbove) == 1);
        float panelTopY = surfAbove.quadPose.position.y + surfAbove.quadHeight * 0.5f;
        float visibleBotY = panelTopY - surfAbove.quadHeight * layAboveDm.contentHeightFrac;
        float expectedBotY = distM * tanf(layAboveDm.contentBotElevDeg * (float)M_PI / 180.0f);
        CHECK_NEAR(visibleBotY, expectedBotY, 1e-3f);
    }

    // 6. Regression test for the centre-of-screen subtitle bug:
    //    (a) Head-locked mode with standing headPos.y = +1.5 m must NOT compute negative elevation!
    {
        XrPosef viewSp = identityPose(0.0f, 0.0f, -distM);
        float d = 0.0f, curFov = 0.0f, vFov = 0.0f, elev = 99.0f, pitch = 99.0f;
        overlayComputeSubtitleScreenContext(viewSp, 1, 0, (Vec3){ 0.0f, 1.5f, 0.0f },
                                            flatW, aspect, 0.0f, 0, distM,
                                            &d, &curFov, &vFov, &elev, &pitch);
        CHECK_NEAR(elev, 0.0f, 1e-4f);
        CHECK_NEAR(pitch, 0.0f, 1e-4f);
        CHECK_NEAR(vFov, overlayVerticalFovDeg(curFov, aspect), 1e-3f);
    }
    //    (b) World-locked mode with shifted headPos.y = +1.2 m uses canonical (0,0,0) origin
    {
        XrPosef worldSp = identityPose(0.0f, 0.0f, -distM);
        float d = 0.0f, curFov = 0.0f, vFov = 0.0f, elev = 99.0f, pitch = 99.0f;
        overlayComputeSubtitleScreenContext(worldSp, 0, 0, (Vec3){ 0.0f, 1.2f, 0.0f },
                                            flatW, aspect, 0.0f, 0, distM,
                                            &d, &curFov, &vFov, &elev, &pitch);
        CHECK_NEAR(elev, 0.0f, 1e-4f);
    }
    //    (c) Legacy INSIDE mode on a lowered screen (-18 deg) or Giant 80 deg screen MUST NOT
    //        hoist subtitles to the middle of the picture (old -16 deg clamp pushed vBot to ~0.50!).
    {
        SubtitleAvoidanceState avoid;
        subtitleAvoidanceReset(&avoid);
        float vTop = 0.0f, vBot = 0.0f;
        overlayStepSubtitlePlacement(&avoid, 50.0f, vFovDeg, -18.0f, 2.0f, 7.5f,
                                     0, -90.0f, -90.0f, 0, 0.016f,
                                     &vTop, &vBot, NULL);
        CHECK(vBot >= 0.70f); // stays in lower portion, NEVER hoisted to center (~0.50)!

        subtitleAvoidanceReset(&avoid);
        float giantVFov = overlayVerticalFovDeg(80.0f, aspect);
        overlayStepSubtitlePlacement(&avoid, 80.0f, giantVFov, -8.0f, 2.0f, 11.0f,
                                     0, -90.0f, -90.0f, 0, 0.016f,
                                     &vTop, &vBot, NULL);
        CHECK(vBot >= 0.70f);
    }
}

static void testReviewRound3T1T2T3T4T7T8(void) {
    const float fovDeg = 50.0f;
    const float distM = 3.0f;
    const float aspect = 9.0f / 16.0f;
    const float vFovDeg = overlayVerticalFovDeg(fovDeg, aspect);
    const float flatW = screenFlatWidth(fovDeg, distM);
    const float flatH = flatW * aspect;

    // --- T1a: Stable below-screen subtitle slot (1-line -> 2-line -> 1-line leaves bar & strip unchanged) ---
    {
        const float twoLineReserveFrac = 0.39f;
        const float threeLineReserveFrac = 0.57f;
        const float cueFracs[3] = { 0.22f, 0.39f, 0.22f }; // 1-line -> 2-line -> 1-line
        float barYields[3] = { 0 };
        float dmTops[3] = { 0 };
        float dmBots[3] = { 0 };
        float subReserves[3] = { 0 };
        float subSlotBots[3] = { 0 };

        DanmakuStripSideState sideSt;
        overlayStripSideInit(&sideSt);

        for (int i = 0; i < 3; i++) {
            OverlaySubtitlePlacementConfig scfg;
            memset(&scfg, 0, sizeof(scfg));
            scfg.posMode = SUBTITLE_POS_BELOW;
            scfg.active = 1;
            scfg.visible = 1;
            scfg.screenFovDeg = fovDeg;
            scfg.screenVFovDeg = vFovDeg;
            scfg.screenDistM = distM;
            scfg.contentHeightFrac = cueFracs[i];
            scfg.reserveHeightFrac = twoLineReserveFrac;

            OverlaySubtitlePlacementLayout subLay;
            overlayResolveSubtitleBelowPlacement(&scfg, &subLay);
            CHECK(subLay.placedBelow == 1);
            subReserves[i] = subLay.belowReserveDeg;
            subSlotBots[i] = subLay.slotBotElevDeg;

            OverlayDanmakuZoneConfig dcfg;
            memset(&dcfg, 0, sizeof(dcfg));
            dcfg.requestedPos = DANMAKU_POS_BELOW;
            dcfg.screenFovDeg = fovDeg;
            dcfg.screenVFovDeg = vFovDeg;
            dcfg.screenDistM = distM;
            dcfg.cylinderSupported = 1;
            dcfg.fontDeg = 1.4f;
            dcfg.requestedOverhangDeg = 10.0f;
            dcfg.requestedGapDeg = 1.0f;
            dcfg.requestedRows = 3;
            dcfg.belowTopOffsetDeg = subLay.belowReserveDeg;

            OverlayDanmakuZoneLayout dmLay;
            overlayResolveDanmakuZoneWithSideLatch(&dcfg, &sideSt, &dmLay);
            CHECK(dmLay.effectivePos == DANMAKU_POS_BELOW);
            dmTops[i] = dmLay.topElevDeg;
            dmBots[i] = dmLay.botElevDeg;

            barYields[i] = overlayComputeControlBarYieldVFracWithSubtitle(
                    1, dmLay.effectivePos, dmLay.botElevDeg,
                    subLay.placedBelow, subLay.slotBotElevDeg,
                    fovDeg, vFovDeg, 0.0f);
        }
        // 1-line -> 2-line -> 1-line MUST leave reserve, slot bottom, BELOW strip, and bar IDENTICAL!
        CHECK_NEAR(subReserves[0], subReserves[1], 1e-5f);
        CHECK_NEAR(subReserves[1], subReserves[2], 1e-5f);
        CHECK_NEAR(subSlotBots[0], subSlotBots[1], 1e-5f);
        CHECK_NEAR(subSlotBots[1], subSlotBots[2], 1e-5f);
        CHECK_NEAR(dmTops[0], dmTops[1], 1e-5f);
        CHECK_NEAR(dmTops[1], dmTops[2], 1e-5f);
        CHECK_NEAR(dmBots[0], dmBots[1], 1e-5f);
        CHECK_NEAR(dmBots[1], dmBots[2], 1e-5f);
        CHECK_NEAR(barYields[0], barYields[1], 1e-5f);
        CHECK_NEAR(barYields[1], barYields[2], 1e-5f);

        // Bar without BELOW danmaku also stays bit-identical across 1-line -> 2-line -> 1-line!
        float barSubOnly0 = overlayComputeControlBarYieldVFracWithSubtitle(
                0, DANMAKU_POS_ABOVE, 0.0f, 1, subSlotBots[0], fovDeg, vFovDeg, 0.0f);
        float barSubOnly1 = overlayComputeControlBarYieldVFracWithSubtitle(
                0, DANMAKU_POS_ABOVE, 0.0f, 1, subSlotBots[1], fovDeg, vFovDeg, 0.0f);
        float barSubOnly2 = overlayComputeControlBarYieldVFracWithSubtitle(
                0, DANMAKU_POS_ABOVE, 0.0f, 1, subSlotBots[2], fovDeg, vFovDeg, 0.0f);
        CHECK_NEAR(barSubOnly0, barSubOnly1, 1e-5f);
        CHECK_NEAR(barSubOnly1, barSubOnly2, 1e-5f);

        // 3-line promotion expands reserve cleanly; subtitles OFF -> zero reserve!
        OverlaySubtitlePlacementConfig scfg3;
        memset(&scfg3, 0, sizeof(scfg3));
        scfg3.posMode = SUBTITLE_POS_BELOW;
        scfg3.active = 1;
        scfg3.visible = 1;
        scfg3.screenFovDeg = fovDeg;
        scfg3.screenVFovDeg = vFovDeg;
        scfg3.screenDistM = distM;
        scfg3.contentHeightFrac = threeLineReserveFrac;
        scfg3.reserveHeightFrac = threeLineReserveFrac;
        OverlaySubtitlePlacementLayout lay3;
        overlayResolveSubtitleBelowPlacement(&scfg3, &lay3);
        CHECK(lay3.placedBelow == 1);
        CHECK(lay3.belowReserveDeg > subReserves[0] + 1.0f);

        OverlaySubtitlePlacementConfig scfgOff;
        memset(&scfgOff, 0, sizeof(scfgOff));
        scfgOff.posMode = SUBTITLE_POS_BELOW;
        scfgOff.active = 0;
        scfgOff.visible = 0;
        scfgOff.screenFovDeg = fovDeg;
        scfgOff.screenVFovDeg = vFovDeg;
        scfgOff.screenDistM = distM;
        OverlaySubtitlePlacementLayout layOff;
        overlayResolveSubtitleBelowPlacement(&scfgOff, &layOff);
        CHECK(layOff.placedBelow == 0);
        CHECK_NEAR(layOff.belowReserveDeg, 0.0f, 1e-5f);
    }

    // --- T1b / U2: Side latch + 2 deg hysteresis + >0.5 deg belowTopOffsetDeg re-decision ---
    {
        DanmakuStripSideState sideSt;
        overlayStripSideInit(&sideSt);

        // At elev = -27.5 deg (tilted pitch = +27.5 deg), picBot world = -42.26 deg -> 7.74 deg room above -50 deg.
        // With stable 2-line reserve = 4.0 deg, availBelow = 3.74 deg >= minNeeded (3.32 deg) -> latches BELOW!
        OverlayDanmakuZoneConfig dcfg;
        memset(&dcfg, 0, sizeof(dcfg));
        dcfg.requestedPos = DANMAKU_POS_BELOW;
        dcfg.screenFovDeg = fovDeg;
        dcfg.screenVFovDeg = vFovDeg;
        dcfg.screenCenterElevDeg = -27.5f;
        dcfg.hasScreenPitch = 1;
        dcfg.screenPitchDeg = 27.5f;
        dcfg.screenDistM = distM;
        dcfg.cylinderSupported = 1;
        dcfg.fontDeg = 1.4f;
        dcfg.requestedOverhangDeg = 10.0f;
        dcfg.requestedGapDeg = 1.0f;
        dcfg.requestedRows = 3;
        dcfg.belowTopOffsetDeg = 4.0f;

        OverlayDanmakuZoneLayout layInit;
        overlayResolveDanmakuZoneWithSideLatch(&dcfg, &sideSt, &layInit);
        CHECK(layInit.effectivePos == DANMAKU_POS_BELOW);

        // Sub-0.5 deg jitter (<= 0.5 deg) does NOT flip the latched side mid-playback.
        dcfg.belowTopOffsetDeg = 4.45f;
        OverlayDanmakuZoneLayout laySmallDelta;
        overlayResolveDanmakuZoneWithSideLatch(&dcfg, &sideSt, &laySmallDelta);
        CHECK(laySmallDelta.effectivePos == DANMAKU_POS_BELOW);

        // U2: Reserve change > 0.5 deg (e.g. 2->3 line promotion or late subtitle track load
        // pushing belowTopOffsetDeg to 5.5 deg -> availBelow = 2.24 < minNeeded 3.32):
        // MUST re-decide and flip BELOW -> ABOVE so strip is NEVER squeezed past -50 deg!
        dcfg.belowTopOffsetDeg = 5.5f;
        OverlayDanmakuZoneLayout layReserveGrow;
        overlayResolveDanmakuZoneWithSideLatch(&dcfg, &sideSt, &layReserveGrow);
        CHECK(layReserveGrow.effectivePos == DANMAKU_POS_ABOVE);

        // U2: Subtitles turned OFF / switched to 画面内 (belowTopOffsetDeg 5.5 -> 0.0, delta > 0.5 deg):
        // availBelow = 7.74 >= minNeeded -> MUST re-decide and return ABOVE -> BELOW (not left on fallback side!).
        dcfg.belowTopOffsetDeg = 0.0f;
        OverlayDanmakuZoneLayout laySubOff;
        overlayResolveDanmakuZoneWithSideLatch(&dcfg, &sideSt, &laySubOff);
        CHECK(laySubOff.effectivePos == DANMAKU_POS_BELOW);

        // U2: Track loaded later (belowTopOffsetDeg 0.0 -> 5.5, delta > 0.5 deg): flips cleanly to ABOVE!
        dcfg.belowTopOffsetDeg = 5.5f;
        OverlayDanmakuZoneLayout layTrackLoaded;
        overlayResolveDanmakuZoneWithSideLatch(&dcfg, &sideSt, &layTrackLoaded);
        CHECK(layTrackLoaded.effectivePos == DANMAKU_POS_ABOVE);

        // Reset to steady 4.0 deg reserve -> returns to BELOW (delta 1.5 > 0.5 deg, availBelow = 3.74 >= 3.32)
        dcfg.belowTopOffsetDeg = 4.0f;
        OverlayDanmakuZoneLayout laySteady4;
        overlayResolveDanmakuZoneWithSideLatch(&dcfg, &sideSt, &laySteady4);
        CHECK(laySteady4.effectivePos == DANMAKU_POS_BELOW);

        // Now move screen down to -29.0 deg -> availBelow drops below minNeeded -> flips to ABOVE!
        dcfg.screenCenterElevDeg = -29.0f;
        dcfg.screenPitchDeg = 29.0f;
        OverlayDanmakuZoneLayout layFlipped;
        overlayResolveDanmakuZoneWithSideLatch(&dcfg, &sideSt, &layFlipped);
        CHECK(layFlipped.effectivePos == DANMAKU_POS_ABOVE);

        // Move screen back up only slightly to -27.5 deg (availBelow = 3.74 < minNeeded + 2.0 = 5.32):
        // 2 deg hysteresis keeps ABOVE (no chatter!).
        dcfg.screenCenterElevDeg = -27.5f;
        dcfg.screenPitchDeg = 27.5f;
        OverlayDanmakuZoneLayout layHystHold;
        overlayResolveDanmakuZoneWithSideLatch(&dcfg, &sideSt, &layHystHold);
        CHECK(layHystHold.effectivePos == DANMAKU_POS_ABOVE);

        // Move screen up by > 2 deg past threshold (elev = -25.0 deg, availBelow = 6.24 >= 5.32):
        // cleanly returns to BELOW!
        dcfg.screenCenterElevDeg = -25.0f;
        dcfg.screenPitchDeg = 25.0f;
        OverlayDanmakuZoneLayout layReturned;
        overlayResolveDanmakuZoneWithSideLatch(&dcfg, &sideSt, &layReturned);
        CHECK(layReturned.effectivePos == DANMAKU_POS_BELOW);
    }

    // --- T2: Toasts & readouts clear BOTH subtitle slot and BELOW danmaku (below stack vs above screen) ---
    {
        const float readoutHalfH = SCREEN_READOUT_FOV_H_DEG * 0.5f; // 1.4 deg
        const float picTop = vFovDeg * 0.5f;                      // +14.76 deg
        const float subSlotBot = -20.5f;

        // 1. Subtitles BELOW + Danmaku ABOVE (dmTop = +22.0): below stack (-23.2) is closer to gaze than above (+24.7)
        float elevBelow = overlayComputeToastElevDeg(
                1, DANMAKU_POS_ABOVE, 22.0f, 15.8f,
                1, subSlotBot, 0, 0.0f, vFovDeg,
                SCREEN_READOUT_DROP_DEG, readoutHalfH);
        CHECK(elevBelow < 0.0f);
        CHECK(elevBelow + readoutHalfH <= subSlotBot - 1.25f); // clears subtitle slot!

        // 2. Subtitles BELOW + Danmaku OFF: above screen (+17.46) is closer to gaze than below subtitles (-23.2)
        float elevAboveSubOnly = overlayComputeToastElevDeg(
                0, DANMAKU_POS_ABOVE, 0.0f, 0.0f,
                1, subSlotBot, 0, 0.0f, vFovDeg,
                SCREEN_READOUT_DROP_DEG, readoutHalfH);
        CHECK(elevAboveSubOnly > 0.0f);
        CHECK(elevAboveSubOnly - readoutHalfH >= picTop + 1.25f); // clears picture top AND subtitle slot!

        // 3. Subtitles BELOW + Danmaku BELOW (dmBot = -27.5): above screen (+17.46) is far closer than -30.2
        float elevAboveStack = overlayComputeToastElevDeg(
                1, DANMAKU_POS_BELOW, -21.5f, -27.5f,
                1, subSlotBot, 0, 0.0f, vFovDeg,
                SCREEN_READOUT_DROP_DEG, readoutHalfH);
        CHECK(elevAboveStack > 0.0f);
        CHECK(elevAboveStack - readoutHalfH >= picTop + 1.25f);

        // 4. Notice toast (larger half-height ~3.4 deg) with subtitles BELOW + Danmaku ABOVE: clears subtitle slot
        float noticeHalfH = 3.4f;
        float noticeElev = overlayComputeToastElevDeg(
                1, DANMAKU_POS_ABOVE, 25.0f, 18.0f,
                1, subSlotBot, 0, 0.0f, vFovDeg,
                9.93f, noticeHalfH);
        CHECK(noticeElev < 0.0f);
        CHECK(noticeElev + noticeHalfH <= subSlotBot - 1.25f);

        // 5. No below overlays -> default drop unchanged
        float elevDefault = overlayComputeToastElevDeg(
                0, DANMAKU_POS_ABOVE, 0.0f, 0.0f,
                0, 0.0f, 0, 0.0f, vFovDeg,
                SCREEN_READOUT_DROP_DEG, readoutHalfH);
        CHECK_NEAR(elevDefault, -SCREEN_READOUT_DROP_DEG, 1e-4f);
    }

    // --- T3: Surround danmaku band clears under-screen stack (subtitles + bar) by >= 2 deg, drops rows at -50 deg ---
    {
        OverlaySubtitlePlacementConfig scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.posMode = SUBTITLE_POS_BELOW;
        scfg.active = 1;
        scfg.visible = 1;
        scfg.screenFovDeg = fovDeg;
        scfg.screenVFovDeg = vFovDeg;
        scfg.screenDistM = distM;
        scfg.contentHeightFrac = 0.39f;
        scfg.reserveHeightFrac = 0.39f;
        OverlaySubtitlePlacementLayout subLay;
        overlayResolveSubtitleBelowPlacement(&scfg, &subLay);
        CHECK(subLay.placedBelow == 1);

        // Centered screen WITH active below subtitles: surround band must shift below bar bottom by >= 2 deg!
        float barBotRel = overlayComputeControlBarBottomRelDeg(
                0, DANMAKU_POS_SURROUND, 0.0f, 1, subLay.slotBotElevDeg, fovDeg, vFovDeg, 1.0f);
        float expectedStackBot = barBotRel < subLay.slotBotElevDeg ? barBotRel : subLay.slotBotElevDeg;

        OverlayDanmakuZoneConfig dcfg;
        memset(&dcfg, 0, sizeof(dcfg));
        dcfg.requestedPos = DANMAKU_POS_SURROUND;
        dcfg.screenFovDeg = fovDeg;
        dcfg.screenVFovDeg = vFovDeg;
        dcfg.screenCenterElevDeg = 0.0f;
        dcfg.screenDistM = distM;
        dcfg.cylinderSupported = 1;
        dcfg.fontDeg = 1.4f;
        dcfg.requestedRows = 3;
        dcfg.belowTopOffsetDeg = subLay.belowReserveDeg;

        OverlayDanmakuZoneLayout surLay;
        overlayResolveDanmakuZone(&dcfg, &surLay);
        CHECK(surLay.effectivePos == DANMAKU_POS_SURROUND);
        CHECK(surLay.rows == 3);
        CHECK(surLay.topElevDeg <= expectedStackBot - OVERLAY_SURROUND_STACK_CLEARANCE_DEG + 1e-2f);

        // Tight stack at -45.5 deg (maxTop = -47.5 deg): 3 rows at -50 deg has top -47.02 > -47.5 ->
        // keeps -50 deg and drops to 2 rows (top = -47.93 <= -47.5)!
        int effRows = 0;
        float c = 0.0f, t = 0.0f, b = 0.0f;
        overlayComputeSurroundVerticalBoundsWithStack(-30.0f, 1, -45.5f, 3, 1.4f, &effRows, &c, &t, &b);
        CHECK(effRows == 2);
        CHECK_NEAR(c, OVERLAY_SURROUND_MIN_CENTER_DEG, 1e-3f);
        CHECK(t <= -45.5f - OVERLAY_SURROUND_STACK_CLEARANCE_DEG + 1e-3f);

        // Tighter stack at -46.5 deg (maxTop = -48.5 deg): drops further to 1 row (top = -48.84 <= -48.5)!
        overlayComputeSurroundVerticalBoundsWithStack(-30.0f, 1, -46.5f, 3, 1.4f, &effRows, &c, &t, &b);
        CHECK(effRows == 1);
        CHECK_NEAR(c, OVERLAY_SURROUND_MIN_CENTER_DEG, 1e-3f);
        CHECK(t <= -46.5f - OVERLAY_SURROUND_STACK_CLEARANCE_DEG + 1e-3f);

        // Extreme stack at -48.5 deg: stays at 1 row and -50 deg (never drops below 1 row or below -50 deg)
        overlayComputeSurroundVerticalBoundsWithStack(-35.0f, 1, -48.5f, 5, 1.4f, &effRows, &c, &t, &b);
        CHECK(effRows == 1);
        CHECK_NEAR(c, OVERLAY_SURROUND_MIN_CENTER_DEG, 1e-3f);
    }

    // --- U1: BELOW subtitles NEVER lift into picture over a pinned palette; avoidance stays in 画面内 only ---
    {
        OverlaySubtitlePlacementConfig scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.posMode = SUBTITLE_POS_BELOW;
        scfg.active = 1;
        scfg.visible = 1;
        scfg.screenFovDeg = fovDeg;
        scfg.screenVFovDeg = vFovDeg;
        scfg.screenDistM = distM;
        scfg.contentHeightFrac = 0.39f;
        scfg.reserveHeightFrac = 0.39f;
        OverlaySubtitlePlacementLayout subLay;
        overlayResolveSubtitleBelowPlacement(&scfg, &subLay);
        CHECK(subLay.placedBelow == 1);
        float picBot = -vFovDeg * 0.5f;
        // Slot top strictly equals picBottom - gap (never moves above picBottom - gap!)
        CHECK_NEAR(subLay.contentTopElevDeg, picBot - subLay.gapDeg, 1e-4f);
        CHECK(subLay.contentTopElevDeg <= picBot - subLay.gapDeg + 1e-5f);

        XrPosef sp = identityPose(0.0f, 0.0f, -distM);
        OverlaySurfaceGeom surfBelow;
        CHECK(overlayComputeSubtitlePlaneSurface(sp, flatW, flatH, 0.0f, 0, 1, 0, distM, &subLay, &surfBelow) == 1);
        float panelTopY = surfBelow.quadPose.position.y + surfBelow.quadHeight * 0.5f;
        float botEdgeRad = atanf(-(flatH * 0.5f) / distM);
        float expectedTopY = distM * tanf(botEdgeRad - subLay.gapDeg * (float)M_PI / 180.0f);
        CHECK_NEAR(panelTopY, expectedTopY, 1e-4f);
        CHECK(panelTopY < -flatH * 0.5f); // strictly below picture bottom, NEVER inside picture!

        // Meanwhile 画面内 mode STILL avoids a pinned palette overlapping the lower picture band!
        SubtitleAvoidanceState avoid;
        subtitleAvoidanceReset(&avoid);
        float boxH = overlayVerticalFovDeg(fovDeg, (float)SUBTITLE_TEX_H / (float)SUBTITLE_TEX_W);
        float vTopBase = 0.0f, vBotBase = 0.0f, vTopAvoid = 0.0f, vBotAvoid = 0.0f;
        overlayStepSubtitlePlacement(&avoid, fovDeg, vFovDeg, 0.0f, 2.0f, boxH,
                                     0, -90.0f, -90.0f, 0, 0.016f,
                                     &vTopBase, &vBotBase, NULL);
        overlayStepSubtitlePlacement(&avoid, fovDeg, vFovDeg, 0.0f, 2.0f, boxH,
                                     1, -8.0f, -24.0f, 1, 0.250f,
                                     &vTopAvoid, &vBotAvoid, NULL);
        CHECK(vBotAvoid < vBotBase - 0.05f); // lifted upward in 画面内 mode to clear pinned palette
    }

    // --- T8 / U3: +55 deg world limit fallback runs the REAL 画面内 path (crop rect, band bits, pop-out, R9 floor) ---
    {
        OverlaySubtitlePlacementConfig scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.posMode = SUBTITLE_POS_BELOW;
        scfg.active = 1;
        scfg.visible = 1;
        scfg.screenFovDeg = 110.0f;
        scfg.screenVFovDeg = 102.0f;
        scfg.screenCenterElevDeg = 2.0f;
        scfg.screenPitchDeg = -2.0f;
        scfg.screenDistM = 3.0f;
        scfg.contentHeightFrac = 0.35f;
        scfg.reserveHeightFrac = 0.39f;
        scfg.inPicturePosDeg = 2.5f;

        OverlaySubtitlePlacementLayout lay;
        overlayResolveSubtitleBelowPlacement(&scfg, &lay);
        CHECK(lay.placedBelow == 0);
        CHECK(lay.fallbackAbove == 0);
        CHECK(lay.fallbackInside == 1);
        CHECK_NEAR(lay.belowReserveDeg, 0.0f, 1e-5f);

        // Also test screen where both below (-50) and above (+55) limits fail:
        scfg.screenCenterElevDeg = 10.0f;
        scfg.screenPitchDeg = -10.0f;
        scfg.screenVFovDeg = 116.0f;
        overlayResolveSubtitleBelowPlacement(&scfg, &lay);
        CHECK(lay.fallbackInside == 1);
        CHECK(lay.fallbackAbove == 0);
        CHECK(lay.placedBelow == 0);

        // U3: Verify GL-origin subImage crop rect for top-aligned BELOW texture slice
        int offY = 0, extH = 0;
        overlayComputeSubtitleFallbackInsideRect(0.35f, &offY, &extH);
        CHECK(extH == 140);
        CHECK(offY == SUBTITLE_TEX_H - 140);
        CHECK(offY + extH == SUBTITLE_TEX_H);

        // Minimum extentH >= 80 px guarantees extentH / SUBTITLE_TEX_W > 0.05 (overlayVerticalFovDeg guard)
        int minOffY = 0, minExtH = 0;
        overlayComputeSubtitleFallbackInsideRect(0.16f, &minOffY, &minExtH);
        CHECK(minExtH == 80);
        CHECK(minOffY == SUBTITLE_TEX_H - 80);
        CHECK((float)minExtH / (float)SUBTITLE_TEX_W > 0.05f);

        // Feed cropped slice through the REAL 画面内 pipeline: placement + band bits + depth pop-out + R9 floor!
        SubtitleAvoidanceState avoid;
        subtitleAvoidanceReset(&avoid);
        float cropBoxH = overlayVerticalFovDeg(fovDeg, (float)extH / (float)SUBTITLE_TEX_W);
        CHECK(cropBoxH > 1.0f && cropBoxH < 10.0f);
        float vTopFrac = 0.0f, vBotFrac = 0.0f;
        overlayStepSubtitlePlacement(&avoid, fovDeg, vFovDeg, 0.0f, 2.0f, cropBoxH,
                                     0, -90.0f, -90.0f, 0, 0.016f,
                                     &vTopFrac, &vBotFrac, NULL);
        // Non-zero published band bits in lower picture!
        CHECK(vTopFrac > 0.50f && vTopFrac < vBotFrac && vBotFrac <= 0.99f);

        // Stereoscopic pop-out depth tracking runs and pops out in front of 3D foreground!
        SubtitleDepthTracker sd;
        subtitleDepthReset(&sd);
        float farPhi = 0.0f, popOutM = 0.0f;
        for (uint32_t seq = 1; seq <= 3; seq++) {
            subtitleDepthStep(&sd, 1, 1, STEREO_SRC_SBS, 1.2f, seq,
                              1, 0, 0, distM, 0, 0.016f, &farPhi, &popOutM);
        }
        // Advance forward-ease animation 250 ms
        subtitleDepthStep(&sd, 1, 1, STEREO_SRC_SBS, 1.2f, 3,
                          1, 0, 0, distM, 0, 0.250f, &farPhi, &popOutM);
        CHECK(popOutM > 0.05f);

        // Real overlayComputeSurface + R9 bottom-anchored size floor on far distance push (8 m)!
        XrPosef sp = identityPose(0.0f, 0.0f, -distM);
        OverlaySurfaceGeom surfIn;
        CHECK(overlayComputeSurface(sp, flatW, flatH, 0.0f, 0, 1, 0,
                                    OVERLAY_CURVE_FOLLOW, 0.0f, distM,
                                    vTopFrac, vBotFrac, popOutM, &surfIn) == 1);
        CHECK(surfIn.quadPose.position.z > sp.position.z + 0.04f); // popped out toward viewer!
        float hBefore = surfIn.quadHeight;
        float botBefore = surfIn.quadPose.position.y - surfIn.quadHeight * 0.5f;
        float farFov = 19.0f; // 50 deg screen pushed to ~8 m -> R9 floor scales > 1.0
        float r9Scale = screenSubtitlePhysicalScale(farFov, 8.0f);
        CHECK(r9Scale > 1.15f);
        overlayScaleSubtitleSurfaceBottomAnchored(sp, &surfIn, r9Scale);
        CHECK(surfIn.quadHeight > hBefore * 1.10f);
        float botAfter = surfIn.quadPose.position.y - surfIn.quadHeight * 0.5f;
        CHECK_NEAR(botAfter, botBefore, 1e-4f); // bottom edge stays anchored!
    }

    // --- U5: Toast side-change <= 1 per toggle & readout latched across adjust gesture ---
    {
        OverlayToastPlacementState tp;
        overlayToastPlacementInit(&tp);
        const float readoutHalfH = SCREEN_READOUT_FOV_H_DEG * 0.5f;
        const float noticeHalfH = 3.4f;
        const float defNoticeDrop = 9.93f;

        // 1. Readout stays strictly latched at start-of-gesture elevation throughout adjust drag (zero jump!)
        float rStart = overlayStepReadoutElevDeg(
                &tp, 1,
                1, DANMAKU_POS_BELOW, -21.5f, -27.5f,
                1, -20.5f, 0, 0.0f,
                vFovDeg, SCREEN_READOUT_DROP_DEG, readoutHalfH);
        CHECK(rStart > 0.0f); // starts ABOVE screen (clears deep below stack)
        // Mid-gesture: screen resizes drastically, BELOW danmaku flips/disappears, subtitles vanish!
        float rMid1 = overlayStepReadoutElevDeg(
                &tp, 1,
                0, DANMAKU_POS_ABOVE, 0.0f, 0.0f,
                0, 0.0f, 0, 0.0f,
                42.0f, SCREEN_READOUT_DROP_DEG, readoutHalfH);
        float rMid2 = overlayStepReadoutElevDeg(
                &tp, 1,
                1, DANMAKU_POS_ABOVE, 30.0f, 22.0f,
                1, -30.0f, 0, 0.0f,
                18.0f, SCREEN_READOUT_DROP_DEG, readoutHalfH);
        CHECK_NEAR(rMid1, rStart, 1e-5f);
        CHECK_NEAR(rMid2, rStart, 1e-5f);

        // Ending gesture unlatches; next gesture evaluates freshly with current layout
        overlayStepReadoutElevDeg(&tp, 0, 0, DANMAKU_POS_ABOVE, 0.0f, 0.0f, 0, 0.0f, 0, 0.0f,
                                  vFovDeg, SCREEN_READOUT_DROP_DEG, readoutHalfH);
        float rNext = overlayStepReadoutElevDeg(
                &tp, 1,
                0, DANMAKU_POS_ABOVE, 0.0f, 0.0f,
                0, 0.0f, 0, 0.0f,
                vFovDeg, SCREEN_READOUT_DROP_DEG, readoutHalfH);
        CHECK_NEAR(rNext, -SCREEN_READOUT_DROP_DEG, 1e-4f);
        overlayStepReadoutElevDeg(&tp, 0, 0, DANMAKU_POS_ABOVE, 0.0f, 0.0f, 0, 0.0f, 0, 0.0f,
                                  vFovDeg, SCREEN_READOUT_DROP_DEG, readoutHalfH);

        // 2. Notice toast mid-display: toggling subtitles / BELOW strip flips side AT MOST ONCE!
        overlayToastPlacementInit(&tp);
        float n0 = overlayStepNoticeToastElevDeg(
                &tp, 1, 0, 10, 1,
                0, DANMAKU_POS_ABOVE, 0.0f, 0.0f,
                0, 0.0f, 0, 0.0f,
                vFovDeg, defNoticeDrop, noticeHalfH);
        CHECK(n0 < 0.0f); // starts BELOW (-9.93 deg)
        // Toggle subtitles ON -> flips ONCE to ABOVE
        float n1 = overlayStepNoticeToastElevDeg(
                &tp, 1, 0, 10, 1,
                0, DANMAKU_POS_ABOVE, 0.0f, 0.0f,
                1, -21.0f, 0, 0.0f,
                vFovDeg, defNoticeDrop, noticeHalfH);
        CHECK(n1 > 0.0f);
        // Subsequent stack changes during the same notice (e.g. danmaku ABOVE appears, or sub flickers OFF):
        // MUST NOT flip a second time back to BELOW!
        float n2 = overlayStepNoticeToastElevDeg(
                &tp, 1, 0, 10, 1,
                1, DANMAKU_POS_ABOVE, 26.0f, 19.0f,
                1, -21.0f, 0, 0.0f,
                vFovDeg, defNoticeDrop, noticeHalfH);
        CHECK(n2 > 0.0f); // stays ABOVE (no 2nd side change!)
        float n3 = overlayStepNoticeToastElevDeg(
                &tp, 1, 0, 10, 1,
                0, DANMAKU_POS_ABOVE, 0.0f, 0.0f,
                0, 0.0f, 0, 0.0f,
                vFovDeg, defNoticeDrop, noticeHalfH);
        CHECK(n3 > 0.0f); // STILL stays ABOVE (even when below stack clears -> zero 2nd flip!)

        // Fading out freezes elevation completely even on stack changes
        float nFade = overlayStepNoticeToastElevDeg(
                &tp, 1, 1, 10, 1,
                1, DANMAKU_POS_BELOW, -21.0f, -28.0f,
                1, -21.0f, 0, 0.0f,
                vFovDeg, defNoticeDrop, noticeHalfH);
        CHECK_NEAR(nFade, n3, 1e-5f);

        // 3. Cascade test: previous toast was BELOW; toggle spawns new notice while sub+dm are both BELOW
        //    (switches ONCE to ABOVE), then next frame U2 flips dm BELOW->ABOVE -> MUST stay ABOVE (no bounce!).
        overlayToastPlacementInit(&tp);
        float prevToast = overlayStepNoticeToastElevDeg(
                &tp, 1, 0, 20, 0,
                0, DANMAKU_POS_ABOVE, 0.0f, 0.0f,
                0, 0.0f, 0, 0.0f,
                vFovDeg, defNoticeDrop, noticeHalfH);
        CHECK(prevToast < 0.0f);
        overlayStepNoticeToastElevDeg(&tp, 0, 0, 20, 0, 0, DANMAKU_POS_ABOVE, 0.0f, 0.0f, 0, 0.0f, 0, 0.0f,
                                      vFovDeg, defNoticeDrop, noticeHalfH);
        // Toggle subtitle ON: new notice arrives while subBelow=1 & dmBelow=1 -> 1st side change to ABOVE!
        float c1 = overlayStepNoticeToastElevDeg(
                &tp, 1, 0, 21, 1,
                1, DANMAKU_POS_BELOW, -22.0f, -28.0f,
                1, -20.5f, 0, 0.0f,
                vFovDeg, defNoticeDrop, noticeHalfH);
        CHECK(c1 > 0.0f);
        // Next frame U2 flips danmaku BELOW -> ABOVE (dmTop = +26 deg): fresh preference would flip back to BELOW,
        // but we already flipped once on this toggle -> stays ABOVE!
        float c2 = overlayStepNoticeToastElevDeg(
                &tp, 1, 0, 21, 1,
                1, DANMAKU_POS_ABOVE, 26.0f, 19.0f,
                1, -20.5f, 0, 0.0f,
                vFovDeg, defNoticeDrop, noticeHalfH);
        CHECK(c2 > 0.0f);
    }
}

static float clampf_test(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static XrPosef makeYawPitchRollPose(float yawDeg, float pitchDeg, float rollDeg, Vec3 pos) {
    float yaw = yawDeg * ((float)M_PI / 180.0f);
    float pitch = pitchDeg * ((float)M_PI / 180.0f);
    float roll = rollDeg * ((float)M_PI / 180.0f);
    Vec3 up = { 0.0f, 1.0f, 0.0f };
    Vec3 right = { 1.0f, 0.0f, 0.0f };
    Vec3 fwd = { 0.0f, 0.0f, 1.0f };
    XrQuaternionf q = quatMul(axisAngleQuat(up, yaw), axisAngleQuat(right, -pitch));
    XrPosef out;
    out.orientation = quatNorm(quatMul(q, axisAngleQuat(fwd, roll)));
    out.position.x = pos.x;
    out.position.y = pos.y;
    out.position.z = pos.z;
    return out;
}

static XrPosef makeAimPoseToward(Vec3 origin, Vec3 target) {
    Vec3 rayD = vecNorm(vecSub(target, origin));
    Vec3 zAxis = { -rayD.x, -rayD.y, -rayD.z };
    Vec3 refUp = fabsf(rayD.y) < 0.9f ? (Vec3){ 0.0f, 1.0f, 0.0f } : (Vec3){ 1.0f, 0.0f, 0.0f };
    Vec3 xAxis = vecNorm(vecCross(refUp, zAxis));
    Vec3 yAxis = vecCross(zAxis, xAxis);
    XrPosef p;
    p.orientation = quatNorm(quatFromBasis(xAxis, yAxis, zAxis));
    p.position.x = origin.x;
    p.position.y = origin.y;
    p.position.z = origin.z;
    return p;
}

static Vec3 evalSurfacePointUV(const OverlaySurfaceGeom* surf, float u, float v) {
    if (surf->useConicalProjection) {
        OverlaySurroundSegment segs[OVERLAY_SURROUND_MAX_SEGMENTS];
        int nSeg = overlayBuildSurroundFlatSegments(surf, segs, OVERLAY_SURROUND_MAX_SEGMENTS);
        if (nSeg > 0) {
            int idx = (int)floorf(u * (float)nSeg);
            if (idx < 0) idx = 0;
            if (idx >= nSeg) idx = nSeg - 1;
            const OverlaySurroundSegment* s = &segs[idx];
            float spanU = s->u1 - s->u0;
            float uFrac = spanU > 1e-6f ? ((u - s->u0) / spanU) : 0.5f;
            float topW = s->topWidth > 1e-4f ? s->topWidth : s->width;
            float botW = s->botWidth > 1e-4f ? s->botWidth : s->width;
            float wAtV = topW + v * (botW - topW);
            Vec3 local = {
                (uFrac - 0.5f) * wAtV,
                (0.5f - v) * s->height,
                0.0f
            };
            Vec3 rot = quatRotate(s->pose.orientation, local);
            return (Vec3){
                s->pose.position.x + rot.x,
                s->pose.position.y + rot.y,
                s->pose.position.z + rot.z
            };
        }
    }
    if (!surf->useCylinder) {
        Vec3 local = {
            (u - 0.5f) * surf->quadWidth,
            (0.5f - v) * surf->quadHeight,
            0.0f
        };
        Vec3 rot = quatRotate(surf->quadPose.orientation, local);
        return (Vec3){
            surf->quadPose.position.x + rot.x,
            surf->quadPose.position.y + rot.y,
            surf->quadPose.position.z + rot.z
        };
    }
    float cylH = (surf->radius * surf->centralAngle) / surf->aspectRatio;
    float theta = (u - 0.5f) * surf->centralAngle;
    Vec3 local = {
        surf->radius * sinf(theta),
        (0.5f - v) * cylH,
        -surf->radius * cosf(theta)
    };
    Vec3 rot = quatRotate(surf->axisPose.orientation, local);
    return (Vec3){
        surf->axisPose.position.x + rot.x,
        surf->axisPose.position.y + rot.y,
        surf->axisPose.position.z + rot.z
    };
}

static int evalConicalSegmentAtAzimuth(const OverlaySurfaceGeom* surf, float azDeg,
                                       float v, Vec3* outPos, Vec3* outNrm, Vec3* outRight) {
    OverlaySurroundSegment segs[OVERLAY_SURROUND_MAX_SEGMENTS];
    int nSeg = overlayBuildSurroundFlatSegments(surf, segs, OVERLAY_SURROUND_MAX_SEGMENTS);
    if (nSeg <= 0) return 0;
    float spanDeg = surf->centralAngle * (180.0f / (float)M_PI);
    float u = 0.5f - azDeg / spanDeg;
    if (u < 0.0f) u = 0.0f;
    if (u > 1.0f) u = 1.0f;
    int idx = (int)floorf(u * (float)nSeg);
    if (idx < 0) idx = 0;
    if (idx >= nSeg) idx = nSeg - 1;
    const OverlaySurroundSegment* s = &segs[idx];
    float spanU = s->u1 - s->u0;
    float uFrac = spanU > 1e-6f ? ((u - s->u0) / spanU) : 0.5f;
    float topW = s->topWidth > 1e-4f ? s->topWidth : s->width;
    float botW = s->botWidth > 1e-4f ? s->botWidth : s->width;
    float wAtV = topW + v * (botW - topW);
    Vec3 local = { (uFrac - 0.5f) * wAtV, (0.5f - v) * s->height, 0.0f };
    Vec3 rot = quatRotate(s->pose.orientation, local);
    if (outPos != NULL) {
        outPos->x = s->pose.position.x + rot.x;
        outPos->y = s->pose.position.y + rot.y;
        outPos->z = s->pose.position.z + rot.z;
    }
    if (outNrm != NULL) {
        *outNrm = quatRotate(s->pose.orientation, (Vec3){ 0.0f, 0.0f, 1.0f });
    }
    if (outRight != NULL) {
        *outRight = quatRotate(s->pose.orientation, (Vec3){ 1.0f, 0.0f, 0.0f });
    }
    return 1;
}

// Comprehensive verification that danmaku faces the viewer with the screen:
// - M1 Conical surround band: constant elevation across azimuth -75..+75 (5 deg steps) for
//   70 & 90 deg screens, subtitle offsets 0 & 5 deg, flat & curved, cylinderSupported 0 & 1:
//   band top elevation constant within 0.1 deg, never inside picture or stack clearance,
//   normal-to-head error < 1 deg everywhere, text roll < 0.5 deg, 1:1 glyph aspect.
// - M2 Hinged ABOVE/BELOW strips & coplanar CROSS/INSIDE across pitch 0/+-20/+-45 x roll 0/10
//   x flat/curved: hinge edge unchanged (< 2 mm across curved width, 0 mm on flat), centre
//   normal to ref point < 1 deg (when unclamped), +-35 deg clamp, 1:1 glyph-centre ray hit.
// - Cylinder ray hit-test root selection by ray origin (inside -> far root, outside -> near root).
// - Subtitle stack & danmaku non-overlap at tilts +/-30 and +/-60, plus head-locked & in-room modes.
static void testDanmakuFacesViewerWithScreenAndTiltedSubtitles(void) {
    const float distM = 3.0f;
    const float fovDeg = 50.0f;
    const float aspect = 9.0f / 16.0f;
    const float vFovDeg = overlayVerticalFovDeg(fovDeg, aspect);
    const float flatW = screenFlatWidth(fovDeg, distM);
    const float flatH = flatW * aspect;
    const float midDistM = 2.4f;
    const float curveHalf = 0.5f;
    const float curvedR = screenCurvatureRadius(distM, curveHalf);
    const float curvedW = screenCurvedArcWidth(fovDeg, distM, curveHalf);
    const float curvedH = curvedW * aspect;
    const Vec3 xAxis = { 1.0f, 0.0f, 0.0f };
    const Vec3 yAxis = { 0.0f, 1.0f, 0.0f };
    const Vec3 zAxis = { 0.0f, 0.0f, 1.0f };
    const float cos1Deg = cosf(1.0f * ((float)M_PI / 180.0f));
    const float sinHalfDeg = sinf(0.5f * ((float)M_PI / 180.0f));

    // 1. Pitch 0 baseline: CROSS & INSIDE remain bit-for-bit coplanar with screenPose
    {
        XrPosef sp0 = identityPose(0.0f, 0.0f, -distM);
        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_CROSS;
        cfg.screenFovDeg = fovDeg;
        cfg.screenVFovDeg = vFovDeg;
        cfg.screenCenterElevDeg = 0.0f;
        cfg.hasScreenPitch = 1;
        cfg.screenPitchDeg = 0.0f;
        cfg.screenDistM = distM;
        cfg.cylinderSupported = 1;
        cfg.area = 1;
        cfg.fontDeg = 1.4f;
        cfg.requestedOverhangDeg = 10.0f;

        OverlayDanmakuZoneLayout layCross;
        overlayResolveDanmakuZone(&cfg, &layCross);
        float halfMargin = layCross.heightDeg * layCross.texMarginV / (1.0f - 2.0f * layCross.texMarginV);
        float tanTop = tanf((layCross.topElevDeg + halfMargin) * ((float)M_PI / 180.0f));
        float tanBot = tanf((layCross.botElevDeg - halfMargin) * ((float)M_PI / 180.0f));

        OverlaySurfaceGeom surfCross;
        CHECK(overlayComputeDanmakuZoneSurface(sp0, flatW, flatH, 0.0f, 0, 1, 0,
                                               distM, 0.0f, midDistM, &layCross, &surfCross) == 1);
        CHECK(surfCross.useCylinder == 1 && surfCross.useConicalProjection == 0);
        CHECK(surfCross.axisPose.orientation.x == 0.0f && surfCross.axisPose.orientation.y == 0.0f
              && surfCross.axisPose.orientation.z == 0.0f && surfCross.axisPose.orientation.w == 1.0f);
        CHECK(surfCross.axisPose.position.x == 0.0f);
        CHECK_NEAR(surfCross.axisPose.position.y, 0.5f * midDistM * (tanTop + tanBot), 1e-6f);
        CHECK_NEAR(surfCross.axisPose.position.z, 0.0f, 1e-6f);
        CHECK(surfCross.radius == midDistM);

        // Flat quad CROSS baseline (cylinderSupported = 0)
        cfg.cylinderSupported = 0;
        OverlayDanmakuZoneLayout layCrossFlat;
        overlayResolveDanmakuZone(&cfg, &layCrossFlat);
        OverlaySurfaceGeom surfCrossFlat;
        CHECK(overlayComputeDanmakuZoneSurface(sp0, flatW, flatH, 0.0f, 0, 0, 0,
                                               distM, 0.0f, midDistM, &layCrossFlat, &surfCrossFlat) == 1);
        CHECK(surfCrossFlat.useCylinder == 0 && surfCrossFlat.useConicalProjection == 0);
        CHECK(surfCrossFlat.quadPose.orientation.x == 0.0f && surfCrossFlat.quadPose.orientation.y == 0.0f
              && surfCrossFlat.quadPose.orientation.z == 0.0f && surfCrossFlat.quadPose.orientation.w == 1.0f);
        CHECK_NEAR(surfCrossFlat.quadPose.position.z, -midDistM, 1e-6f);

        // Curved coaxial INSIDE baseline (Case 2)
        cfg.requestedPos = DANMAKU_POS_INSIDE;
        cfg.cylinderSupported = 1;
        cfg.screenCurved = 1;
        cfg.screenRadius = curvedR;
        OverlayDanmakuZoneLayout layIn;
        overlayResolveDanmakuZone(&cfg, &layIn);
        OverlaySurfaceGeom surfIn;
        CHECK(overlayComputeDanmakuZoneSurface(sp0, curvedW, curvedH, curvedR, 1, 1, 0,
                                               distM, 0.0f, midDistM, &layIn, &surfIn) == 1);
        CHECK(surfIn.useCylinder == 1 && surfIn.useConicalProjection == 0);
        CHECK(surfIn.axisPose.orientation.x == 0.0f && surfIn.axisPose.orientation.y == 0.0f
              && surfIn.axisPose.orientation.z == 0.0f && surfIn.axisPose.orientation.w == 1.0f);
        CHECK_NEAR(surfIn.radius, curvedR * (midDistM / distM), 1e-6f);
        CHECK_NEAR(surfIn.axisPose.position.z, -distM + (distM - midDistM) + surfIn.radius, 1e-6f);
    }

    // 2. M2 full sweep: pitch {0, +20, -20, +45, -45} x roll {0, 10} x {flat, curved coaxial, curved viewer}
    //    x {ABOVE, BELOW, CROSS, INSIDE}
    {
        const float pitches[5] = { 0.0f, 20.0f, -20.0f, 45.0f, -45.0f };
        const float rolls[2] = { 0.0f, 10.0f };
        const int positions[4] = {
            DANMAKU_POS_ABOVE, DANMAKU_POS_BELOW, DANMAKU_POS_CROSS, DANMAKU_POS_INSIDE
        };
        const float sampleU[5] = { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f };
        Vec3 refWorld = screenPlacementOrigin();

        for (int pi = 0; pi < 5; pi++) {
            float pitchDeg = pitches[pi];
            float elevDeg = -pitchDeg;
            float elevRad = elevDeg * ((float)M_PI / 180.0f);
            float yawDeg = (pi % 2 == 0) ? 0.0f : -22.0f;
            float yawRad = yawDeg * ((float)M_PI / 180.0f);
            Vec3 screenPos = {
                -distM * cosf(elevRad) * sinf(yawRad),
                distM * sinf(elevRad),
                -distM * cosf(elevRad) * cosf(yawRad)
            };
            for (int ri = 0; ri < 2; ri++) {
                float rollDeg = rolls[ri];
                XrPosef screenPose = makeYawPitchRollPose(yawDeg, pitchDeg, rollDeg, screenPos);
                Vec3 scrRight = quatRotate(screenPose.orientation, xAxis);
                Vec3 scrUp = quatRotate(screenPose.orientation, yAxis);
                Vec3 scrNrm = quatRotate(screenPose.orientation, zAxis);

                // mode 0 = flat quad; mode 1 = curved screen + narrow overhang (Case 2); mode 2 = curved + wide overhang (Case 1)
                for (int mode = 0; mode < 3; mode++) {
                    int curved = (mode > 0) ? 1 : 0;
                    int cylSup = (mode > 0) ? 1 : 0;
                    float sw = curved ? curvedW : flatW;
                    float sh = curved ? curvedH : flatH;
                    float sr = curved ? curvedR : 0.0f;
                    float reqOvh = (mode == 1) ? 4.0f : 10.0f;

                    for (int posi = 0; posi < 4; posi++) {
                        OverlayDanmakuZoneConfig cfg;
                        memset(&cfg, 0, sizeof(cfg));
                        cfg.requestedPos = positions[posi];
                        cfg.screenFovDeg = fovDeg;
                        cfg.screenVFovDeg = vFovDeg;
                        cfg.screenCenterElevDeg = elevDeg;
                        cfg.hasScreenPitch = 1;
                        cfg.screenPitchDeg = pitchDeg;
                        cfg.screenDistM = distM;
                        cfg.cylinderSupported = cylSup;
                        cfg.screenCurved = curved;
                        cfg.screenRadius = sr;
                        cfg.area = 1;
                        cfg.fontDeg = 1.4f;
                        cfg.requestedOverhangDeg = reqOvh;
                        cfg.requestedGapDeg = 1.0f;
                        cfg.requestedRows = 3;

                        OverlayDanmakuZoneLayout lay;
                        overlayResolveDanmakuZone(&cfg, &lay);
                        OverlaySurfaceGeom surf;
                        CHECK(overlayComputeDanmakuZoneSurface(screenPose, sw, sh, sr, curved, cylSup, 0,
                                                               distM, elevDeg, midDistM, &lay, &surf) == 1);

                        int isStrip = (lay.effectivePos == DANMAKU_POS_ABOVE
                                       || lay.effectivePos == DANMAKU_POS_BELOW) ? 1 : 0;
                        int isAbove = (lay.effectivePos == DANMAKU_POS_ABOVE) ? 1 : 0;

                        if (!isStrip) {
                            // CROSS & INSIDE stay strictly coplanar with screenPose
                            CHECK(surf.useConicalProjection == 0);
                            XrPosef spSurf = surf.useCylinder ? surf.axisPose : surf.quadPose;
                            CHECK_NEAR(vecDot(quatRotate(spSurf.orientation, zAxis), scrNrm), 1.0f, 1e-4f);
                            CHECK_NEAR(vecDot(quatRotate(spSurf.orientation, yAxis), scrUp), 1.0f, 1e-4f);
                            CHECK_NEAR(vecDot(quatRotate(spSurf.orientation, xAxis), scrRight), 1.0f, 1e-4f);
                        }
                        else {
                            // ABOVE & BELOW are hinged at edge nearest screen and pitched to face refWorld!
                            float halfMargin = (lay.texMarginV > 0.001f && lay.texMarginV < 0.45f)
                                    ? (lay.heightDeg * lay.texMarginV / (1.0f - 2.0f * lay.texMarginV))
                                    : (OVERLAY_ZONE_TEX_MARGIN_DEG * 0.5f);
                            float topRad = (lay.topElevDeg + halfMargin) * ((float)M_PI / 180.0f);
                            float botRad = (lay.botElevDeg - halfMargin) * ((float)M_PI / 180.0f);
                            float vHinge = isAbove ? 1.0f : 0.0f;

                            // 2a. Verify hinge edge stays unchanged across entire width (< 2 mm curved, < 0.1 mm flat)
                            float dEff = midDistM;
                            float zFront = distM - midDistM;
                            if (!cylSup && curved && sr > 1e-4f) {
                                float chordZ = screenCurvedChordZ(sr, cylinderAngle(sw, sr) * 0.5f);
                                if (zFront < chordZ + OVERLAY_PROUD_M) zFront = chordZ + OVERLAY_PROUD_M;
                                dEff = distM - zFront;
                            }
                            float expHingeY = isAbove ? (dEff * tanf(botRad)) : (dEff * tanf(topRad));
                            for (int ui = 0; ui < 5; ui++) {
                                Vec3 actualW = evalSurfacePointUV(&surf, sampleU[ui], vHinge);
                                XrPosef actualP = { screenPose.orientation, { actualW.x, actualW.y, actualW.z } };
                                XrPosef actualLoc = poseInFrame(screenPose, actualP);
                                Vec3 expLoc;
                                if (!surf.useCylinder && !surf.useConicalProjection) {
                                    float expQuadW = 2.0f * dEff * tanf(lay.widthDeg * 0.5f * ((float)M_PI / 180.0f));
                                    expLoc.x = (sampleU[ui] - 0.5f) * expQuadW;
                                    expLoc.y = expHingeY;
                                    expLoc.z = zFront;
                                }
                                else {
                                    float r = surf.radius;
                                    float theta = (sampleU[ui] - 0.5f) * surf.centralAngle;
                                    expLoc.x = r * sinf(theta);
                                    expLoc.y = expHingeY;
                                    expLoc.z = zFront + r * (1.0f - cosf(theta));
                                }
                                Vec3 diff = {
                                    actualLoc.position.x - expLoc.x,
                                    actualLoc.position.y - expLoc.y,
                                    actualLoc.position.z - expLoc.z
                                };
                                float errM = sqrtf(vecDot(diff, diff));
                                float tolM = (!surf.useCylinder && !surf.useConicalProjection) ? 1e-4f : 0.002f;
                                CHECK(errM <= tolM);
                            }

                            // 2b. Verify centre normal points directly at viewer refWorld (< 1 deg when unclamped)
                            XrPosef centerPose = surf.useCylinder ? surf.axisPose : surf.quadPose;
                            Vec3 centerNrm = quatRotate(centerPose.orientation, zAxis);
                            Vec3 centerRight = quatRotate(centerPose.orientation, xAxis);
                            Vec3 centerWorld = evalSurfacePointUV(&surf, 0.5f, 0.5f);
                            Vec3 toRef = vecNorm(vecSub(refWorld, centerWorld));
                            // Horizontal disparity axis remains screenRight
                            CHECK_NEAR(vecDot(centerRight, scrRight), 1.0f, 1e-4f);
                            // Relative pitch against screen stays <= 35 deg
                            float relPitchDot = vecDot(centerNrm, scrNrm);
                            CHECK(relPitchDot >= cosf(35.1f * ((float)M_PI / 180.0f)));
                            // Unclamped here (S=50 deg -> raw tilt ~18 deg < 35 deg): centre normal points at refWorld < 1 deg!
                            CHECK(vecDot(centerNrm, toRef) > cos1Deg);
                            // Strip is genuinely pitched away from coplanar screen normal (> 10 deg!)
                            CHECK(relPitchDot < cosf(10.0f * ((float)M_PI / 180.0f)));
                        }

                        // Shadow surface (when picture overlapped) takes full screen orientation
                        if (lay.picOverlapBotFrac > lay.picOverlapTopFrac + 1e-3f) {
                            OverlaySurfaceGeom shSurf;
                            CHECK(overlayComputeSurface(screenPose, sw, sh, sr, curved, cylSup, 0,
                                                        OVERLAY_CURVE_FOLLOW, 0.0f, distM,
                                                        lay.picOverlapTopFrac, lay.picOverlapBotFrac,
                                                        0.0f, &shSurf) == 1);
                            XrPosef shPose = shSurf.useCylinder ? shSurf.axisPose : shSurf.quadPose;
                            CHECK_NEAR(vecDot(quatRotate(shPose.orientation, zAxis), scrNrm), 1.0f, 1e-4f);
                            CHECK_NEAR(vecDot(quatRotate(shPose.orientation, yAxis), scrUp), 1.0f, 1e-4f);
                        }

                        // 2c. 1:1 Ray hit-test through danmaku glyph centre on every hittable zone
                        if (lay.effectivePos == DANMAKU_POS_ABOVE
                                || lay.effectivePos == DANMAKU_POS_BELOW
                                || lay.effectivePos == DANMAKU_POS_CROSS) {
                            float glyphU = (lay.effectivePos == DANMAKU_POS_CROSS) ? 0.04f : 0.37f;
                            float glyphV = 0.5f;
                            Vec3 glyphWorld = evalSurfacePointUV(&surf, glyphU, glyphV);
                            Vec3 rayOrigin = {
                                screenPos.x + scrNrm.x * distM + scrRight.x * 0.18f - scrUp.x * 0.12f,
                                screenPos.y + scrNrm.y * distM + scrRight.y * 0.18f - scrUp.y * 0.12f,
                                screenPos.z + scrNrm.z * distM + scrRight.z * 0.18f - scrUp.z * 0.12f
                            };
                            XrPosef aim = makeAimPoseToward(rayOrigin, glyphWorld);
                            float hitU = -1.0f, hitV = -1.0f;
                            Vec3 hitWorld = { 0.0f, 0.0f, 0.0f };
                            CHECK(overlayDanmakuZoneRayHit(aim, &surf, &lay, 0,
                                                           &hitU, &hitV, &hitWorld) == 1);
                            CHECK_NEAR(hitU, glyphU, 1e-3f);
                            CHECK_NEAR(hitV, glyphV, 1e-3f);
                            CHECK_NEAR(hitWorld.x, glyphWorld.x, 1e-3f);
                            CHECK_NEAR(hitWorld.y, glyphWorld.y, 1e-3f);
                            CHECK_NEAR(hitWorld.z, glyphWorld.z, 1e-3f);
                        }
                    }
                }
            }
        }

        // 2d. Verify +/-35 deg relative pitch clamp on a huge 90 deg screen with max gap (+6 deg -> raw tilt > 38 deg)
        {
            XrPosef sp = identityPose(0.0f, 0.0f, -distM);
            float w90 = screenFlatWidth(90.0f, distM);
            float h90 = w90 * aspect;
            OverlayDanmakuZoneConfig c90;
            memset(&c90, 0, sizeof(c90));
            c90.requestedPos = DANMAKU_POS_ABOVE;
            c90.screenFovDeg = 90.0f;
            c90.screenVFovDeg = overlayVerticalFovDeg(90.0f, aspect);
            c90.screenDistM = distM;
            c90.cylinderSupported = 0;
            c90.fontDeg = 1.4f;
            c90.requestedOverhangDeg = 4.0f;
            c90.requestedGapDeg = 6.0f;
            c90.requestedRows = 3;
            OverlayDanmakuZoneLayout l90;
            overlayResolveDanmakuZone(&c90, &l90);
            OverlaySurfaceGeom s90;
            CHECK(overlayComputeDanmakuZoneSurface(sp, w90, h90, 0.0f, 0, 0, 0,
                                                   distM, 0.0f, midDistM, &l90, &s90) == 1);
            Vec3 n90 = quatRotate(s90.quadPose.orientation, zAxis);
            float tiltAngleDeg = acosf(clampf_test(vecDot(n90, zAxis), -1.0f, 1.0f)) * (180.0f / (float)M_PI);
            CHECK_NEAR(tiltAngleDeg, OVERLAY_STRIP_MAX_HINGE_TILT_DEG, 0.05f);
        }

        // 2d-bis. Mild curvature (curve=0.05, fov=30 deg) keeps tilted-cylinder hinge dev <= 2 mm:
        //         must select rigid tilted cylinder (useCylinder == 1) with < 2 mm hinge dev,
        //         centre normal to ref < 1 deg, and 1:1 glyph ray hit!
        {
            float mildR = screenCurvatureRadius(distM, 0.05f);
            float mildW = screenCurvedArcWidth(30.0f, distM, 0.05f);
            float mildH = mildW * aspect;
            float mildVFov = overlayVerticalFovDeg(30.0f, aspect);
            XrPosef spMild = makeYawPitchRollPose(0.0f, -20.0f, 0.0f,
                                                  (Vec3){ 0.0f, distM * sinf(20.0f * (float)M_PI / 180.0f),
                                                          -distM * cosf(20.0f * (float)M_PI / 180.0f) });
            OverlayDanmakuZoneConfig cm;
            memset(&cm, 0, sizeof(cm));
            cm.requestedPos = DANMAKU_POS_ABOVE;
            cm.screenFovDeg = 30.0f;
            cm.screenVFovDeg = mildVFov;
            cm.screenCenterElevDeg = 20.0f;
            cm.hasScreenPitch = 1;
            cm.screenPitchDeg = -20.0f;
            cm.screenDistM = distM;
            cm.cylinderSupported = 1;
            cm.screenCurved = 1;
            cm.screenRadius = mildR;
            cm.fontDeg = 1.4f;
            cm.requestedOverhangDeg = 4.0f;
            cm.requestedGapDeg = 1.0f;
            cm.requestedRows = 3;
            OverlayDanmakuZoneLayout lm;
            overlayResolveDanmakuZone(&cm, &lm);
            OverlaySurfaceGeom sm;
            CHECK(overlayComputeDanmakuZoneSurface(spMild, mildW, mildH, mildR, 1, 1, 0,
                                                   distM, 20.0f, midDistM, &lm, &sm) == 1);
            CHECK(sm.useCylinder == 1 && sm.useConicalProjection == 0);
            // Hinge deviation across width <= 2 mm
            float hm = lm.heightDeg * lm.texMarginV / (1.0f - 2.0f * lm.texMarginV);
            float expY = midDistM * tanf((lm.botElevDeg - hm) * ((float)M_PI / 180.0f));
            float zC = distM - midDistM;
            for (int ui = 0; ui < 5; ui++) {
                Vec3 wPt = evalSurfacePointUV(&sm, sampleU[ui], 1.0f);
                XrPosef p = { spMild.orientation, { wPt.x, wPt.y, wPt.z } };
                XrPosef loc = poseInFrame(spMild, p);
                float th = (sampleU[ui] - 0.5f) * sm.centralAngle;
                Vec3 expL = { sm.radius * sinf(th), expY, zC + sm.radius * (1.0f - cosf(th)) };
                Vec3 df = { loc.position.x - expL.x, loc.position.y - expL.y, loc.position.z - expL.z };
                CHECK(sqrtf(vecDot(df, df)) <= 0.002f);
            }
            // Centre normal points at refWorld < 1 deg
            Vec3 cW = evalSurfacePointUV(&sm, 0.5f, 0.5f);
            Vec3 cN = quatRotate(sm.axisPose.orientation, zAxis);
            CHECK(vecDot(cN, vecNorm(vecSub(refWorld, cW))) > cos1Deg);
            // Glyph-centre ray hit 1:1
            Vec3 gW = evalSurfacePointUV(&sm, 0.35f, 0.5f);
            float hu = -1.0f, hv = -1.0f;
            Vec3 hw = { 0.0f, 0.0f, 0.0f };
            CHECK(overlayDanmakuZoneRayHit(makeAimPoseToward(refWorld, gW), &sm, &lm, 0,
                                           &hu, &hv, &hw) == 1);
            CHECK_NEAR(hu, 0.35f, 1e-3f);
            CHECK_NEAR(hv, 0.5f, 1e-3f);
            CHECK_NEAR(hw.x, gW.x, 1e-3f);
            CHECK_NEAR(hw.y, gW.y, 1e-3f);
            CHECK_NEAR(hw.z, gW.z, 1e-3f);
        }
    }

    // 2e. Should-fix: Cylinder ray hit-test root selection by ray origin (inside -> far root t2,
    //     outside -> near root t1 first, fallback t2 when t1 lands on unused back half z >= 0)
    {
        XrPosef tilted = makeYawPitchRollPose(0.0f, -30.0f, 10.0f, (Vec3){ 0.0f, 1.5f, -2.598f });
        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_CROSS;
        cfg.screenFovDeg = fovDeg;
        cfg.screenVFovDeg = vFovDeg;
        cfg.screenCenterElevDeg = 30.0f;
        cfg.hasScreenPitch = 1;
        cfg.screenPitchDeg = -30.0f;
        cfg.screenDistM = distM;
        cfg.cylinderSupported = 1;
        cfg.area = 1;
        cfg.fontDeg = 1.4f;
        cfg.requestedOverhangDeg = 12.0f;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        OverlaySurfaceGeom surf;
        CHECK(overlayComputeDanmakuZoneSurface(tilted, flatW, flatH, 0.0f, 0, 1, 0,
                                               distM, 30.0f, 1.8f, &lay, &surf) == 1);
        CHECK(surf.useCylinder == 1);
        Vec3 glyphWorld = evalSurfacePointUV(&surf, 0.95f, 0.50f);
        Vec3 axZ = quatRotate(surf.axisPose.orientation, zAxis);

        // (a) Inside cylinder (c < 0): picks far root t2
        Vec3 insideO = {
            surf.axisPose.position.x + axZ.x * 0.20f,
            surf.axisPose.position.y + axZ.y * 0.20f,
            surf.axisPose.position.z + axZ.z * 0.20f
        };
        float hu = -1.0f, hv = -1.0f;
        Vec3 hw = { 0.0f, 0.0f, 0.0f };
        CHECK(overlayDanmakuZoneRayHit(makeAimPoseToward(insideO, glyphWorld), &surf, &lay, 0,
                                       &hu, &hv, &hw) == 1);
        CHECK_NEAR(hu, 0.95f, 1e-3f);
        CHECK_NEAR(hv, 0.50f, 1e-3f);

        // (b) Outside in front of cylinder (oLoc.z < -r, c > 0): picks near root t1!
        Vec3 glyphOutDir = vecNorm(vecSub(glyphWorld, (Vec3){ surf.axisPose.position.x,
                                                              surf.axisPose.position.y,
                                                              surf.axisPose.position.z }));
        Vec3 outsideFrontO = {
            glyphWorld.x + glyphOutDir.x * 1.2f,
            glyphWorld.y + glyphOutDir.y * 1.2f,
            glyphWorld.z + glyphOutDir.z * 1.2f
        };
        hu = -1.0f; hv = -1.0f;
        CHECK(overlayDanmakuZoneRayHit(makeAimPoseToward(outsideFrontO, glyphWorld), &surf, &lay, 0,
                                       &hu, &hv, &hw) == 1);
        CHECK_NEAR(hu, 0.95f, 1e-3f);
        CHECK_NEAR(hv, 0.50f, 1e-3f);
        CHECK_NEAR(hw.x, glyphWorld.x, 1e-3f);
        CHECK_NEAR(hw.y, glyphWorld.y, 1e-3f);
        CHECK_NEAR(hw.z, glyphWorld.z, 1e-3f);

        // (c) Outside behind cylinder axis (oLoc.z > +r, c > 0): t1 lands on z > 0, falls back to t2!
        Vec3 outsideBackO = {
            surf.axisPose.position.x + axZ.x * (surf.radius * 1.4f),
            surf.axisPose.position.y + axZ.y * (surf.radius * 1.4f),
            surf.axisPose.position.z + axZ.z * (surf.radius * 1.4f)
        };
        hu = -1.0f; hv = -1.0f;
        CHECK(overlayDanmakuZoneRayHit(makeAimPoseToward(outsideBackO, glyphWorld), &surf, &lay, 0,
                                       &hu, &hv, &hw) == 1);
        CHECK_NEAR(hu, 0.95f, 1e-3f);
        CHECK_NEAR(hv, 0.50f, 1e-3f);
    }

    // 3. M1 Conical surround exhaustive azimuth sweep (-75..+75 in 5 deg steps):
    //    screen spans {70, 90} deg x subtitle offset {0, 5} deg x {flat, curved} x {cylSup 0, 1}
    {
        const float screenSpans[2] = { 70.0f, 90.0f };
        const float subOffsets[2] = { 0.0f, 5.0f };
        Vec3 anchor = { 0.0f, 1.5f, 0.0f };

        for (int si = 0; si < 2; si++) {
            float spanFov = screenSpans[si];
            float spanVFov = overlayVerticalFovDeg(spanFov, aspect);
            for (int oi = 0; oi < 2; oi++) {
                float subOffDeg = subOffsets[oi];
                for (int curved = 0; curved <= 1; curved++) {
                    float sr = curved ? screenCurvatureRadius(distM, 0.6f) : 0.0f;
                    float sw = curved ? screenCurvedArcWidth(spanFov, distM, 0.6f) : screenFlatWidth(spanFov, distM);
                    float sh = sw * aspect;
                    XrPosef sp = identityPose(anchor.x, anchor.y, anchor.z - distM);

                    float scrBotWorld = overlayComputeScreenBottomWorldElevDeg(
                            anchor, sp, sw, sh, sr, curved, -spanVFov * 0.5f);
                    float picBotRel = -spanVFov * 0.5f;
                    float subBotRel = picBotRel - subOffDeg;
                    float barBotRel = overlayComputeControlBarBottomRelDeg(
                            0, DANMAKU_POS_SURROUND, 0.0f, subOffDeg > 0.1f ? 1 : 0, subBotRel,
                            spanFov, spanVFov, 1.0f);
                    float stackBotRel = barBotRel < subBotRel ? barBotRel : subBotRel;
                    float stackBotWorld = (subOffDeg > 0.1f)
                            ? overlayComputeUnderScreenStackBottomWorldElevDeg(
                                    anchor, sp, sw, sr, curved, distM, stackBotRel, scrBotWorld - subOffDeg)
                            : scrBotWorld;

                    OverlaySurroundEdgeProfile scrProf, stackProf;
                    overlayComputeScreenBottomEdgeProfile(anchor, sp, sw, sh, sr, curved, &scrProf);
                    if (subOffDeg > 0.1f) {
                        overlayComputeUnderScreenStackBottomEdgeProfile(
                                anchor, sp, sw, sr, curved, distM, stackBotRel, &stackProf);
                    }

                    for (int cylSup = 0; cylSup <= 1; cylSup++) {
                        OverlayDanmakuZoneConfig cfg;
                        memset(&cfg, 0, sizeof(cfg));
                        cfg.requestedPos = DANMAKU_POS_SURROUND;
                        cfg.screenFovDeg = spanFov;
                        cfg.screenVFovDeg = spanVFov;
                        cfg.screenCenterElevDeg = 0.0f;
                        cfg.hasScreenPitch = 1;
                        cfg.screenPitchDeg = 0.0f;
                        cfg.hasScreenBotWorldElev = 1;
                        cfg.screenBotWorldElevDeg = scrBotWorld;
                        cfg.hasScreenBotProfile = 1;
                        cfg.screenBotProfile = scrProf;
                        cfg.screenDistM = distM;
                        cfg.cylinderSupported = cylSup;
                        cfg.screenCurved = curved;
                        cfg.screenRadius = sr;
                        cfg.fontDeg = 1.4f;
                        cfg.requestedRows = 3;
                        cfg.belowTopOffsetDeg = subOffDeg;
                        if (subOffDeg > 0.1f) {
                            cfg.hasUnderScreenStackBotWorldElev = 1;
                            cfg.underScreenStackBotWorldElevDeg = stackBotWorld;
                            cfg.hasUnderScreenStackBotProfile = 1;
                            cfg.underScreenStackBotProfile = stackProf;
                        }

                        OverlayDanmakuZoneLayout lay;
                        overlayResolveDanmakuZone(&cfg, &lay);
                        OverlaySurfaceGeom surf;
                        CHECK(overlayComputeSurroundSurface(anchor, sp, distM, cylSup, &lay, &surf) == 1);
                        // Great-circle surround uses native pitched cylinder when supported, segmented projection otherwise
                        CHECK(surf.useCylinder == (cylSup ? 1 : 0) && surf.useConicalProjection == (cylSup ? 0 : 1));

                        float expCenterElev = 0.5f * (lay.topElevDeg + lay.botElevDeg);
                        float expHalfH = 0.5f * (lay.topElevDeg - lay.botElevDeg);
                        float expRadius = overlaySurroundRadiusM(distM);
                        float halfSpanDeg = spanFov * 0.5f;
                        Vec3 bandUp = quatRotate(surf.axisPose.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });

                        // Great-circle arc length is r * centralAngle (exact 1:1 aspect, no cos(e) compensation)
                        float bandW = expectSurroundBandWidthDeg(expCenterElev, 0.0f);
                        CHECK_NEAR(surf.quadWidth, expRadius * bandW * ((float)M_PI / 180.0f), 1e-4f);

                        // Sample the band angle across the texture in 31 even steps (az -75..+75 of the
                        // content window maps onto theta -bandW/2..+bandW/2)
                        for (int az = -75; az <= 75; az += 5) {
                            float th = (float)az * (bandW / OVERLAY_SURROUND_SPAN_DEG);
                            Vec3 topPt, midPt, nrm, rightV;
                            CHECK(evalConicalSegmentAtAzimuth(&surf, th, lay.texMarginV, &topPt, &nrm, &rightV) == 1);
                            CHECK(evalConicalSegmentAtAzimuth(&surf, th, 0.5f, &midPt, NULL, NULL) == 1);

                            Vec3 toTop = vecSub(topPt, anchor);
                            float topHoriz = sqrtf(toTop.x * toTop.x + toTop.z * toTop.z);
                            float topElevAtAz = atan2f(toTop.y, topHoriz) * (180.0f / (float)M_PI);
                            float topWorldAzDeg = atan2f(-toTop.x, -toTop.z) * (180.0f / (float)M_PI);

                            // Band top elevation matches exact great-circle formula at its world azimuth!
                            float expTopAtAz = overlaySurroundWorldElevAtAzimuth(
                                    expCenterElev, expHalfH, topWorldAzDeg, NULL);
                            CHECK_NEAR(topElevAtAz, expTopAtAz, 0.15f);

                            // Midline world elevation matches asin(sin(e) * cos(theta))!
                            Vec3 fromHead = vecSub(midPt, anchor);
                            float midDist = sqrtf(vecDot(fromHead, fromHead));
                            CHECK_NEAR(midDist, expRadius, 0.005f);
                            float midElevAtTheta = asinf(fmaxf(-1.0f, fminf(1.0f, fromHead.y / midDist))) * (180.0f / (float)M_PI);
                            float expMidElev = asinf(sinf(expCenterElev * ((float)M_PI / 180.0f))
                                                     * cosf(th * ((float)M_PI / 180.0f))) * (180.0f / (float)M_PI);
                            CHECK_NEAR(midElevAtTheta, expMidElev, 0.1f);

                            // Normal-to-head error < 1 deg everywhere!
                            Vec3 toHead = vecNorm(vecSub(anchor, midPt));
                            CHECK(vecDot(nrm, toHead) > cos1Deg);

                            // Row tangent is horizontal at exact band centre (zero roll) and perpendicular to bandUp everywhere!
                            CHECK(fabsf(vecDot(rightV, bandUp)) < sinHalfDeg);
                            if (az == 0) {
                                Vec3 centerRight = quatRotate(surf.quadPose.orientation, (Vec3){ 1.0f, 0.0f, 0.0f });
                                CHECK(fabsf(centerRight.y) < sinHalfDeg);
                                // The centre segment sits (idx + 0.5) / n - 0.5 of the band off centre
                                OverlaySurroundSegment csegs[OVERLAY_SURROUND_MAX_SEGMENTS];
                                int cn = overlayBuildSurroundFlatSegments(&surf, csegs, OVERLAY_SURROUND_MAX_SEGMENTS);
                                int cIdx = cn / 2;
                                float segTh = (0.5f - ((float)cIdx + 0.5f) / (float)cn) * bandW;
                                float expSegY = sinf(expCenterElev * ((float)M_PI / 180.0f))
                                        * sinf(segTh * ((float)M_PI / 180.0f));
                                CHECK_NEAR(rightV.y, expSegY, 1e-3f);
                            }

                            // Full-width clearance across the whole azimuth span of the screen (never inside picture or stack!)
                            if (fabsf(topWorldAzDeg) <= halfSpanDeg + 0.1f) {
                                float azRad = topWorldAzDeg * ((float)M_PI / 180.0f);
                                float horizAtAz;
                                if (curved && sr > 1e-4f) {
                                    float alpha = fabsf(azRad);
                                    float k = 1.0f - (distM / sr);
                                    float sinA = sinf(alpha);
                                    float cosA = cosf(alpha);
                                    float disc = 1.0f - k * k * sinA * sinA;
                                    if (disc < 0.0f) disc = 0.0f;
                                    horizAtAz = sr * (sqrtf(disc) - k * cosA);
                                }
                                else {
                                    float xAtAz = distM * tanf(azRad);
                                    horizAtAz = sqrtf(xAtAz * xAtAz + distM * distM);
                                }
                                float scrBotAtAz = atan2f(-sh * 0.5f, horizAtAz) * (180.0f / (float)M_PI);
                                float stackY = distM * tanf(stackBotRel * ((float)M_PI / 180.0f));
                                float stackBotAtAz = atan2f(stackY, horizAtAz) * (180.0f / (float)M_PI);
                                // Never inside the picture (and holds 4 deg / 2 deg clearance whenever above -50 floor)
                                CHECK(topElevAtAz < scrBotAtAz - 0.5f);
                                if (expCenterElev > OVERLAY_SURROUND_MIN_CENTER_DEG + 0.1f) {
                                    CHECK(topElevAtAz <= scrBotAtAz - OVERLAY_SURROUND_SCREEN_CLEARANCE_DEG + 0.2f);
                                    if (subOffDeg > 0.1f) {
                                        CHECK(topElevAtAz <= stackBotAtAz - OVERLAY_SURROUND_STACK_CLEARANCE_DEG + 0.2f);
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // 4. Subtitle stack & danmaku non-overlap at tilts +/-30 and +/-60 (plus 0, +/-20, +/-45),
    //    covering both auto-facing high/low placements and manual eye-level tilts, flat and curved.
    {
        struct TiltCase { float elevDeg; float pitchDeg; };
        const struct TiltCase cases[] = {
            {   0.0f,   0.0f },
            {  20.0f, -20.0f },
            { -20.0f,  20.0f },
            {  30.0f, -30.0f },
            { -30.0f,  30.0f },
            {  45.0f, -45.0f },
            { -45.0f,  45.0f },
            {  60.0f, -60.0f },
            { -60.0f,  60.0f },
            {   0.0f,  30.0f },
            {   0.0f, -30.0f },
            {   0.0f,  60.0f },
            {   0.0f, -60.0f },
        };
        const int numCases = (int)(sizeof(cases) / sizeof(cases[0]));
        const int dmPositions[3] = { DANMAKU_POS_ABOVE, DANMAKU_POS_BELOW, DANMAKU_POS_SURROUND };

        for (int ci = 0; ci < numCases; ci++) {
            float elevDeg = cases[ci].elevDeg;
            float pitchDeg = cases[ci].pitchDeg;
            float elevRad = elevDeg * ((float)M_PI / 180.0f);
            Vec3 spPos = { 0.0f, distM * sinf(elevRad), -distM * cosf(elevRad) };
            XrPosef sp = makeYawPitchRollPose(0.0f, pitchDeg, 0.0f, spPos);
            Vec3 scrNrm = quatRotate(sp.orientation, zAxis);

            for (int curved = 0; curved <= 1; curved++) {
                float sw = curved ? curvedW : flatW;
                float sh = curved ? curvedH : flatH;
                float sr = curved ? curvedR : 0.0f;

                for (int di = 0; di < 3; di++) {
                    OverlaySubtitlePlacementConfig scfg;
                    memset(&scfg, 0, sizeof(scfg));
                    scfg.posMode = SUBTITLE_POS_BELOW;
                    scfg.active = 1;
                    scfg.visible = 1;
                    scfg.screenFovDeg = fovDeg;
                    scfg.screenVFovDeg = vFovDeg;
                    scfg.screenCenterElevDeg = elevDeg;
                    scfg.screenPitchDeg = pitchDeg;
                    scfg.screenDistM = distM;
                    scfg.contentHeightFrac = 0.39f;
                    scfg.reserveHeightFrac = 0.39f;
                    scfg.inPicturePosDeg = 2.0f;
                    OverlaySubtitlePlacementLayout subLay;
                    overlayResolveSubtitleBelowPlacement(&scfg, &subLay);

                    OverlayDanmakuZoneConfig dcfg;
                    memset(&dcfg, 0, sizeof(dcfg));
                    dcfg.requestedPos = dmPositions[di];
                    dcfg.screenFovDeg = fovDeg;
                    dcfg.screenVFovDeg = vFovDeg;
                    dcfg.screenCenterElevDeg = elevDeg;
                    dcfg.hasScreenPitch = 1;
                    dcfg.screenPitchDeg = pitchDeg;
                    dcfg.screenDistM = distM;
                    dcfg.cylinderSupported = 1;
                    dcfg.screenCurved = curved;
                    dcfg.screenRadius = sr;
                    dcfg.fontDeg = 1.4f;
                    dcfg.requestedOverhangDeg = 10.0f;
                    dcfg.requestedGapDeg = 1.0f;
                    dcfg.requestedRows = 3;
                    dcfg.belowTopOffsetDeg = subLay.belowReserveDeg;

                    Vec3 origin = { 0.0f, 0.0f, 0.0f };
                    float scrBotWorld3D = overlayComputeScreenBottomWorldElevDeg(
                            origin, sp, sw, sh, sr, curved, elevDeg - vFovDeg * 0.5f);

                    dcfg.hasScreenBotWorldElev = 1;
                    dcfg.screenBotWorldElevDeg = scrBotWorld3D;
                    float stackWorld3D = scrBotWorld3D;
                    if (dcfg.requestedPos == DANMAKU_POS_SURROUND && dcfg.belowTopOffsetDeg > 1e-4f) {
                        float picBotRel = -vFovDeg * 0.5f;
                        float subBotRel = picBotRel - dcfg.belowTopOffsetDeg;
                        float barBotRel = overlayComputeControlBarBottomRelDeg(
                                0, DANMAKU_POS_SURROUND, 0.0f, 1, subBotRel, fovDeg, vFovDeg, 1.0f);
                        float stackBotRel = barBotRel < subBotRel ? barBotRel : subBotRel;
                        stackWorld3D = overlayComputeUnderScreenStackBottomWorldElevDeg(
                                origin, sp, sw, sr, curved, distM, stackBotRel,
                                scrBotWorld3D - (picBotRel - stackBotRel));
                        dcfg.hasUnderScreenStackBotWorldElev = 1;
                        dcfg.underScreenStackBotWorldElevDeg = stackWorld3D;
                    }
                    OverlayDanmakuZoneLayout dmLay;
                    overlayResolveDanmakuZone(&dcfg, &dmLay);

                    if (dcfg.requestedPos == DANMAKU_POS_SURROUND) {
                        if (subLay.placedBelow && stackWorld3D > -46.0f) {
                            CHECK(dmLay.topElevDeg <= stackWorld3D - OVERLAY_SURROUND_STACK_CLEARANCE_DEG + 0.05f);
                        }
                    }

                    if (subLay.fallbackAbove && dmLay.effectivePos == DANMAKU_POS_ABOVE) {
                        scfg.aboveDanmakuActive = 1;
                        scfg.aboveDanmakuTopElevDeg = dmLay.topElevDeg;
                        overlayResolveSubtitleBelowPlacement(&scfg, &subLay);
                    }

                    if (!subLay.fallbackInside) {
                        OverlaySurfaceGeom subSurf;
                        CHECK(overlayComputeSubtitlePlaneSurface(sp, sw, sh, sr, curved, 1, 0,
                                                                 distM, &subLay, &subSurf) == 1);
                        XrPosef subP = subSurf.useCylinder ? subSurf.axisPose : subSurf.quadPose;
                        CHECK_NEAR(vecDot(quatRotate(subP.orientation, zAxis), scrNrm), 1.0f, 1e-4f);
                    }

                    if (subLay.placedBelow && dmLay.effectivePos == DANMAKU_POS_BELOW) {
                        CHECK(dmLay.topElevDeg <= subLay.slotBotElevDeg - 0.5f);
                    }
                    if (subLay.fallbackAbove && dmLay.effectivePos == DANMAKU_POS_ABOVE) {
                        CHECK(subLay.aboveDanmakuAnchored == 1);
                        CHECK(subLay.contentBotElevDeg >= dmLay.topElevDeg + 0.25f);
                    }
                }
            }
        }
    }

    // 5. Head-locked and in-room modes follow screenPose when tilted, keep level (0, 0) when level
    {
        XrPosef hlLevel = identityPose(0.0f, 0.0f, -distM);
        float d = 0.0f, fov = 0.0f, vf = 0.0f, el = 99.0f, pt = 99.0f;
        overlayComputeSubtitleScreenContext(hlLevel, 1, 0, (Vec3){ 0.0f, 1.6f, 0.0f },
                                            flatW, aspect, 0.0f, 0, distM,
                                            &d, &fov, &vf, &el, &pt);
        CHECK_NEAR(el, 0.0f, 1e-4f);
        CHECK_NEAR(pt, 0.0f, 1e-4f);

        XrPosef hlTilted = makeYawPitchRollPose(0.0f, -20.0f, 0.0f,
                                                (Vec3){ 0.0f, distM * sinf(20.0f * (float)M_PI / 180.0f),
                                                        -distM * cosf(20.0f * (float)M_PI / 180.0f) });
        overlayComputeSubtitleScreenContext(hlTilted, 1, 0, (Vec3){ 0.0f, 1.6f, 0.0f },
                                            flatW, aspect, 0.0f, 0, distM,
                                            &d, &fov, &vf, &el, &pt);
        CHECK_NEAR(el, 20.0f, 1e-2f);
        CHECK_NEAR(pt, -20.0f, 1e-2f);

        // In-room mode: CROSS stays coplanar with vertical wall; tilted screen follows tilted pose
        OverlayDanmakuZoneConfig rcfg;
        memset(&rcfg, 0, sizeof(rcfg));
        rcfg.requestedPos = DANMAKU_POS_CROSS;
        rcfg.screenFovDeg = fovDeg;
        rcfg.screenVFovDeg = vFovDeg;
        rcfg.screenDistM = distM;
        rcfg.cylinderSupported = 1;
        rcfg.roomOn = 1;
        rcfg.roomMaxWidthDeg = 60.0f;
        rcfg.area = 1;
        rcfg.fontDeg = 1.4f;
        rcfg.requestedOverhangDeg = 10.0f;
        OverlayDanmakuZoneLayout rlay;
        overlayResolveDanmakuZone(&rcfg, &rlay);

        XrPosef roomVertical = identityPose(0.0f, 0.0f, -distM);
        OverlaySurfaceGeom roomVertSurf;
        CHECK(overlayComputeDanmakuZoneSurface(roomVertical, flatW, flatH, 0.0f, 0, 1, 1,
                                               distM, 0.0f, midDistM, &rlay, &roomVertSurf) == 1);
        XrPosef rvP = roomVertSurf.useCylinder ? roomVertSurf.axisPose : roomVertSurf.quadPose;
        CHECK_NEAR(vecDot(quatRotate(rvP.orientation, zAxis), zAxis), 1.0f, 1e-5f);

        OverlaySurfaceGeom roomTiltSurf;
        CHECK(overlayComputeDanmakuZoneSurface(hlTilted, flatW, flatH, 0.0f, 0, 1, 1,
                                               distM, 20.0f, midDistM, &rlay, &roomTiltSurf) == 1);
        XrPosef rtP = roomTiltSurf.useCylinder ? roomTiltSurf.axisPose : roomTiltSurf.quadPose;
        CHECK_NEAR(vecDot(quatRotate(rtP.orientation, zAxis),
                          quatRotate(hlTilted.orientation, zAxis)), 1.0f, 1e-4f);

        // SHOULD-FIX 2: In-room mode ABOVE/BELOW strips tilt toward the seat (0,0,0) too
        OverlayDanmakuZoneConfig rStripCfg = rcfg;
        rStripCfg.requestedPos = DANMAKU_POS_ABOVE;
        rStripCfg.requestedGapDeg = 1.0f;
        rStripCfg.requestedRows = 3;
        OverlayDanmakuZoneLayout rStripLay;
        overlayResolveDanmakuZone(&rStripCfg, &rStripLay);
        OverlaySurfaceGeom rStripSurf;
        CHECK(overlayComputeDanmakuZoneSurface(roomVertical, flatW, flatH, 0.0f, 0, 1, 1,
                                               distM, 0.0f, midDistM, &rStripLay, &rStripSurf) == 1);
        XrPosef rStripPose = rStripSurf.useCylinder ? rStripSurf.axisPose : rStripSurf.quadPose;
        Vec3 rStripCenter = evalSurfacePointUV(&rStripSurf, 0.5f, 0.5f);
        Vec3 rStripNrm = quatRotate(rStripPose.orientation, zAxis);
        Vec3 rStripToSeat = vecNorm(vecSub(screenPlacementOrigin(), rStripCenter));
        CHECK(vecDot(rStripNrm, rStripToSeat) > cos1Deg);
    }
}

static void projectWorldToNdc(const float vp[16], Vec3 w, float* outX, float* outY) {
    float cx = vp[0] * w.x + vp[4] * w.y + vp[8] * w.z + vp[12];
    float cy = vp[1] * w.x + vp[5] * w.y + vp[9] * w.z + vp[13];
    float cw = vp[3] * w.x + vp[7] * w.y + vp[11] * w.z + vp[15];
    *outX = cx / cw;
    *outY = cy / cw;
}

static void checkProjViewContainsVisibleVerts(const OverlaySurfaceGeom* surf,
                                              XrPosef eyePose, XrFovf eyeFullFov,
                                              const OverlayDanmakuProjView* pv,
                                              int requireAllVertsInFov) {
    float proj[16], view[16], vp[16];
    projectionFromFov(proj, pv->fov, 0.05f, 60.0f);
    viewFromPose(view, eyePose);
    matMul(vp, proj, view);

    OverlaySurroundSegment segs[OVERLAY_SURROUND_MAX_SEGMENTS];
    int nSeg = 0;
    if (surf->useConicalProjection || surf->useCylinder) {
        nSeg = overlayBuildSurroundFlatSegments(surf, segs, OVERLAY_SURROUND_MAX_SEGMENTS);
    }
    else {
        memset(&segs[0], 0, sizeof(segs[0]));
        segs[0].pose = surf->quadPose;
        segs[0].width = surf->quadWidth;
        segs[0].topWidth = surf->quadWidth;
        segs[0].botWidth = surf->quadWidth;
        segs[0].height = surf->quadHeight;
        nSeg = 1;
    }
    CHECK(nSeg > 0);

    Vec3 eyePos = { eyePose.position.x, eyePose.position.y, eyePose.position.z };
    XrQuaternionf invEyeQ = quatConj(eyePose.orientation);
    int totalVerts = 0;
    int inFullVerts = 0;
    int inFullSamples = 0;
    for (int i = 0; i < nSeg; i++) {
        float topW = segs[i].topWidth > 1e-4f ? segs[i].topWidth : segs[i].width;
        float botW = segs[i].botWidth > 1e-4f ? segs[i].botWidth : segs[i].width;
        float hwt = topW * 0.5f;
        float hwb = botW * 0.5f;
        float hh = segs[i].height * 0.5f;
        Vec3 localCorners[4] = {
            { -hwt,  hh, 0.0f },
            {  hwt,  hh, 0.0f },
            {  hwb, -hh, 0.0f },
            { -hwb, -hh, 0.0f }
        };
        for (int c = 0; c < 4; c++) {
            totalVerts++;
            Vec3 rot = quatRotate(segs[i].pose.orientation, localCorners[c]);
            Vec3 w = {
                segs[i].pose.position.x + rot.x,
                segs[i].pose.position.y + rot.y,
                segs[i].pose.position.z + rot.z
            };
            Vec3 e = quatRotate(invEyeQ, vecSub(w, eyePos));
            if (e.z >= -0.05f) {
                continue;
            }
            float ax = atan2f(e.x, -e.z);
            float ay = atan2f(e.y, -e.z);
            if (ax >= eyeFullFov.angleLeft && ax <= eyeFullFov.angleRight
                    && ay >= eyeFullFov.angleDown && ay <= eyeFullFov.angleUp) {
                inFullVerts++;
                inFullSamples++;
                float nx = 0.0f, ny = 0.0f;
                projectWorldToNdc(vp, w, &nx, &ny);
                CHECK(nx >= -1.001f && nx <= 1.001f);
                CHECK(ny >= -1.001f && ny <= 1.001f);
            }
        }
        // For single wide flat quads whose 4 corners can straddle an asymmetric eye frustum,
        // also check interior midline points (u=0.5, v in {0, 0.5, 1}) inside eyeFullFov.
        if (nSeg == 1) {
            static const float midV[3] = { -1.0f, 0.0f, 1.0f };
            for (int k = 0; k < 3; k++) {
                Vec3 loc = { 0.0f, midV[k] * hh, 0.0f };
                Vec3 rot = quatRotate(segs[i].pose.orientation, loc);
                Vec3 w = {
                    segs[i].pose.position.x + rot.x,
                    segs[i].pose.position.y + rot.y,
                    segs[i].pose.position.z + rot.z
                };
                Vec3 e = quatRotate(invEyeQ, vecSub(w, eyePos));
                if (e.z >= -0.05f) continue;
                float ax = atan2f(e.x, -e.z);
                float ay = atan2f(e.y, -e.z);
                if (ax >= eyeFullFov.angleLeft && ax <= eyeFullFov.angleRight
                        && ay >= eyeFullFov.angleDown && ay <= eyeFullFov.angleUp) {
                    inFullSamples++;
                    float nx = 0.0f, ny = 0.0f;
                    projectWorldToNdc(vp, w, &nx, &ny);
                    CHECK(nx >= -1.001f && nx <= 1.001f);
                    CHECK(ny >= -1.001f && ny <= 1.001f);
                }
            }
        }
    }
    CHECK(inFullSamples > 0);
    if (requireAllVertsInFov) {
        CHECK(inFullVerts == totalVerts);
    }
}

// Review round 2 verification:
// - Per-eye narrowed asymmetric projection FOV & native-density buffer sizing for S=50/70/90
//   strips (flat & curved, pitch 0/+-20) and 150 deg great-circle surround band, across IPD 58..72 mm
//   and head offsets up to 0.3 m from origin.
// - SHOULD-FIX 1 fallback surface when segmented projection fails (coplanar strip / pitched surround cylinder).
static void testDanmakuProjectionSharpnessAndFallback(void) {
    const float distM = 3.0f;
    const float midDistM = 2.4f;
    const float aspect = 9.0f / 16.0f;
    const float deg = (float)M_PI / 180.0f;

    struct HeadsetCfg {
        int recW, recH, maxW, maxH, glMax;
        XrFovf fov[2];
    };
    const struct HeadsetCfg headsets[2] = {
        // PICO 4-like symmetric 2160x2160, +-52 deg
        { 2160, 2160, 4096, 4096, 16384, {
            { -52.0f * deg, 52.0f * deg, 52.0f * deg, -52.0f * deg },
            { -52.0f * deg, 52.0f * deg, 52.0f * deg, -52.0f * deg }
        }},
        // Quest 3-like asymmetric 2064x2208, [-54, +44] / [-44, +54] x +-48 deg
        { 2064, 2208, 4096, 4096, 16384, {
            { -54.0f * deg, 44.0f * deg, 48.0f * deg, -48.0f * deg },
            { -44.0f * deg, 54.0f * deg, 48.0f * deg, -48.0f * deg }
        }}
    };
    const float ipds[3] = { 0.058f, 0.063f, 0.072f };
    const Vec3 headOffsets[7] = {
        {  0.0f,  0.0f,  0.0f },
        {  0.30f, 0.0f,  0.0f },
        { -0.30f, 0.0f,  0.0f },
        {  0.0f,  0.30f, 0.0f },
        {  0.0f, -0.30f, 0.0f },
        {  0.0f,  0.0f,  0.30f },
        {  0.0f,  0.0f, -0.30f }
    };

    // 1. S=50/70/90 strips (flat and curved, pitch 0/+-20) x both headsets x IPD 58..72 mm x 0.3 m offsets
    const float stripFovs[3] = { 50.0f, 70.0f, 90.0f };
    const float stripPitches[3] = { 0.0f, 20.0f, -20.0f };
    for (int si = 0; si < 3; si++) {
        float sFov = stripFovs[si];
        float sVFov = overlayVerticalFovDeg(sFov, aspect);
        for (int curved = 0; curved <= 1; curved++) {
            float sr = curved ? screenCurvatureRadius(distM, 0.5f) : 0.0f;
            float sw = curved ? screenCurvedArcWidth(sFov, distM, 0.5f) : screenFlatWidth(sFov, distM);
            float sh = sw * aspect;
            for (int pi = 0; pi < 3; pi++) {
                float pitchDeg = stripPitches[pi];
                float elevDeg = -pitchDeg;
                float elevRad = elevDeg * deg;
                Vec3 spPos = { 0.0f, distM * sinf(elevRad), -distM * cosf(elevRad) };
                XrPosef sp = makeYawPitchRollPose(0.0f, pitchDeg, 0.0f, spPos);

                OverlayDanmakuZoneConfig cfg;
                memset(&cfg, 0, sizeof(cfg));
                cfg.requestedPos = DANMAKU_POS_ABOVE;
                cfg.screenFovDeg = sFov;
                cfg.screenVFovDeg = sVFov;
                cfg.screenCenterElevDeg = elevDeg;
                cfg.hasScreenPitch = 1;
                cfg.screenPitchDeg = pitchDeg;
                cfg.screenDistM = distM;
                cfg.cylinderSupported = 1;
                cfg.screenCurved = curved;
                cfg.screenRadius = sr;
                cfg.fontDeg = 1.4f;
                cfg.requestedOverhangDeg = 10.0f;
                cfg.requestedGapDeg = 1.0f;
                cfg.requestedRows = 3;

                OverlayDanmakuZoneLayout lay;
                overlayResolveDanmakuZone(&cfg, &lay);
                OverlaySurfaceGeom surf;
                CHECK(overlayComputeDanmakuZoneSurface(sp, sw, sh, sr, curved, 1, 0,
                                                       distM, elevDeg, midDistM, &lay, &surf) == 1);

                // Look toward the screen elevation so the eye views the strip naturally
                XrQuaternionf headLook = axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, elevRad);
                for (int hi = 0; hi < 2; hi++) {
                    const struct HeadsetCfg* hs = &headsets[hi];
                    for (int ii = 0; ii < 3; ii++) {
                        float halfIpd = ipds[ii] * 0.5f;
                        for (int oi = 0; oi < 7; oi++) {
                            for (int eye = 0; eye < 2; eye++) {
                                float eyeSign = (eye == 0) ? -1.0f : 1.0f;
                                XrPosef eyePose;
                                eyePose.orientation = headLook;
                                eyePose.position.x = headOffsets[oi].x + eyeSign * halfIpd;
                                eyePose.position.y = headOffsets[oi].y;
                                eyePose.position.z = headOffsets[oi].z;

                                OverlayDanmakuProjView pv;
                                CHECK(overlayComputeDanmakuProjView(
                                        &surf, eyePose, hs->fov[eye],
                                        hs->recW, hs->recH, hs->maxW, hs->maxH, hs->glMax,
                                        OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG, &pv) == 1);
                                CHECK(pv.visible == 1);
                                CHECK(pv.width <= OVERLAY_DANMAKU_PROJ_MAX_DIM);
                                CHECK(pv.height <= OVERLAY_DANMAKU_PROJ_MAX_DIM);
                                CHECK(pv.pxPerDegX >= pv.nativePxPerDegX - 1e-3f);
                                CHECK(pv.pxPerDegY >= pv.nativePxPerDegY - 1e-3f);
                                // Tight vertical FOV: strip takes < 35 deg vertically (vs 96..104 deg full eye)
                                CHECK(pv.fovHDeg < 35.0f);
                                CHECK(pv.fov.angleLeft >= hs->fov[eye].angleLeft - 1e-5f);
                                CHECK(pv.fov.angleRight <= hs->fov[eye].angleRight + 1e-5f);
                                CHECK(pv.fov.angleDown >= hs->fov[eye].angleDown - 1e-5f);
                                CHECK(pv.fov.angleUp <= hs->fov[eye].angleUp + 1e-5f);

                                // For S=50 symmetric headset, ALL vertices fit inside eyeFullFov even at 0.3 m offset!
                                int requireAll = (sFov <= 50.5f && hi == 0) ? 1 : 0;
                                checkProjViewContainsVisibleVerts(&surf, eyePose, hs->fov[eye], &pv, requireAll);
                                if (hi == 0 && pi == 0 && ii == 1 && oi == 0 && eye == 0) {
                                    printf("  [proj] S=%.0f curved=%d conic=%d fov=%.1fx%.1f vp=%dx%d px/deg=%.1fx%.1f (native %.1f)\n",
                                           sFov, curved, surf.useConicalProjection,
                                           pv.fovWDeg, pv.fovHDeg, pv.width, pv.height,
                                           pv.pxPerDegX, pv.pxPerDegY, pv.nativePxPerDegX);
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // 2. 150 deg great-circle surround band (cylinderless projection path): >= native density in BOTH axes,
    //    tight vertical FOV, and every segment vertex inside eyeFullFov contained across IPD 58..72 mm,
    //    0.3 m head offsets, and head yaws (-35, 0, +35 deg) covering the full 150 deg arc!
    {
        Vec3 anchor = { 0.0f, 0.0f, 0.0f };
        XrPosef sp = identityPose(0.0f, 0.0f, -distM);
        float sFov = 70.0f;
        float sVFov = overlayVerticalFovDeg(sFov, aspect);
        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_SURROUND;
        cfg.screenFovDeg = sFov;
        cfg.screenVFovDeg = sVFov;
        cfg.screenDistM = distM;
        cfg.cylinderSupported = 1;
        cfg.fontDeg = 1.4f;
        cfg.requestedRows = 3;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        OverlaySurfaceGeom surfCyl;
        CHECK(overlayComputeSurroundSurface(anchor, sp, distM, 1, &lay, &surfCyl) == 1);
        CHECK(surfCyl.useCylinder == 1 && surfCyl.useConicalProjection == 0);
        // Cylinderless SURROUND (or debug.dreama.dm.proj=2) uses segmented projection
        OverlaySurfaceGeom surf;
        CHECK(overlayComputeSurroundSurface(anchor, sp, distM, 0, &lay, &surf) == 1);
        CHECK(surf.useCylinder == 0 && surf.useConicalProjection == 1);

        const float yaws[3] = { -35.0f, 0.0f, 35.0f };
        for (int hi = 0; hi < 2; hi++) {
            const struct HeadsetCfg* hs = &headsets[hi];
            for (int yi = 0; yi < 3; yi++) {
                XrQuaternionf yawQ = axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, yaws[yi] * deg);
                Vec3 rightDir = quatRotate(yawQ, (Vec3){ 1.0f, 0.0f, 0.0f });
                for (int ii = 0; ii < 3; ii++) {
                    float halfIpd = ipds[ii] * 0.5f;
                    for (int oi = 0; oi < 7; oi++) {
                        for (int eye = 0; eye < 2; eye++) {
                            float eyeSign = (eye == 0) ? -1.0f : 1.0f;
                            XrPosef eyePose;
                            eyePose.orientation = yawQ;
                            eyePose.position.x = headOffsets[oi].x + rightDir.x * (eyeSign * halfIpd);
                            eyePose.position.y = headOffsets[oi].y + rightDir.y * (eyeSign * halfIpd);
                            eyePose.position.z = headOffsets[oi].z + rightDir.z * (eyeSign * halfIpd);

                            OverlayDanmakuProjView pv;
                            CHECK(overlayComputeDanmakuProjView(
                                    &surf, eyePose, hs->fov[eye],
                                    hs->recW, hs->recH, hs->maxW, hs->maxH, hs->glMax,
                                    OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG, &pv) == 1);
                            CHECK(pv.visible == 1);
                            CHECK(pv.width <= OVERLAY_DANMAKU_PROJ_MAX_DIM);
                            CHECK(pv.height <= OVERLAY_DANMAKU_PROJ_MAX_DIM);
                            CHECK(pv.pxPerDegX >= pv.nativePxPerDegX - 1e-3f);
                            CHECK(pv.pxPerDegY >= pv.nativePxPerDegY - 1e-3f);
                            // Tight vertical FOV on surround band (vs 96..104 deg full eye)
                            CHECK(pv.fovHDeg < 48.0f);
                            checkProjViewContainsVisibleVerts(&surf, eyePose, hs->fov[eye], &pv, 0);
                            if (hi == 0 && yi == 1 && ii == 1 && oi == 0 && eye == 0) {
                                printf("  [proj] SURROUND 150deg fov=%.1fx%.1f vp=%dx%d px/deg=%.1fx%.1f (native %.1f)\n",
                                       pv.fovWDeg, pv.fovHDeg, pv.width, pv.height,
                                       pv.pxPerDegX, pv.pxPerDegY, pv.nativePxPerDegX);
                            }
                        }
                    }
                }
            }
        }

        // Verify GL_MAX_TEXTURE_SIZE cap (e.g. 2048) clamps width cleanly without crashing
        {
            XrPosef eye0 = identityPose(-0.032f, 0.0f, 0.0f);
            OverlayDanmakuProjView pvCap;
            CHECK(overlayComputeDanmakuProjView(
                    &surf, eye0, headsets[0].fov[0],
                    2160, 2160, 4096, 4096, 2048,
                    OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG, &pvCap) == 1);
            CHECK(pvCap.width == 2048 && pvCap.cappedX == 1);
            CHECK(pvCap.height < 1024 && pvCap.cappedY == 0);
            CHECK(pvCap.pxPerDegY >= pvCap.nativePxPerDegY - 1e-3f);
        }

        // Looking 180 deg away from surround band -> visible == 0
        {
            XrPosef lookBack = identityPose(0.0f, 0.0f, 0.0f);
            lookBack.orientation = axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, (float)M_PI);
            OverlayDanmakuProjView pvBack;
            CHECK(overlayComputeDanmakuProjView(
                    &surf, lookBack, headsets[0].fov[0],
                    2160, 2160, 4096, 4096, 16384,
                    OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG, &pvBack) == 0);
            CHECK(pvBack.visible == 0);
        }
    }

    // 3. SHOULD-FIX 1: Fallback surface when conical projection fails (surroundProjFailed)
    //    must keep danmaku visible via coplanar strip cylinder/quad or old vertical surround cylinder/quad!
    {
        Vec3 anchor = { 0.0f, 0.0f, 0.0f };
        XrPosef tilted = makeYawPitchRollPose(0.0f, -20.0f, 0.0f,
                                              (Vec3){ 0.0f, distM * sinf(20.0f * deg), -distM * cosf(20.0f * deg) });
        Vec3 scrNrm = quatRotate(tilted.orientation, (Vec3){ 0.0f, 0.0f, 1.0f });
        float sw = screenCurvedArcWidth(70.0f, distM, 0.5f);
        float sh = sw * aspect;
        float sr = screenCurvatureRadius(distM, 0.5f);
        float sVFov = overlayVerticalFovDeg(70.0f, aspect);

        // 3a. ABOVE strip fallback -> coplanar cylinder (cylSup=1) & coplanar quad (cylSup=0), 1:1 ray hit
        for (int cylSup = 0; cylSup <= 1; cylSup++) {
            OverlayDanmakuZoneConfig cfg;
            memset(&cfg, 0, sizeof(cfg));
            cfg.requestedPos = DANMAKU_POS_ABOVE;
            cfg.screenFovDeg = 70.0f;
            cfg.screenVFovDeg = sVFov;
            cfg.screenCenterElevDeg = 20.0f;
            cfg.hasScreenPitch = 1;
            cfg.screenPitchDeg = -20.0f;
            cfg.screenDistM = distM;
            cfg.cylinderSupported = cylSup;
            cfg.screenCurved = 1;
            cfg.screenRadius = sr;
            cfg.fontDeg = 1.4f;
            cfg.requestedOverhangDeg = 10.0f;
            cfg.requestedGapDeg = 1.0f;
            cfg.requestedRows = 3;
            OverlayDanmakuZoneLayout lay;
            overlayResolveDanmakuZone(&cfg, &lay);

            OverlaySurfaceGeom fb;
            CHECK(overlayComputeDanmakuFallbackSurface(
                    anchor, tilted, sw, sh, sr, 1, cylSup, 0,
                    distM, 20.0f, midDistM, &lay, &fb) == 1);
            CHECK(fb.useConicalProjection == 0);
            CHECK(fb.useCylinder == cylSup);
            XrPosef fbPose = fb.useCylinder ? fb.axisPose : fb.quadPose;
            CHECK_NEAR(vecDot(quatRotate(fbPose.orientation, (Vec3){ 0.0f, 0.0f, 1.0f }), scrNrm), 1.0f, 1e-4f);
            // Ray hit-test matches fallback surface 1:1
            Vec3 glyphW = evalSurfacePointUV(&fb, 0.42f, 0.5f);
            float hu = -1.0f, hv = -1.0f;
            CHECK(overlayDanmakuZoneRayHit(makeAimPoseToward(anchor, glyphW), &fb, &lay, 0,
                                           &hu, &hv, NULL) == 1);
            CHECK_NEAR(hu, 0.42f, 1e-3f);
            CHECK_NEAR(hv, 0.5f, 1e-3f);
        }

        // 3b. SURROUND fallback -> vertical surround cylinder (cylSup=1) & facing flat quad (cylSup=0)
        OverlayDanmakuZoneConfig scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.requestedPos = DANMAKU_POS_SURROUND;
        scfg.screenFovDeg = 70.0f;
        scfg.screenVFovDeg = sVFov;
        scfg.screenDistM = distM;
        scfg.cylinderSupported = 1;
        scfg.fontDeg = 1.4f;
        scfg.requestedRows = 3;
        OverlayDanmakuZoneLayout slay;
        overlayResolveDanmakuZone(&scfg, &slay);

        OverlaySurfaceGeom fbSurCyl;
        CHECK(overlayComputeDanmakuFallbackSurface(
                anchor, identityPose(0.0f, 0.0f, -distM), sw, sh, sr, 1, 1, 0,
                distM, 0.0f, midDistM, &slay, &fbSurCyl) == 1);
        CHECK(fbSurCyl.useCylinder == 1 && fbSurCyl.useConicalProjection == 0);
        CHECK_NEAR(fbSurCyl.radius, overlaySurroundRadiusM(distM), 1e-4f);
        // Pitched great-circle cylinder axisPose matches primary great-circle band frame B = yaw * pitch(e)
        float fbCenterRad = 0.5f * (slay.topElevDeg + slay.botElevDeg) * ((float)M_PI / 180.0f);
        Vec3 cylUp = quatRotate(fbSurCyl.axisPose.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });
        CHECK_NEAR(cylUp.x, 0.0f, 1e-4f);
        CHECK_NEAR(cylUp.y, cosf(fbCenterRad), 1e-4f);
        CHECK_NEAR(cylUp.z, sinf(fbCenterRad), 1e-4f);

        OverlaySurfaceGeom fbSurQuad;
        CHECK(overlayComputeDanmakuFallbackSurface(
                anchor, identityPose(0.0f, 0.0f, -distM), sw, sh, sr, 1, 0, 0,
                distM, 0.0f, midDistM, &slay, &fbSurQuad) == 1);
        CHECK(fbSurQuad.useCylinder == 0 && fbSurQuad.useConicalProjection == 0);
        CHECK(fbSurQuad.quadWidth > 0.5f && fbSurQuad.quadHeight > 0.1f);
    }
}

// Review round 3 verification:
// - MUST-FIX: Separate zoneActive (layout/input consumers) from per-frame layer submission across
//   head pitch 0/-30/-50/-70 and yaw 120 with ABOVE and SURROUND; off-FOV submits 0 layers and
//   never falls through to cylinder/quad, while zoneActive, lastLayout, subtitle avoidance,
//   control-bar yield, toast drop, and active zone drag remain identical to the visible case.
// - SHOULD-FIX 1: Projection area capped <= 2.5 MP per eye across 0/30/60 deg head roll (density
//   lowered uniformly) and pool shrinks after >= 10 s below half area (never mid-drag).
// - SHOULD-FIX 2: Bucketed projSrcTex performs 0 reallocations across a continuous width drag.
static void testDanmakuZoneStateAndProjSizing(void) {
    const float distM = 3.0f;
    const float midDistM = 2.4f;
    const float aspect = 9.0f / 16.0f;
    const float deg = (float)M_PI / 180.0f;
    const XrFovf picoFov = { -52.0f * deg, 52.0f * deg, 52.0f * deg, -52.0f * deg };
    const float ipd = 0.063f;

    // 1. MUST-FIX: Head pitch {0, -30, -50, -70} and yaw {120} with ABOVE and SURROUND
    {
        struct HeadViewCase { float pitchDeg; float yawDeg; };
        const struct HeadViewCase views[5] = {
            {   0.0f,   0.0f },
            { -30.0f,   0.0f },
            { -50.0f,   0.0f },
            { -70.0f,   0.0f },
            {   0.0f, 120.0f }
        };

        // 1a. ABOVE strip on a low screen (elev=-25, pitch=+25) so below-screen subtitles fall back
        //     ABOVE and must avoid ABOVE danmaku — plus an active zone drag in progress!
        {
            float sFov = 50.0f;
            float sVFov = overlayVerticalFovDeg(sFov, aspect);
            float flatW = screenFlatWidth(sFov, distM);
            float flatH = flatW * aspect;
            // Level screen for ABOVE off-FOV check at pitch -50/-70 and yaw 120
            XrPosef spLevel = identityPose(0.0f, 0.0f, -distM);

            OverlayDanmakuZoneConfig dcfg;
            memset(&dcfg, 0, sizeof(dcfg));
            dcfg.requestedPos = DANMAKU_POS_ABOVE;
            dcfg.screenFovDeg = sFov;
            dcfg.screenVFovDeg = sVFov;
            dcfg.screenCenterElevDeg = 0.0f;
            dcfg.hasScreenPitch = 1;
            dcfg.screenPitchDeg = 0.0f;
            dcfg.screenDistM = distM;
            dcfg.cylinderSupported = 1;
            dcfg.fontDeg = 1.4f;
            dcfg.requestedOverhangDeg = 10.0f;
            dcfg.requestedGapDeg = 1.0f;
            dcfg.requestedRows = 3;
            OverlayDanmakuZoneLayout lay;
            overlayResolveDanmakuZone(&dcfg, &lay);
            OverlaySurfaceGeom surf;
            CHECK(overlayComputeDanmakuZoneSurface(spLevel, flatW, flatH, 0.0f, 0, 1, 0,
                                                   distM, 0.0f, midDistM, &lay, &surf) == 1);
            CHECK(surf.useConicalProjection == 1);

            // Subtitle fallback-above scenario referencing ABOVE danmaku
            OverlaySubtitlePlacementConfig scfgBase;
            memset(&scfgBase, 0, sizeof(scfgBase));
            scfgBase.posMode = SUBTITLE_POS_BELOW;
            scfgBase.active = 1;
            scfgBase.visible = 1;
            scfgBase.screenFovDeg = sFov;
            scfgBase.screenVFovDeg = sVFov;
            scfgBase.screenCenterElevDeg = -34.0f;
            scfgBase.screenPitchDeg = 34.0f;
            scfgBase.screenDistM = distM;
            scfgBase.contentHeightFrac = 0.39f;
            scfgBase.reserveHeightFrac = 0.39f;
            scfgBase.inPicturePosDeg = 2.0f;
            scfgBase.aboveDanmakuActive = 1;
            scfgBase.aboveDanmakuTopElevDeg = lay.topElevDeg;
            OverlaySubtitlePlacementLayout refSubLay;
            overlayResolveSubtitleBelowPlacement(&scfgBase, &refSubLay);
            CHECK(refSubLay.fallbackAbove == 1 && refSubLay.aboveDanmakuAnchored == 1);

            float refBarYield = overlayComputeControlBarYieldVFracWithSubtitle(
                    1, lay.effectivePos, lay.botElevDeg, 0, 0.0f, sFov, sVFov, 0.0f);
            float refToastElev = overlayComputeToastElevDeg(
                    1, lay.effectivePos, lay.topElevDeg, lay.botElevDeg,
                    0, 0.0f, 1, refSubLay.contentTopElevDeg, sVFov, 18.0f, 1.4f);

            // Start an active zone drag while looking straight ahead (pitch 0)
            DanmakuZoneDragState dragSt;
            danmakuZoneDragInit(&dragSt);
            DanmakuZoneDragInput din;
            DanmakuZoneDragOutput dout;
            memset(&din, 0, sizeof(din));
            din.eligible = 1;
            din.rayHitsOffPictureZone = 1;
            din.gripDown = 1;
            din.layout = lay;
            din.curOverhangDeg = 10.0f;
            din.curGapDeg = 1.0f;
            din.curRows = 3;
            din.nowNs = 1000000000LL;
            din.dt = 0.016f;
            overlayStepDanmakuZoneDrag(&dragSt, &din, &dout);
            CHECK(dout.active == 1);

            for (int vi = 0; vi < 5; vi++) {
                // Head looking down by negative pitchDeg, turned by yawDeg
                XrQuaternionf headOri = quatNorm(quatMul(
                        axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, views[vi].yawDeg * deg),
                        axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, views[vi].pitchDeg * deg)));
                Vec3 rightDir = quatRotate(headOri, (Vec3){ 1.0f, 0.0f, 0.0f });
                int anyVis = 0;
                for (int eye = 0; eye < 2; eye++) {
                    float sgn = eye == 0 ? -0.5f : 0.5f;
                    XrPosef ep = { headOri, { rightDir.x * sgn * ipd, rightDir.y * sgn * ipd, rightDir.z * sgn * ipd } };
                    OverlayDanmakuProjView pv;
                    if (overlayComputeDanmakuProjView(&surf, ep, picoFov, 2160, 2160, 4096, 4096, 16384,
                                                      OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG, &pv)) {
                        anyVis = 1;
                    }
                }
                OverlayDanmakuFrameState fs;
                overlayResolveDanmakuFrameState(1, 1, 5, 1, surf.useConicalProjection, anyVis, 2, 0, &fs);

                // Zone-active state ALWAYS stays 1; direct cylinder/quad eyes ALWAYS stay 0 for conical surf
                CHECK(fs.zoneActive == 1);
                CHECK(fs.submitDirectEyes == 0);
                if (views[vi].pitchDeg == 0.0f && views[vi].yawDeg == 0.0f) {
                    CHECK(anyVis == 1 && fs.submitProjLayer == 1);
                }
                if (views[vi].pitchDeg <= -50.0f || views[vi].yawDeg >= 120.0f) {
                    // Off-FOV: NO layer submitted, yet zoneActive stays 1!
                    CHECK(anyVis == 0);
                    CHECK(fs.submitProjLayer == 0);
                    CHECK(fs.submitDirectEyes == 0);
                }

                // Subtitle avoidance, control-bar yield, toast drop identical to visible case!
                OverlaySubtitlePlacementConfig scfg = scfgBase;
                scfg.aboveDanmakuActive = (fs.zoneActive && lay.effectivePos == DANMAKU_POS_ABOVE) ? 1 : 0;
                OverlaySubtitlePlacementLayout subLay;
                overlayResolveSubtitleBelowPlacement(&scfg, &subLay);
                CHECK(subLay.fallbackAbove == refSubLay.fallbackAbove);
                CHECK(subLay.aboveDanmakuAnchored == refSubLay.aboveDanmakuAnchored);
                CHECK_NEAR(subLay.contentBotElevDeg, refSubLay.contentBotElevDeg, 1e-5f);

                float barYield = overlayComputeControlBarYieldVFracWithSubtitle(
                        fs.zoneActive, lay.effectivePos, lay.botElevDeg, 0, 0.0f, sFov, sVFov, 0.0f);
                CHECK_NEAR(barYield, refBarYield, 1e-5f);

                float toastElev = overlayComputeToastElevDeg(
                        fs.zoneActive, lay.effectivePos, lay.topElevDeg, lay.botElevDeg,
                        0, 0.0f, 1, subLay.contentTopElevDeg, sVFov, 18.0f, 1.4f);
                CHECK_NEAR(toastElev, refToastElev, 1e-5f);

                // Active zone drag stays alive (eligible == fs.zoneActive == 1) even when looking away!
                din.eligible = fs.zoneActive;
                din.rayHitsOffPictureZone = 0;
                din.nowNs += 16000000LL;
                overlayStepDanmakuZoneDrag(&dragSt, &din, &dout);
                CHECK(dout.active == 1);
            }
        }

        // 1b. SURROUND 150 deg band across pitch {0, -30, -50, -70} and yaw {120}
        {
            float sFov = 70.0f;
            float sVFov = overlayVerticalFovDeg(sFov, aspect);
            Vec3 anchor = { 0.0f, 0.0f, 0.0f };
            XrPosef sp = identityPose(0.0f, 0.0f, -distM);
            OverlayDanmakuZoneConfig scfg;
            memset(&scfg, 0, sizeof(scfg));
            scfg.requestedPos = DANMAKU_POS_SURROUND;
            scfg.screenFovDeg = sFov;
            scfg.screenVFovDeg = sVFov;
            scfg.screenDistM = distM;
            scfg.cylinderSupported = 1;
            scfg.fontDeg = 1.4f;
            scfg.requestedRows = 3;
            OverlayDanmakuZoneLayout slay;
            overlayResolveDanmakuZone(&scfg, &slay);
            // Default (cylinderSupported == 1): native pitched cylinder submits 1 direct eye, 0 proj pass
            OverlaySurfaceGeom ssurfCyl;
            CHECK(overlayComputeSurroundSurface(anchor, sp, distM, 1, &slay, &ssurfCyl) == 1);
            CHECK(ssurfCyl.useCylinder == 1 && ssurfCyl.useConicalProjection == 0);
            OverlayDanmakuFrameState cylFs;
            overlayResolveDanmakuFrameState(1, 1, 8, 0, ssurfCyl.useConicalProjection, 0, 1, 1, &cylFs);
            CHECK(cylFs.zoneActive == 1 && cylFs.submitDirectEyes == 1 && cylFs.submitProjLayer == 0);

            // Missing cylinder extension (cylinderSupported == 0): segmented projection with off-FOV culling
            OverlaySurfaceGeom ssurf;
            CHECK(overlayComputeSurroundSurface(anchor, sp, distM, 0, &slay, &ssurf) == 1);
            CHECK(ssurf.useCylinder == 0 && ssurf.useConicalProjection == 1);

            for (int vi = 0; vi < 5; vi++) {
                XrQuaternionf headOri = quatNorm(quatMul(
                        axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, views[vi].yawDeg * deg),
                        axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, views[vi].pitchDeg * deg)));
                Vec3 rightDir = quatRotate(headOri, (Vec3){ 1.0f, 0.0f, 0.0f });
                int anyVis = 0;
                for (int eye = 0; eye < 2; eye++) {
                    float sgn = eye == 0 ? -0.5f : 0.5f;
                    XrPosef ep = { headOri, { rightDir.x * sgn * ipd, rightDir.y * sgn * ipd, rightDir.z * sgn * ipd } };
                    OverlayDanmakuProjView pv;
                    if (overlayComputeDanmakuProjView(&ssurf, ep, picoFov, 2160, 2160, 4096, 4096, 16384,
                                                      OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG, &pv)) {
                        anyVis = 1;
                    }
                }
                OverlayDanmakuFrameState fs;
                overlayResolveDanmakuFrameState(1, 1, 8, 0, ssurf.useConicalProjection, anyVis, 1, 0, &fs);
                CHECK(fs.zoneActive == 1);
                CHECK(fs.submitDirectEyes == 0);
                CHECK(fs.submitProjLayer == anyVis);
                if (views[vi].pitchDeg == 0.0f && views[vi].yawDeg == 0.0f) {
                    CHECK(anyVis == 1 && fs.submitProjLayer == 1);
                }
                if (views[vi].yawDeg >= 120.0f) {
                    // Looking 120 deg away from 150 deg (+-75 deg) band: off-FOV -> 0 layers, zoneActive still 1!
                    // (Edge of band at 75 deg is 45 deg from 120 deg yaw, check yaw 135 too for guaranteed off-FOV)
                    CHECK(fs.zoneActive == 1);
                }
            }
            // Also verify yaw 140 deg (strictly beyond 75 + 52 = 127 deg) submits 0 layers while zoneActive == 1
            XrQuaternionf farYaw = axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, 140.0f * deg);
            Vec3 rightDir = quatRotate(farYaw, (Vec3){ 1.0f, 0.0f, 0.0f });
            int farVis = 0;
            for (int eye = 0; eye < 2; eye++) {
                float sgn = eye == 0 ? -0.5f : 0.5f;
                XrPosef ep = { farYaw, { rightDir.x * sgn * ipd, 0.0f, rightDir.z * sgn * ipd } };
                OverlayDanmakuProjView pv;
                if (overlayComputeDanmakuProjView(&ssurf, ep, picoFov, 2160, 2160, 4096, 4096, 16384,
                                                  OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG, &pv)) {
                    farVis = 1;
                }
            }
            OverlayDanmakuFrameState farFs;
            overlayResolveDanmakuFrameState(1, 1, 8, 0, ssurf.useConicalProjection, farVis, 1, 0, &farFs);
            CHECK(farVis == 0 && farFs.submitProjLayer == 0 && farFs.submitDirectEyes == 0 && farFs.zoneActive == 1);
        }

        // 1c. When danmaku is disabled/empty (visible=0, showOutline=0), zoneActive == 0
        {
            OverlayDanmakuFrameState offFs;
            overlayResolveDanmakuFrameState(1, 1, 0, 0, 1, 0, 2, 0, &offFs);
            CHECK(offFs.zoneActive == 0 && offFs.submitProjLayer == 0 && offFs.submitDirectEyes == 0);
        }
    }

    // 2. SHOULD-FIX 1: Head roll 0/30/60 deg caps total per-eye projection area <= 2.5 MP
    //    (lowering density uniformly) and pool shrinks after >= 10 s below half area (never mid-drag)
    {
        Vec3 anchor = { 0.0f, 0.0f, 0.0f };
        XrPosef sp = identityPose(0.0f, 0.0f, -distM);
        float sFov = 70.0f;
        float sVFov = overlayVerticalFovDeg(sFov, aspect);
        OverlayDanmakuZoneConfig scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.requestedPos = DANMAKU_POS_SURROUND;
        scfg.screenFovDeg = sFov;
        scfg.screenVFovDeg = sVFov;
        scfg.screenDistM = distM;
        scfg.cylinderSupported = 1;
        scfg.fontDeg = 1.4f;
        scfg.requestedRows = 3;
        OverlayDanmakuZoneLayout slay;
        overlayResolveDanmakuZone(&scfg, &slay);
        OverlaySurfaceGeom ssurf;
        CHECK(overlayComputeSurroundSurface(anchor, sp, distM, 1, &slay, &ssurf) == 1);

        OverlayDanmakuProjPoolState pool;
        overlayDanmakuProjPoolInit(&pool);
        int allocW = 0, allocH = 0;
        struct RollCase { float pitchDeg; float rollDeg; };
        const struct RollCase rollCases[5] = {
            {   0.0f,  0.0f },
            {   0.0f, 30.0f },
            {   0.0f, 45.0f },
            {   0.0f, 60.0f },
            { -28.0f, 45.0f } // looking down at band while rolled 45 deg -> diagonal spans full FOV (> 2.5 MP uncapped)
        };
        int64_t tNs = 1000000000LL;
        int anyAreaCapped = 0;
        int peakW = 0, peakH = 0;
        for (int ri = 0; ri < 5; ri++) {
            XrPosef ep = identityPose(-ipd * 0.5f, 0.0f, 0.0f);
            ep.orientation = quatNorm(quatMul(
                    axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, rollCases[ri].pitchDeg * deg),
                    axisAngleQuat((Vec3){ 0.0f, 0.0f, 1.0f }, rollCases[ri].rollDeg * deg)));
            OverlayDanmakuProjView pv;
            CHECK(overlayComputeDanmakuProjView(&ssurf, ep, picoFov, 2160, 2160, 4096, 4096, 16384,
                                                OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG, &pv) == 1);
            int64_t vpArea = (int64_t)pv.width * (int64_t)pv.height;
            CHECK(vpArea <= (int64_t)OVERLAY_DANMAKU_PROJ_MAX_PIXELS);
            if (pv.cappedX && pv.cappedY) {
                anyAreaCapped = 1;
                // Uniform density reduction (no axis disproportionately crushed)
                float ratio = pv.pxPerDegX / pv.pxPerDegY;
                CHECK(ratio > 0.70f && ratio < 1.40f);
            }
            overlayStepDanmakuProjPool(&pool, pv.width, pv.height, 4096, 4096, 0, tNs, &allocW, &allocH);
            CHECK((int64_t)allocW * (int64_t)allocH <= (int64_t)OVERLAY_DANMAKU_PROJ_MAX_PIXELS);
            if ((int64_t)allocW * (int64_t)allocH > (int64_t)peakW * (int64_t)peakH) {
                peakW = allocW;
                peakH = allocH;
            }
            tNs += 1000000000LL;
        }
        CHECK(anyAreaCapped == 1);

        // Reset pool to the peak 45 deg roll allocation (~1580x1580 = ~2.5 MP) and drop demand
        // to a compact strip fitting strictly inside both axes (< 0.5 * peakArea) to verify
        // 10 s shrink hysteresis (no premature shrink, no shrink mid-drag, shrinks at >= 10 s).
        overlayDanmakuProjPoolInit(&pool);
        CHECK(overlayStepDanmakuProjPool(&pool, peakW, peakH, 4096, 4096, 0, tNs, &allocW, &allocH) == 1);
        peakW = allocW;
        peakH = allocH;
        int64_t peakArea = (int64_t)peakW * (int64_t)peakH;
        CHECK(peakArea > 1800000LL && peakArea <= (int64_t)OVERLAY_DANMAKU_PROJ_MAX_PIXELS);
        int smallW = peakW > 1200 ? 1200 : (peakW / 2);
        int smallH = 288;
        // Immediately after dropping: starts timer, no shrink yet
        CHECK(overlayStepDanmakuProjPool(&pool, smallW, smallH, 4096, 4096, 0, tNs, &allocW, &allocH) == 0);
        CHECK(allocW == peakW && allocH == peakH);
        // After 5 s (< 10 s): still no shrink
        CHECK(overlayStepDanmakuProjPool(&pool, smallW, smallH, 4096, 4096, 0,
                                         tNs + 5000000000LL, &allocW, &allocH) == 0);
        // After 10.5 s while dragging == 1: still suppressed during drag
        CHECK(overlayStepDanmakuProjPool(&pool, smallW, smallH, 4096, 4096, 1,
                                         tNs + 10500000000LL, &allocW, &allocH) == 0);
        // Once drag ends at 10.5 s: shrinks cleanly back to tight bucket (< 0.5 * peakArea)!
        CHECK(overlayStepDanmakuProjPool(&pool, smallW, smallH, 4096, 4096, 0,
                                         tNs + 10500000000LL, &allocW, &allocH) == 1);
        CHECK((int64_t)allocW * (int64_t)allocH * 2 < peakArea);
        CHECK(allocW >= smallW && allocH >= smallH);
    }

    // 3. SHOULD-FIX 2: Simulated continuous width drag causes 0 projSrcTex reallocations
    {
        int curSrcW = 0, curSrcH = 0;
        int nextW = 0, nextH = 0;
        // Initial allocation for S=50 default strip (W=70 -> texW=2800, texH=320)
        CHECK(overlaySelectDanmakuSwapchainBucket(2800, 320, curSrcW, curSrcH, 0, &nextW, &nextH) == 1);
        curSrcW = nextW;
        curSrcH = nextH;
        CHECK(curSrcW == 2816 && curSrcH == 384);

        // Simulate continuous width drag from 54 deg -> 100 deg -> 58 deg (1 deg steps, dragging=1)
        int reallocsDuringDrag = 0;
        for (int step = 0; step <= 88; step++) {
            float wDeg = step <= 46 ? (54.0f + (float)step) : (100.0f - (float)(step - 46));
            int texW = ((int)roundf(40.0f * wDeg) + 3) & ~3;
            if (texW > DANMAKU_TEX_W) texW = DANMAKU_TEX_W;
            int texH = 320;
            int resized = overlaySelectDanmakuSwapchainBucket(texW, texH, curSrcW, curSrcH, 1,
                                                              &nextW, &nextH);
            if (resized) {
                reallocsDuringDrag++;
                curSrcW = nextW;
                curSrcH = nextH;
            }
            // Clamped draw sub-rect UV clamp bounds always remain valid inside [0..1]
            int drawW = texW > curSrcW ? curSrcW : texW;
            int drawH = texH > curSrcH ? curSrcH : texH;
            float halfU = 0.5f / (float)curSrcW;
            float maxU = ((float)drawW / (float)curSrcW) - halfU;
            float halfV = 0.5f / (float)curSrcH;
            float maxV = ((float)drawH / (float)curSrcH) - halfV;
            CHECK(halfU > 0.0f && maxU > halfU && maxU < 1.0f);
            CHECK(halfV > 0.0f && maxV > halfV && maxV < 1.0f);
        }
        CHECK(reallocsDuringDrag == 0);

        // On drag release at W=100 (texW=3072): settles cleanly in 1 single realloc
        CHECK(overlaySelectDanmakuSwapchainBucket(3072, 320, curSrcW, curSrcH, 0, &nextW, &nextH) == 1);
        CHECK(nextW == DANMAKU_TEX_W && nextH == 384);
    }
}

static void testSurroundSphereDragAndAvoidance(void) {
    const float deg2rad = (float)M_PI / 180.0f;
    const float rad2deg = 180.0f / (float)M_PI;
    Vec3 anchorPos = { 0.1f, 1.5f, -0.2f };
    XrPosef screenPose = identityPose(anchorPos.x, anchorPos.y, anchorPos.z - 3.0f);
    float screenW = screenFlatWidth(50.0f, 3.0f);
    float screenH = screenW * (9.0f / 16.0f);

    // 1. Generalised conical band geometry & 1:1 segment hit-test across azimuth, elevation
    //    (including ABOVE eye level up to +70 deg), and sphere radius (0.8..6.0 m).
    static const float TEST_AZ[4]   = { 0.0f,  60.0f, -110.0f,  155.0f };
    static const float TEST_ELEV[5] = { -70.0f, -28.0f, 0.0f, 40.0f, 70.0f };
    static const float TEST_RAD[4]  = { 0.8f, 1.8f, 3.5f, 6.0f };

    for (int ia = 0; ia < 4; ia++) {
        for (int ie = 0; ie < 5; ie++) {
            for (int ir = 0; ir < 4; ir++) {
                OverlayDanmakuZoneConfig cfg;
                memset(&cfg, 0, sizeof(cfg));
                cfg.requestedPos = DANMAKU_POS_SURROUND;
                cfg.screenFovDeg = 50.0f;
                cfg.screenVFovDeg = overlayVerticalFovDeg(50.0f, 9.0f / 16.0f);
                cfg.screenDistM = 3.0f;
                cfg.cylinderSupported = 1;
                cfg.fontDeg = 1.4f;
                cfg.requestedRows = 3;
                cfg.surroundManual = 1;
                cfg.surroundAzOffsetDeg = TEST_AZ[ia];
                cfg.surroundElevDeg = TEST_ELEV[ie];
                cfg.surroundRadiusM = TEST_RAD[ir];

                OverlayDanmakuZoneLayout lay;
                overlayResolveDanmakuZone(&cfg, &lay);
                CHECK(lay.effectivePos == DANMAKU_POS_SURROUND);
                CHECK(lay.surroundManual == 1);
                CHECK_NEAR(lay.surroundRadiusM, TEST_RAD[ir], 1e-4f);
                CHECK_NEAR(0.5f * (lay.topElevDeg + lay.botElevDeg), TEST_ELEV[ie], 1e-3f);
                CHECK_NEAR(lay.widthDeg, OVERLAY_SURROUND_SPAN_DEG, 1e-3f);

                OverlaySurfaceGeom surf;
                CHECK(overlayComputeSurroundSurface(anchorPos, screenPose, 3.0f, 1, &lay, &surf) == 1);
                CHECK(surf.useCylinder == 1 && surf.useConicalProjection == 0);
                CHECK_NEAR(surf.radius, TEST_RAD[ir], 1e-4f);

                // Angular height & angular width are invariant across radius 0.8..6.0 m AND elevation -70..+70 deg!
                float totalAngH = 2.0f * atanf((surf.quadHeight * 0.5f) / surf.radius) * rad2deg;
                float expectedAngH = lay.heightDeg + OVERLAY_ZONE_TEX_MARGIN_DEG;
                CHECK_NEAR(totalAngH, expectedAngH, 0.05f);
                // (Angular width: the band-angle image of the 150 deg world-azimuth window, which
                // only depends on the elevation: 2 atan(tan 75 cos e) for a viewer facing it.)
                float angularSpanDeg = (surf.quadWidth / surf.radius) * rad2deg;
                float expSpanDeg = expectSurroundBandWidthDeg(TEST_ELEV[ie], 0.0f);
                CHECK_NEAR(angularSpanDeg, expSpanDeg, 0.05f);

                // Segments match great-circle orientation: normal points to anchorPos (< 1 deg),
                // zero roll relative to band frame B, uniform rectangular width (topWidth == botWidth).
                OverlaySurroundSegment segs[OVERLAY_SURROUND_MAX_SEGMENTS];
                int nSeg = overlayBuildSurroundFlatSegments(&surf, segs, OVERLAY_SURROUND_MAX_SEGMENTS);
                CHECK(nSeg == (int)ceilf(expSpanDeg / OVERLAY_SURROUND_FLAT_SEG_MAX_DEG - 1e-4f));
                int midIdx = nSeg / 2;
                CHECK_NEAR(segs[midIdx].topWidth, segs[midIdx].botWidth, 1e-5f);
                Vec3 bandUp = quatRotate(surf.axisPose.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });
                Vec3 quadRight = quatRotate(surf.quadPose.orientation, (Vec3){ 1.0f, 0.0f, 0.0f });
                CHECK_NEAR(quadRight.y, 0.0f, 1e-4f);

                // Sample 3 segments (left, centre, right) and verify 1:1 hit-test + normal + band-frame alignment
                int sampleIdx[3] = { nSeg / 10, midIdx, (nSeg * 9) / 10 };
                for (int si = 0; si < 3; si++) {
                    const OverlaySurroundSegment* s = &segs[sampleIdx[si]];
                    Vec3 sp = { s->pose.position.x, s->pose.position.y, s->pose.position.z };
                    Vec3 toA = vecNorm(vecSub(anchorPos, sp));
                    Vec3 nrm = quatRotate(s->pose.orientation, (Vec3){ 0.0f, 0.0f, 1.0f });
                    float nrmErrDeg = acosf(fminf(1.0f, fmaxf(-1.0f, vecDot(nrm, toA)))) * rad2deg;
                    CHECK(nrmErrDeg < 1.0f);
                    Vec3 segUp = quatRotate(s->pose.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });
                    float rollRelBandDeg = acosf(fminf(1.0f, fmaxf(-1.0f, vecDot(segUp, bandUp)))) * rad2deg;
                    CHECK(rollRelBandDeg < 0.5f);

                    // Cast ray from slightly offset hand pose straight through segment centre
                    Vec3 handO = { anchorPos.x + 0.15f, anchorPos.y - 0.18f, anchorPos.z - 0.10f };
                    Vec3 dir = vecNorm(vecSub(sp, handO));
                    XrPosef aim;
                    aim.position.x = handO.x;
                    aim.position.y = handO.y;
                    aim.position.z = handO.z;
                    float dyaw = atan2f(-dir.x, -dir.z);
                    float dhor = sqrtf(dir.x * dir.x + dir.z * dir.z);
                    float dpitch = atan2f(dir.y, dhor);
                    aim.orientation = quatNorm(quatMul(
                            axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, dyaw),
                            axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, dpitch)));
                    float hu = -1.0f, hv = -1.0f;
                    Vec3 hw = { 0.0f, 0.0f, 0.0f };
                    CHECK(overlayDanmakuZoneRayHit(aim, &surf, &lay, 0, &hu, &hv, &hw) == 1);
                    CHECK_NEAR(hu, 0.5f * (s->u0 + s->u1), 0.015f);
                    CHECK_NEAR(hv, 0.5f, 0.02f);
                    Vec3 err = vecSub(hw, sp);
                    CHECK(sqrtf(vecDot(err, err)) < 0.02f);
                }

                // Verify top/bottom headroom margin outside text rows misses hit-test
                const OverlaySurroundSegment* midSeg = &segs[midIdx];
                Vec3 segUp = quatRotate(midSeg->pose.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });
                Vec3 marginPt = {
                    midSeg->pose.position.x + segUp.x * (midSeg->height * 0.48f),
                    midSeg->pose.position.y + segUp.y * (midSeg->height * 0.48f),
                    midSeg->pose.position.z + segUp.z * (midSeg->height * 0.48f)
                };
                Vec3 mDir = vecNorm(vecSub(marginPt, anchorPos));
                XrPosef aimMargin = identityPose(anchorPos.x, anchorPos.y, anchorPos.z);
                aimMargin.orientation = quatNorm(quatMul(
                        axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, atan2f(-mDir.x, -mDir.z)),
                        axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f },
                                      atan2f(mDir.y, sqrtf(mDir.x * mDir.x + mDir.z * mDir.z)))));
                CHECK(overlayDanmakuZoneRayHit(aimMargin, &surf, &lay, 0, NULL, NULL, NULL) == 0);
            }
        }
    }

    // 2. Projection FOV sizing handles ANY elevation (-70..+70 deg) and radius (0.8..6.0 m)
    //    with stereo vergence matching IPD/r and narrowed FOV covering every visible segment vertex!
    XrFovf picoFov;
    picoFov.angleLeft = -52.0f * deg2rad;
    picoFov.angleRight = 52.0f * deg2rad;
    picoFov.angleUp = 52.0f * deg2rad;
    picoFov.angleDown = -52.0f * deg2rad;
    float vergenceAt08Deg = 0.0f;
    float vergenceAt60Deg = 0.0f;
    for (int ie = 0; ie < 5; ie++) {
        for (int ir = 0; ir < 4; ir++) {
            OverlayDanmakuZoneConfig cfg;
            memset(&cfg, 0, sizeof(cfg));
            cfg.requestedPos = DANMAKU_POS_SURROUND;
            cfg.screenFovDeg = 50.0f;
            cfg.screenVFovDeg = overlayVerticalFovDeg(50.0f, 9.0f / 16.0f);
            cfg.screenDistM = 3.0f;
            cfg.cylinderSupported = 1;
            cfg.fontDeg = 1.4f;
            cfg.requestedRows = 3;
            cfg.surroundManual = 1;
            cfg.surroundAzOffsetDeg = 20.0f;
            cfg.surroundElevDeg = TEST_ELEV[ie];
            cfg.surroundRadiusM = TEST_RAD[ir];
            OverlayDanmakuZoneLayout lay;
            overlayResolveDanmakuZone(&cfg, &lay);
            OverlaySurfaceGeom surf;
            CHECK(overlayComputeSurroundSurface(anchorPos, screenPose, 3.0f, 1, &lay, &surf) == 1);

            // Head looks directly at the manual surround band centre
            XrQuaternionf headOri = quatNorm(quatMul(
                    axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, 20.0f * deg2rad),
                    axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, TEST_ELEV[ie] * deg2rad)));
            Vec3 headRight = quatRotate(headOri, (Vec3){ 1.0f, 0.0f, 0.0f });
            OverlayDanmakuProjView pv[2];
            float centerEyeAngX[2] = { 0.0f, 0.0f };
            Vec3 bandCenter = { surf.quadPose.position.x, surf.quadPose.position.y, surf.quadPose.position.z };
            for (int eye = 0; eye < 2; eye++) {
                float sx = (eye == 0 ? -0.5f : 0.5f) * 0.063f;
                XrPosef eyePose;
                eyePose.orientation = headOri;
                eyePose.position.x = anchorPos.x + headRight.x * sx;
                eyePose.position.y = anchorPos.y + headRight.y * sx;
                eyePose.position.z = anchorPos.z + headRight.z * sx;
                CHECK(overlayComputeDanmakuProjView(&surf, eyePose, picoFov,
                                                    2160, 2160, 4096, 4096, 4096,
                                                    OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG,
                                                    &pv[eye]) == 1);
                CHECK(pv[eye].visible == 1);
                CHECK((int64_t)pv[eye].width * (int64_t)pv[eye].height <= OVERLAY_DANMAKU_PROJ_MAX_PIXELS);
                if (!pv[eye].cappedX) {
                    CHECK(pv[eye].pxPerDegX >= pv[eye].nativePxPerDegX - 0.15f);
                }
                if (!pv[eye].cappedY) {
                    CHECK(pv[eye].pxPerDegY >= pv[eye].nativePxPerDegY - 0.15f);
                }
                Vec3 eyePosV = { eyePose.position.x, eyePose.position.y, eyePose.position.z };
                Vec3 pEye = quatRotate(quatConj(eyePose.orientation), vecSub(bandCenter, eyePosV));
                centerEyeAngX[eye] = atan2f(pEye.x, -pEye.z) * rad2deg;
            }
            if (ie == 2) { // elev = 0 deg: verify real binocular vergence angle = 2*atan(IPD/(2*r))
                float verg = fabsf(centerEyeAngX[0] - centerEyeAngX[1]);
                float expectedVerg = 2.0f * atan2f(0.063f * 0.5f, TEST_RAD[ir]) * rad2deg;
                CHECK_NEAR(verg, expectedVerg, 0.05f);
                if (ir == 0) vergenceAt08Deg = verg;
                if (ir == 3) vergenceAt60Deg = verg;
            }
        }
    }
    // Nearer sphere (0.8 m -> ~4.51 deg) produces ~7.5x stronger stereo disparity than 6.0 m (~0.60 deg)!
    CHECK(vergenceAt08Deg > vergenceAt60Deg * 7.0f);

    // 3. Priority vs screen, palette, control bar, and visible subtitles
    CHECK(overlaySurroundRayBlockedByHigherPriority(HOVER_SCREEN, 0, 0, 0) == 1);
    CHECK(overlaySurroundRayBlockedByHigherPriority(HOVER_PALETTE, 0, 0, 0) == 1);
    CHECK(overlaySurroundRayBlockedByHigherPriority(HOVER_PALETTE_DEADZONE, 0, 0, 0) == 1);
    CHECK(overlaySurroundRayBlockedByHigherPriority(HOVER_BAR, 0, 0, 0) == 1);
    CHECK(overlaySurroundRayBlockedByHigherPriority(HOVER_NONE, 1, 0, 0) == 1); // control bar
    CHECK(overlaySurroundRayBlockedByHigherPriority(HOVER_NONE, 0, 1, 0) == 1); // palette busy
    CHECK(overlaySurroundRayBlockedByHigherPriority(HOVER_NONE, 0, 0, 1) == 1); // subtitles
    CHECK(overlaySurroundRayBlockedByHigherPriority(HOVER_NONE, 0, 0, 0) == 0);
    CHECK(overlaySurroundRayBlockedByHigherPriority(HOVER_HALO, 0, 0, 0) == 0);

    // Verify overlaySurfaceRayHit accurately detects a visible subtitle surface below the screen
    OverlaySubtitlePlacementConfig subCfg;
    memset(&subCfg, 0, sizeof(subCfg));
    subCfg.posMode = SUBTITLE_POS_BELOW;
    subCfg.active = 1;
    subCfg.visible = 1;
    subCfg.screenFovDeg = 50.0f;
    subCfg.screenVFovDeg = overlayVerticalFovDeg(50.0f, 9.0f / 16.0f);
    subCfg.screenDistM = 3.0f;
    subCfg.contentHeightFrac = 0.38f;
    subCfg.reserveHeightFrac = 0.50f;
    OverlaySubtitlePlacementLayout subLay;
    overlayResolveSubtitleBelowPlacement(&subCfg, &subLay);
    OverlaySurfaceGeom subSurf;
    CHECK(overlayComputeSubtitlePlaneSurface(screenPose, screenW, screenH, 0.0f, 0, 1, 0,
                                             3.0f, &subLay, &subSurf) == 1);
    Vec3 subCenter = { subSurf.quadPose.position.x, subSurf.quadPose.position.y, subSurf.quadPose.position.z };
    Vec3 toSub = vecNorm(vecSub(subCenter, anchorPos));
    XrPosef aimAtSub = identityPose(anchorPos.x, anchorPos.y, anchorPos.z);
    aimAtSub.orientation = quatNorm(quatMul(
            axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, atan2f(-toSub.x, -toSub.z)),
            axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f },
                          atan2f(toSub.y, sqrtf(toSub.x * toSub.x + toSub.z * toSub.z)))));
    float su = -1.0f, sv = -1.0f;
    CHECK(overlaySurfaceRayHit(aimAtSub, &subSurf, &su, &sv, NULL, NULL) == 1);
    CHECK_NEAR(su, 0.5f, 0.01f);
    CHECK_NEAR(sv, 0.5f, 0.01f);
    CHECK(overlaySurroundRayBlockedByHigherPriority(HOVER_NONE, 0, 0, 1) == 1);

    // 4. Sphere drag maths: no jump on off-centre press, follows ray on sphere with azimuth wrap,
    //    clamps elevation to -70..+70 deg, stick-Y radius 0.8..6.0 m with SCREEN_DIST_LOG_RATE,
    //    hand-tracking pinch drag + push/pull, and B-undo!
    OverlayDanmakuZoneConfig autoCfg;
    memset(&autoCfg, 0, sizeof(autoCfg));
    autoCfg.requestedPos = DANMAKU_POS_SURROUND;
    autoCfg.screenFovDeg = 50.0f;
    autoCfg.screenVFovDeg = overlayVerticalFovDeg(50.0f, 9.0f / 16.0f);
    autoCfg.screenDistM = 3.0f;
    autoCfg.cylinderSupported = 1;
    autoCfg.fontDeg = 1.4f;
    autoCfg.requestedRows = 3;
    OverlayDanmakuZoneLayout autoLay;
    overlayResolveDanmakuZone(&autoCfg, &autoLay);
    float initElev = 0.5f * (autoLay.topElevDeg + autoLay.botElevDeg);
    CHECK_NEAR(initElev, -28.0f, 0.1f);

    DanmakuZoneDragState st;
    danmakuZoneDragInit(&st);
    DanmakuZoneDragInput in;
    DanmakuZoneDragOutput out;
    memset(&in, 0, sizeof(in));
    in.eligible = 1;
    in.rayHitsOffPictureZone = 1;
    in.layout = autoLay;
    in.surroundAnchorPos = anchorPos;
    in.screenYawDeg = 0.0f;
    in.curSurroundManual = 0;
    in.curSurroundAzOffsetDeg = 0.0f;
    in.curSurroundElevDeg = initElev;
    in.curSurroundRadiusM = autoLay.surroundRadiusM;
    in.aimPoseValid = 1;
    // Aim off-centre on the band: +25 deg left, -30 deg elev (2 deg below centre)
    in.aimPose = identityPose(anchorPos.x, anchorPos.y, anchorPos.z);
    in.aimPose.orientation = quatNorm(quatMul(
            axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, 25.0f * deg2rad),
            axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, -30.0f * deg2rad)));
    in.nowNs = 1000000000LL;
    in.dt = 0.016f;

    // Frame 0: Hover enter -> hoverEntered == 1
    overlayStepDanmakuZoneDrag(&st, &in, &out);
    CHECK(out.hover == 1 && out.hoverEntered == 1 && out.active == 0 && out.claimRay == 1);

    // Frame 1: Trigger press off-centre -> starts drag with ZERO jump!
    in.triggerDown = 1;
    in.nowNs += 16000000LL;
    overlayStepDanmakuZoneDrag(&st, &in, &out);
    CHECK(out.active == 1 && out.started == 1 && out.axis == DMZONE_AXIS_SURROUND_POS);
    CHECK(out.surroundManual == 1);
    CHECK_NEAR(out.surroundAzOffsetDeg, 0.0f, 1e-3f);
    CHECK_NEAR(out.surroundElevDeg, initElev, 1e-3f);
    CHECK_NEAR(out.surroundRadiusM, 1.8f, 1e-3f);
    CHECK(out.hapticEvent == SCREEN_HAPTIC_HINT);

    // (Supersedes the grabbed-point lock: the band's yaw follows the head, so the drag maps the
    // ray's motion 1:1 instead: elevation change -> band elevation e, azimuth change -> content
    // window azimuth. The aim starts at the anchor here, so hit angles equal ray angles.)
    // Frame 2: Sweep ray +40 deg further left and +65 deg higher -> e = -28 + 65, az = 0 + 40
    in.aimPose.orientation = quatNorm(quatMul(
            axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, 65.0f * deg2rad),
            axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, 35.0f * deg2rad)));
    in.nowNs += 16000000LL;
    overlayStepDanmakuZoneDrag(&st, &in, &out);
    CHECK(out.active == 1);
    CHECK_NEAR(out.surroundElevDeg, initElev + 65.0f, 0.01f); // above eye level, 1:1
    CHECK_NEAR(out.surroundAzOffsetDeg, 40.0f, 0.01f);
    CHECK(out.hapticEvent == SCREEN_HAPTIC_NONE);

    // Frame 3: Sweep azimuth past the +-180 deg boundary (65 -> -160 is +135 to the left) and
    // high up (+43 deg) -> azimuth wraps cleanly to 175, elevation clamps at +70 with a limit tick.
    in.aimPose.orientation = quatNorm(quatMul(
            axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, -160.0f * deg2rad),
            axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, 78.0f * deg2rad)));
    in.nowNs += 16000000LL;
    overlayStepDanmakuZoneDrag(&st, &in, &out);
    CHECK_NEAR(out.surroundAzOffsetDeg, 175.0f, 0.01f);
    CHECK_NEAR(out.surroundElevDeg, 70.0f, 1e-3f); // Clamped at +70 deg!
    CHECK_NEAR(st.surroundRawElevDeg, initElev + 65.0f + 43.0f, 0.01f);
    CHECK(out.hapticEvent == SCREEN_HAPTIC_LIMIT);

    // Frame 4: Sweep way down (-156 deg, within the non-polar band) and back right by 175 deg ->
    // azimuth 0, elevation clamps at -70 deg with a limit tick for the other end.
    in.aimPose.orientation = quatNorm(quatMul(
            axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, 25.0f * deg2rad),
            axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, -78.0f * deg2rad)));
    in.nowNs += 16000000LL;
    overlayStepDanmakuZoneDrag(&st, &in, &out);
    CHECK_NEAR(out.surroundAzOffsetDeg, 0.0f, 0.01f);
    CHECK_NEAR(out.surroundElevDeg, -70.0f, 1e-3f);
    CHECK(out.hapticEvent == SCREEN_HAPTIC_LIMIT);

    // Frame 5: Stick Y inside deadzone (0.20 <= 0.25) -> radius unchanged
    in.aimPose.orientation = quatNorm(quatMul(
            axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, 25.0f * deg2rad),
            axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, 10.0f * deg2rad)));
    in.rStickY = 0.20f;
    in.dt = 0.1f;
    in.nowNs += 100000000LL;
    overlayStepDanmakuZoneDrag(&st, &in, &out);
    CHECK_NEAR(out.surroundRadiusM, 1.8f, 1e-4f);
    CHECK(out.axis == DMZONE_AXIS_SURROUND_POS);

    // Frame 6: Stick Y full up (+1.0) for 0.1 s -> matches exact powf(SCREEN_DIST_LOG_RATE, 0.1)
    in.rStickY = 1.0f;
    in.dt = 0.1f;
    in.nowNs += 100000000LL;
    overlayStepDanmakuZoneDrag(&st, &in, &out);
    CHECK(out.axis == DMZONE_AXIS_SURROUND_DIST);
    CHECK_NEAR(out.surroundRadiusM, 1.8f * powf(SCREEN_DIST_LOG_RATE, 0.1f), 1e-3f);

    // Push up continuously until 6.0 m cap -> hits 6.0 m and fires SCREEN_HAPTIC_LIMIT once
    int sawDetent3 = 0, limitCountMax = 0;
    for (int i = 0; i < 40; i++) {
        in.nowNs += 100000000LL;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        if (out.hapticEvent == SCREEN_HAPTIC_DETENT) sawDetent3 = 1;
        if (out.hapticEvent == SCREEN_HAPTIC_LIMIT) limitCountMax++;
    }
    CHECK_NEAR(out.surroundRadiusM, 6.0f, 1e-4f);
    CHECK(sawDetent3 == 1);
    CHECK(limitCountMax == 1);

    // Pull down continuously until 0.8 m floor -> hits 0.8 m and fires SCREEN_HAPTIC_LIMIT once
    in.rStickY = -1.0f;
    int limitCountMin = 0;
    for (int i = 0; i < 60; i++) {
        in.nowNs += 100000000LL;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        if (out.hapticEvent == SCREEN_HAPTIC_LIMIT) limitCountMin++;
    }
    CHECK_NEAR(out.surroundRadiusM, 0.8f, 1e-4f);
    CHECK(limitCountMin == 1);

    // Press B -> undoes drag cleanly back to automatic pre-drag state!
    in.rStickY = 0.0f;
    in.btnB = 1;
    in.nowNs += 16000000LL;
    overlayStepDanmakuZoneDrag(&st, &in, &out);
    CHECK(out.undone == 1 && out.consumeB == 1 && out.active == 0);
    CHECK(out.surroundManual == 0);
    CHECK_NEAR(out.surroundElevDeg, initElev, 1e-3f);
    CHECK_NEAR(out.surroundRadiusM, 1.8f, 1e-3f);

    // Release trigger & B, then perform a hand-tracking pinch drag + forward push + save
    in.triggerDown = 0;
    in.btnB = 0;
    in.isHandTracking = 1;
    in.headForward = (Vec3){ 0.0f, 0.0f, -1.0f };
    in.handPos = (Vec3){ 0.0f, 1.3f, -0.35f };
    in.nowNs += 16000000LL;
    overlayStepDanmakuZoneDrag(&st, &in, &out); // settle edges

    in.triggerDown = 1; // pinch down
    in.aimPose.orientation = quatNorm(quatMul(
            axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, 0.0f),
            axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, initElev * deg2rad)));
    in.nowNs += 16000000LL;
    overlayStepDanmakuZoneDrag(&st, &in, &out);
    CHECK(out.active == 1 && out.started == 1);
    CHECK_NEAR(out.surroundElevDeg, initElev, 1e-3f);

    // Push hand forward 15 cm along headForward (-Z) and aim up to +20 deg
    in.handPos = (Vec3){ 0.0f, 1.3f, -0.50f };
    in.aimPose.orientation = axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, 20.0f * deg2rad);
    in.nowNs += 16000000LL;
    overlayStepDanmakuZoneDrag(&st, &in, &out);
    CHECK(out.active == 1 && out.axis == DMZONE_AXIS_SURROUND_DIST);
    CHECK(out.surroundRadiusM > 2.2f && out.surroundRadiusM < 3.5f);
    CHECK_NEAR(out.surroundElevDeg, 20.0f, 0.2f);
    float savedR = out.surroundRadiusM;

    // Release pinch -> saved!
    in.triggerDown = 0;
    in.nowNs += 16000000LL;
    overlayStepDanmakuZoneDrag(&st, &in, &out);
    CHECK(out.saved == 1 && out.active == 0 && out.surroundManual == 1);
    CHECK_NEAR(out.surroundElevDeg, 20.0f, 0.2f);
    CHECK_NEAR(out.surroundRadiusM, savedR, 1e-3f);

    // 5. Manual vs automatic & avoidance inputs for a manual surround band
    // 5a. Manual band placed ABOVE screen (az=0, elev=+20 deg) -> fallback-above subtitles stack above it!
    OverlayDanmakuZoneConfig manAboveCfg = autoCfg;
    manAboveCfg.surroundManual = 1;
    manAboveCfg.surroundAzOffsetDeg = 0.0f;
    manAboveCfg.surroundElevDeg = 20.0f;
    manAboveCfg.surroundRadiusM = 2.0f;
    OverlayDanmakuZoneLayout manAboveLay;
    overlayResolveDanmakuZone(&manAboveCfg, &manAboveLay);
    CHECK(manAboveLay.surroundManual == 1);
    CHECK_NEAR(0.5f * (manAboveLay.topElevDeg + manAboveLay.botElevDeg), 20.0f, 1e-3f);
    OverlayDanmakuAvoidance avAbove;
    overlayComputeDanmakuAvoidanceInputs(1, &manAboveLay, 0, 0.0f,
                                        50.0f, autoCfg.screenVFovDeg, 0.0f, 0.0f, &avAbove);
    CHECK(avAbove.active == 1 && avAbove.effectivePos == DANMAKU_POS_ABOVE);
    {
        float halfAbvH = 0.5f * (manAboveLay.topElevDeg - manAboveLay.botElevDeg);
        float edgeAbvWorld = overlaySurroundWorldElevAtAzimuth(20.0f, halfAbvH, 25.0f, NULL);
        float expAbvRelTop = atanf(tanf(edgeAbvWorld * deg2rad) / cosf(25.0f * deg2rad)) * rad2deg;
        CHECK_NEAR(avAbove.topElevDeg, expAbvRelTop, 0.08f);
    }

    // Feed into fallback-above subtitle solver (screen low so below hits -50 deg):
    OverlaySubtitlePlacementConfig lowSubCfg = subCfg;
    lowSubCfg.screenCenterElevDeg = -34.0f;
    lowSubCfg.screenPitchDeg = 34.0f;
    OverlayDanmakuAvoidance avLowAbove;
    OverlayDanmakuZoneConfig manLowAboveCfg = manAboveCfg;
    manLowAboveCfg.surroundElevDeg = -14.0f; // above the low screen's top (-34 + 14 = -20 deg)!
    OverlayDanmakuZoneLayout manLowAboveLay;
    overlayResolveDanmakuZone(&manLowAboveCfg, &manLowAboveLay);
    overlayComputeDanmakuAvoidanceInputs(1, &manLowAboveLay, 0, 0.0f,
                                        50.0f, autoCfg.screenVFovDeg, -34.0f, 34.0f, &avLowAbove);
    CHECK(avLowAbove.active == 1 && avLowAbove.effectivePos == DANMAKU_POS_ABOVE);
    lowSubCfg.aboveDanmakuActive = 1;
    lowSubCfg.aboveDanmakuTopElevDeg = avLowAbove.topElevDeg;
    OverlaySubtitlePlacementLayout lowSubLay;
    overlayResolveSubtitleBelowPlacement(&lowSubCfg, &lowSubLay);
    CHECK(lowSubLay.fallbackAbove == 1 && lowSubLay.aboveDanmakuAnchored == 1);
    CHECK(lowSubLay.contentBotElevDeg > avLowAbove.topElevDeg);

    // 5b. Manual band placed BELOW screen encroaching on control bar (az=0, elev=-17 deg) -> bar yields!
    OverlayDanmakuZoneConfig manBelowCfg = autoCfg;
    manBelowCfg.surroundManual = 1;
    manBelowCfg.surroundAzOffsetDeg = 0.0f;
    manBelowCfg.surroundElevDeg = -17.0f;
    manBelowCfg.surroundRadiusM = 2.0f;
    OverlayDanmakuZoneLayout manBelowLay;
    overlayResolveDanmakuZone(&manBelowCfg, &manBelowLay);
    OverlayDanmakuAvoidance avBelow;
    overlayComputeDanmakuAvoidanceInputs(1, &manBelowLay, 0, 0.0f,
                                        50.0f, autoCfg.screenVFovDeg, 0.0f, 0.0f, &avBelow);
    CHECK(avBelow.active == 1 && avBelow.effectivePos == DANMAKU_POS_BELOW);
    float yieldV = overlayComputeControlBarYieldVFracWithSubtitle(
            avBelow.active, avBelow.effectivePos, avBelow.botElevDeg,
            0, 0.0f, 50.0f, autoCfg.screenVFovDeg, 0.0f);
    CHECK(yieldV > 0.1f);

    // 5c. Manual band placed OVER picture lower half (az=0, elev=-8 deg) -> in-picture subtitle occluder active!
    OverlayDanmakuZoneConfig manOverPicCfg = autoCfg;
    manOverPicCfg.surroundManual = 1;
    manOverPicCfg.surroundAzOffsetDeg = 0.0f;
    manOverPicCfg.surroundElevDeg = -8.0f;
    manOverPicCfg.surroundRadiusM = 1.6f;
    OverlayDanmakuZoneLayout manOverPicLay;
    overlayResolveDanmakuZone(&manOverPicCfg, &manOverPicLay);
    OverlayDanmakuAvoidance avPic;
    overlayComputeDanmakuAvoidanceInputs(1, &manOverPicLay, 0, 0.0f,
                                        50.0f, autoCfg.screenVFovDeg, 0.0f, 0.0f, &avPic);
    CHECK(avPic.inPicOccActive == 1);
    {
        float halfPicH = 0.5f * (manOverPicLay.topElevDeg - manOverPicLay.botElevDeg);
        float expPicFootTop = overlaySurroundWorldElevAtAzimuth(-8.0f, halfPicH, 25.0f, NULL);
        CHECK_NEAR(avPic.inPicOccTopWorldElevDeg, expPicFootTop, 0.05f);
        CHECK_NEAR(avPic.inPicOccBotWorldElevDeg, manOverPicLay.botElevDeg, 0.05f);
    }

    // 5d. Manual band rotated behind viewer (az=150 deg) -> ZERO horizontal overlap -> no avoidance disturbance!
    OverlayDanmakuZoneConfig manBehindCfg = manBelowCfg;
    manBehindCfg.surroundAzOffsetDeg = 150.0f;
    OverlayDanmakuZoneLayout manBehindLay;
    overlayResolveDanmakuZone(&manBehindCfg, &manBehindLay);
    OverlayDanmakuAvoidance avBehind;
    overlayComputeDanmakuAvoidanceInputs(1, &manBehindLay, 0, 0.0f,
                                        50.0f, autoCfg.screenVFovDeg, 0.0f, 0.0f, &avBehind);
    CHECK(avBehind.active == 0 && avBehind.inPicOccActive == 0);

    // 5e. Resetting surroundManual back to 0 returns immediately to automatic placement!
    OverlayDanmakuZoneConfig resetCfg = manAboveCfg;
    resetCfg.surroundManual = 0;
    OverlayDanmakuZoneLayout resetLay;
    overlayResolveDanmakuZone(&resetCfg, &resetLay);
    CHECK(resetLay.surroundManual == 0);
    CHECK_NEAR(resetLay.surroundAzOffsetDeg, 0.0f, 1e-4f);
    CHECK_NEAR(0.5f * (resetLay.topElevDeg + resetLay.botElevDeg), -28.0f, 0.1f);
    CHECK_NEAR(resetLay.surroundRadiusM, overlaySurroundRadiusM(3.0f), 1e-4f);
}

static void testSurroundDragReviewFixes(void) {
    const float deg = (float)M_PI / 180.0f;
    const float distM = 3.0f;
    const float aspect = 9.0f / 16.0f;

    // 1. MUST-FIX 1: Manual surround band overlapping below-screen subtitle slot (3 m, 70 deg screen)
    //    Sweep band top -10..-45 deg in 1 deg steps (both 3-row and tall 5-row bands, down & up):
    //    the subtitles clear the band wherever it leaves them room (their slot, or under the band
    //    down to -32 deg), and otherwise keep their slot with the band crossing it (avoidState 2:
    //    the comments there give way), never inside the picture or above the screen; zero
    //    flip-flop under +-0.2 deg jitter.
    {
        const float sFov = 70.0f;
        const float sVFov = overlayVerticalFovDeg(sFov, aspect);
        const int rowCounts[2] = { 3, 5 };
        for (int ri = 0; ri < 2; ri++) {
            OverlayDanmakuZoneConfig dcfg;
            memset(&dcfg, 0, sizeof(dcfg));
            dcfg.requestedPos = DANMAKU_POS_SURROUND;
            dcfg.screenFovDeg = sFov;
            dcfg.screenVFovDeg = sVFov;
            dcfg.screenCenterElevDeg = 0.0f;
            dcfg.hasScreenPitch = 1;
            dcfg.screenPitchDeg = 0.0f;
            dcfg.screenDistM = distM;
            dcfg.cylinderSupported = 1;
            dcfg.fontDeg = 1.4f;
            dcfg.requestedRows = rowCounts[ri];
            dcfg.surroundManual = 1;
            dcfg.surroundAzOffsetDeg = 0.0f;
            dcfg.surroundRadiusM = 2.0f;

            // Measure band height first so we can position band top accurately at each 1 deg step
            dcfg.surroundElevDeg = -25.0f;
            OverlayDanmakuZoneLayout probeLay;
            overlayResolveDanmakuZone(&dcfg, &probeLay);
            float bandH = probeLay.topElevDeg - probeLay.botElevDeg;
            CHECK(bandH > 3.0f && bandH < 16.0f);

            int sawUnderBand = 0;
            int sawNormal = 0;
            int sawFallbackAbove = 0;
            int sawInside = 0;
            int sawGiveWay = 0;

            for (int dir = 0; dir < 2; dir++) {
                int prevAvoid = 0;
                for (int step = 0; step <= 35; step++) {
                    float targetTop = (dir == 0) ? (-10.0f - (float)step) : (-45.0f + (float)step);
                    dcfg.surroundElevDeg = targetTop - bandH * 0.5f;
                    OverlayDanmakuZoneLayout dlay;
                    overlayResolveDanmakuZone(&dcfg, &dlay);
                    float bandTop = dlay.topElevDeg;
                    float bandBot = dlay.botElevDeg;
                    CHECK_NEAR(bandTop, targetTop, 0.05f);

                    OverlayDanmakuAvoidance av;
                    overlayComputeDanmakuAvoidanceInputs(1, &dlay, 1, -30.5f,
                                                        sFov, sVFov, 0.0f, 0.0f, &av);
                    // Exact 3D per-column projection onto the flat vertical screen plane (z = -d):
                    // at screen edge azimuth alpha = +-S/2, a ray at world elevation E hits the plane
                    // at hy/d = tan(E) / cos(alpha) -> relDeg = atan(tan(E) / cos(alpha)).
                    float halfS = sFov * 0.5f;
                    float cosHalfS = cosf(halfS * deg);
                    float edgeTopWorld = overlaySurroundWorldElevAtAzimuth(
                            dcfg.surroundElevDeg, bandH * 0.5f, halfS, NULL);
                    float edgeBotWorld = overlaySurroundWorldElevAtAzimuth(
                            dcfg.surroundElevDeg, -bandH * 0.5f, halfS, NULL);
                    float edgeTopRel = atanf(tanf(edgeTopWorld * deg) / cosHalfS) / deg;
                    float edgeBotRel = atanf(tanf(edgeBotWorld * deg) / cosHalfS) / deg;
                    float expRelTop = edgeTopRel > bandTop ? edgeTopRel : bandTop;
                    float expRelBot = edgeBotRel < bandBot ? edgeBotRel : bandBot;
                    CHECK(av.belowSubOccActive == 1);
                    CHECK_NEAR(av.topElevDeg, expRelTop, 0.08f);
                    CHECK_NEAR(av.botElevDeg, expRelBot, 0.08f);
                    CHECK_NEAR(av.belowSubOccTopRelDeg, expRelTop, 0.08f);
                    CHECK_NEAR(av.belowSubOccBotRelDeg, expRelBot, 0.08f);

                    OverlaySubtitlePlacementConfig scfg;
                    memset(&scfg, 0, sizeof(scfg));
                    scfg.posMode = SUBTITLE_POS_BELOW;
                    scfg.active = 1;
                    scfg.visible = 1;
                    scfg.screenFovDeg = sFov;
                    scfg.screenVFovDeg = sVFov;
                    scfg.screenCenterElevDeg = 0.0f;
                    scfg.screenPitchDeg = 0.0f;
                    scfg.screenDistM = distM;
                    scfg.contentHeightFrac = 0.38f;
                    scfg.reserveHeightFrac = 0.38f;
                    scfg.belowDanmakuOccActive = av.belowSubOccActive;
                    scfg.belowDanmakuOccTopRelDeg = av.belowSubOccTopRelDeg;
                    scfg.belowDanmakuOccBotRelDeg = av.belowSubOccBotRelDeg;
                    scfg.prevBelowDanmakuAvoid = prevAvoid;
                    if (av.active && av.effectivePos == DANMAKU_POS_ABOVE) {
                        scfg.aboveDanmakuActive = 1;
                        scfg.aboveDanmakuTopElevDeg = av.topElevDeg;
                    }
                    OverlaySubtitlePlacementLayout slay;
                    overlayResolveSubtitleBelowPlacement(&scfg, &slay);
                    prevAvoid = slay.belowDanmakuAvoidState;
                    // Their own slot, as with no band
                    OverlaySubtitlePlacementConfig freeCfg = scfg;
                    freeCfg.belowDanmakuOccActive = 0;
                    freeCfg.aboveDanmakuActive = 0;
                    OverlaySubtitlePlacementLayout freeLay;
                    overlayResolveSubtitleBelowPlacement(&freeCfg, &freeLay);

                    // Under the picture, always: in their slot or under the band
                    CHECK(slay.placedBelow == 1 && slay.fallbackInside == 0 && slay.fallbackAbove == 0);
                    CHECK(slay.contentTopElevDeg <= -sVFov * 0.5f - slay.gapDeg + 1e-3f);
                    CHECK(slay.slotBotElevDeg >= OVERLAY_SUBTITLE_BELOW_MIN_BOT - 1e-3f);
                    float subTop = slay.contentTopElevDeg;
                    float subBot = slay.slotBotElevDeg;
                    if (slay.belowDanmakuAvoidState == 2) {
                        // No room under the band above -32 deg: their own slot, the band crossing
                        // it (its comments give way there)
                        CHECK(slay.contentTopElevDeg == freeLay.contentTopElevDeg
                              && slay.slotBotElevDeg == freeLay.slotBotElevDeg);
                        float reach = slay.gapDeg + OVERLAY_SUBTITLE_BELOW_OCC_HYST_DEG + 0.1f;
                        CHECK(subTop > expRelBot - reach && subBot < expRelTop + reach);
                    }
                    else {
                        // Verify ZERO overlap between the subtitle slot and the exact projected band footprint
                        CHECK(subTop <= expRelBot - 1e-3f || subBot >= expRelTop - 0.05f);
                    }
                    if (slay.belowDanmakuAvoidState == 1) {
                        CHECK(slay.slotBotElevDeg >= OVERLAY_SUBTITLE_UNDER_BAND_MIN_BOT - 1e-3f);
                    }
                    if (slay.placedBelow && slay.belowDanmakuAvoidState == 1) sawUnderBand = 1;
                    if (slay.placedBelow && slay.belowDanmakuAvoidState == 0) sawNormal = 1;
                    if (slay.placedBelow && slay.belowDanmakuAvoidState == 2) sawGiveWay = 1;
                    if (slay.fallbackAbove) sawFallbackAbove = 1;
                    if (slay.fallbackInside) sawInside = 1;
                }
            }
            // Pushed down past -32 deg the subtitles keep their slot under the picture and the
            // band's comments give way there: before, they went inside the picture's lower edge,
            // and before that the 5-row band sent them above the screen
            CHECK(sawUnderBand == 1 && sawNormal == 1);
            CHECK(sawGiveWay == 1);
            CHECK(sawInside == 0);
            CHECK(sawFallbackAbove == 0);
        }

        // 1b. Boundary jitter test (+-0.2 deg oscillation across 20 frames -> ZERO flip-flop)
        OverlaySubtitlePlacementConfig baseSub;
        memset(&baseSub, 0, sizeof(baseSub));
        baseSub.posMode = SUBTITLE_POS_BELOW;
        baseSub.active = 1;
        baseSub.visible = 1;
        baseSub.screenFovDeg = sFov;
        baseSub.screenVFovDeg = sVFov;
        baseSub.screenCenterElevDeg = 0.0f;
        baseSub.screenPitchDeg = 0.0f;
        baseSub.screenDistM = distM;
        baseSub.contentHeightFrac = 0.38f;
        baseSub.reserveHeightFrac = 0.38f;
        OverlaySubtitlePlacementLayout normalLay;
        overlayResolveSubtitleBelowPlacement(&baseSub, &normalLay);
        float normalBot = normalLay.slotBotElevDeg;
        float gap = normalLay.gapDeg;
        float slotH = normalLay.slotHeightDeg;

        // Test BOTH lower-slot boundaries (enter & exit), the under-the-band floor (-32 deg) and
        // its hysteresis (back under the band only at -29), the band 4 deg tall there and
        // crossing the slot. (On this screen, back to -29 would lift the band clear of the slot.)
        struct JitterCase { float centerTop; float bandH; int initAvoid; };
        const float floorIn = OVERLAY_SUBTITLE_UNDER_BAND_MIN_BOT + gap + slotH;
        const float floorOut = floorIn + OVERLAY_SUBTITLE_BELOW_FALLBACK_HYST_DEG;
        const struct JitterCase jcases[4] = {
            { normalBot - gap,                                       6.5f, 0 }, // lower enter boundary
            { normalBot - gap - OVERLAY_SUBTITLE_BELOW_OCC_HYST_DEG, 6.5f, 1 }, // lower exit boundary
            { floorIn + 4.0f, 4.0f, 1 },          // floor enter (-32)
            { floorIn + 1.0f + 4.0f, 4.0f, 2 }    // inside the floor's hysteresis, from its slot
        };
        CHECK(floorIn + 1.2f < floorOut && floorIn + 4.0f > normalBot);
        for (int ci = 0; ci < 4; ci++) {
            int state = jcases[ci].initAvoid;
            int settledState = -1;
            int settledBelow = -1;
            int flips = 0;
            for (int f = 0; f < 20; f++) {
                float jitter = (f % 2 == 0) ? 0.2f : -0.2f;
                float t = jcases[ci].centerTop + jitter;
                float b = t - jcases[ci].bandH;
                OverlaySubtitlePlacementConfig sc = baseSub;
                sc.belowDanmakuOccActive = 1;
                sc.belowDanmakuOccTopRelDeg = t;
                sc.belowDanmakuOccBotRelDeg = b;
                sc.prevBelowDanmakuAvoid = state;
                OverlaySubtitlePlacementLayout sl;
                overlayResolveSubtitleBelowPlacement(&sc, &sl);
                state = sl.belowDanmakuAvoidState;
                // Under the picture on every jittered frame, clear of the band unless it is
                // given way to in their own slot
                CHECK(sl.placedBelow == 1 && sl.fallbackInside == 0 && sl.fallbackAbove == 0);
                float subTop = sl.contentTopElevDeg;
                float subBot = sl.slotBotElevDeg;
                if (state == 2) {
                    CHECK(sl.contentTopElevDeg == normalLay.contentTopElevDeg);
                }
                else {
                    CHECK(subTop <= b - 1e-3f || subBot >= t + 1e-3f);
                }
                if (f == 1) {
                    settledState = state;
                    settledBelow = sl.placedBelow;
                }
                else if (f > 1) {
                    if (state != settledState || sl.placedBelow != settledBelow) {
                        flips++;
                    }
                }
            }
            CHECK(flips == 0);
        }
    }

    // 2. MUST-FIX 2: Changing sphere radius while holding surround band never slides az/elev
    //    Exact case: controller at (0.2, -0.35, -0.25), grabbed at 6 m -> swept 6 -> 0.8 -> 3 m
    //    (both controller thumbstick Y AND hand-tracking push/pull), |delta az|, |delta elev| < 0.05 deg.
    {
        Vec3 anchor = { 0.0f, 0.0f, 0.0f };
        Vec3 ctrlPos = { 0.2f, -0.35f, -0.25f };
        float startAz = 10.0f;
        float startElev = -22.0f;
        float startR = 6.0f;

        // Compute aim direction pointing from controller toward the band centre on the 6 m sphere
        float azRad = startAz * deg;
        float elRad = startElev * deg;
        Vec3 bandCenter6 = {
            -startR * cosf(elRad) * sinf(azRad),
             startR * sinf(elRad),
            -startR * cosf(elRad) * cosf(azRad)
        };
        Vec3 aimDir = vecNorm(vecSub(bandCenter6, ctrlPos));
        float aimYaw = atan2f(-aimDir.x, -aimDir.z);
        float aimPitch = asinf(fmaxf(-1.0f, fminf(1.0f, aimDir.y)));
        XrPosef ctrlAim = identityPose(ctrlPos.x, ctrlPos.y, ctrlPos.z);
        ctrlAim.orientation = quatNorm(quatMul(
                axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, aimYaw),
                axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, aimPitch)));

        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_SURROUND;
        cfg.screenFovDeg = 70.0f;
        cfg.screenVFovDeg = overlayVerticalFovDeg(70.0f, aspect);
        cfg.screenDistM = distM;
        cfg.cylinderSupported = 1;
        cfg.fontDeg = 1.4f;
        cfg.requestedRows = 3;
        cfg.surroundManual = 1;
        cfg.surroundAzOffsetDeg = startAz;
        cfg.surroundElevDeg = startElev;
        cfg.surroundRadiusM = startR;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);

        // 2a. Controller stick Y sweep 6.0 -> 0.8 -> 3.0 m
        DanmakuZoneDragState st;
        danmakuZoneDragInit(&st);
        DanmakuZoneDragInput in;
        memset(&in, 0, sizeof(in));
        in.eligible = 1;
        in.rayHitsOffPictureZone = 1;
        in.aimPose = ctrlAim;
        in.aimPoseValid = 1;
        in.surroundAnchorPos = anchor;
        in.screenYawDeg = 0.0f;
        in.headForward = (Vec3){ 0.0f, 0.0f, -1.0f };
        in.layout = lay;
        in.curSurroundManual = 1;
        in.curSurroundAzOffsetDeg = startAz;
        in.curSurroundElevDeg = startElev;
        in.curSurroundRadiusM = startR;
        in.dt = 1.0f / 72.0f;
        in.nowNs = 1000000000LL;
        DanmakuZoneDragOutput out;
        // Hover + press trigger
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        in.triggerDown = 1;
        in.nowNs += 14000000LL;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        CHECK(out.started == 1 && out.active == 1);

        float maxAzErr = 0.0f, maxElErr = 0.0f;
        float minSeenR = 99.0f, maxBackR = 0.0f;
        // Pull down 6.0 -> 0.8 m
        for (int f = 0; f < 300; f++) {
            in.rStickY = -1.0f;
            in.curSurroundAzOffsetDeg = out.surroundAzOffsetDeg;
            in.curSurroundElevDeg = out.surroundElevDeg;
            in.curSurroundRadiusM = out.surroundRadiusM;
            in.nowNs += 14000000LL;
            overlayStepDanmakuZoneDrag(&st, &in, &out);
            float ae = fabsf(out.surroundAzOffsetDeg - startAz);
            float ee = fabsf(out.surroundElevDeg - startElev);
            if (ae > maxAzErr) maxAzErr = ae;
            if (ee > maxElErr) maxElErr = ee;
            if (out.surroundRadiusM < minSeenR) minSeenR = out.surroundRadiusM;
            if (out.surroundRadiusM <= OVERLAY_SURROUND_DRAG_MIN_RADIUS_M + 1e-3f) break;
        }
        CHECK_NEAR(minSeenR, OVERLAY_SURROUND_DRAG_MIN_RADIUS_M, 0.01f);
        // Push back 0.8 -> 3.0 m
        for (int f = 0; f < 300; f++) {
            in.rStickY = 1.0f;
            in.curSurroundAzOffsetDeg = out.surroundAzOffsetDeg;
            in.curSurroundElevDeg = out.surroundElevDeg;
            in.curSurroundRadiusM = out.surroundRadiusM;
            in.nowNs += 14000000LL;
            overlayStepDanmakuZoneDrag(&st, &in, &out);
            float ae = fabsf(out.surroundAzOffsetDeg - startAz);
            float ee = fabsf(out.surroundElevDeg - startElev);
            if (ae > maxAzErr) maxAzErr = ae;
            if (ee > maxElErr) maxElErr = ee;
            if (out.surroundRadiusM > maxBackR) maxBackR = out.surroundRadiusM;
            if (out.surroundRadiusM >= 3.0f) break;
        }
        CHECK(maxBackR >= 3.0f);
        CHECK(maxAzErr < 0.05f && maxElErr < 0.05f);

        // 2b. Hand-tracking push/pull sweep 6.0 -> 0.8 -> 3.0 m (handPos + aimPose.position moving together)
        DanmakuZoneDragState hst;
        danmakuZoneDragInit(&hst);
        DanmakuZoneDragInput hin = in;
        hin.isHandTracking = 1;
        hin.rStickY = 0.0f;
        hin.triggerDown = 0;
        hin.handPos = ctrlPos;
        hin.aimPose = ctrlAim;
        hin.curSurroundAzOffsetDeg = startAz;
        hin.curSurroundElevDeg = startElev;
        hin.curSurroundRadiusM = startR;
        hin.nowNs = 2000000000LL;
        DanmakuZoneDragOutput hout;
        overlayStepDanmakuZoneDrag(&hst, &hin, &hout);
        hin.triggerDown = 1;
        hin.nowNs += 14000000LL;
        overlayStepDanmakuZoneDrag(&hst, &hin, &hout);
        CHECK(hout.started == 1 && hst.byHand == 1);

        float hMaxAzErr = 0.0f, hMaxElErr = 0.0f;
        float hMinR = 99.0f, hBackR = 0.0f;
        int minStep = 0;
        // Pull hand backward (-headForward = +Z) to shrink 6.0 -> 0.8 m, then push forward to ~3.0 m
        for (int step = 1; step <= 80; step++) {
            float dfwd = -SCREEN_HAND_DEADZONE_M - 0.008f * (float)step;
            hin.handPos = (Vec3){ ctrlPos.x, ctrlPos.y, ctrlPos.z - dfwd };
            hin.aimPose.position = (XrVector3f){ hin.handPos.x, hin.handPos.y, hin.handPos.z };
            hin.curSurroundAzOffsetDeg = hout.surroundAzOffsetDeg;
            hin.curSurroundElevDeg = hout.surroundElevDeg;
            hin.curSurroundRadiusM = hout.surroundRadiusM;
            hin.nowNs += 14000000LL;
            overlayStepDanmakuZoneDrag(&hst, &hin, &hout);
            float ae = fabsf(hout.surroundAzOffsetDeg - startAz);
            float ee = fabsf(hout.surroundElevDeg - startElev);
            if (ae > hMaxAzErr) hMaxAzErr = ae;
            if (ee > hMaxElErr) hMaxElErr = ee;
            if (hout.surroundRadiusM < hMinR) hMinR = hout.surroundRadiusM;
            minStep = step;
            if (hout.surroundRadiusM <= OVERLAY_SURROUND_DRAG_MIN_RADIUS_M + 1e-3f) break;
        }
        CHECK_NEAR(hMinR, OVERLAY_SURROUND_DRAG_MIN_RADIUS_M, 0.01f);
        for (int step = minStep - 1; step >= 1; step--) {
            float dfwd = -SCREEN_HAND_DEADZONE_M - 0.008f * (float)step;
            hin.handPos = (Vec3){ ctrlPos.x, ctrlPos.y, ctrlPos.z - dfwd };
            hin.aimPose.position = (XrVector3f){ hin.handPos.x, hin.handPos.y, hin.handPos.z };
            hin.curSurroundAzOffsetDeg = hout.surroundAzOffsetDeg;
            hin.curSurroundElevDeg = hout.surroundElevDeg;
            hin.curSurroundRadiusM = hout.surroundRadiusM;
            hin.nowNs += 14000000LL;
            overlayStepDanmakuZoneDrag(&hst, &hin, &hout);
            float ae = fabsf(hout.surroundAzOffsetDeg - startAz);
            float ee = fabsf(hout.surroundElevDeg - startElev);
            if (ae > hMaxAzErr) hMaxAzErr = ae;
            if (ee > hMaxElErr) hMaxElErr = ee;
            if (hout.surroundRadiusM > hBackR) hBackR = hout.surroundRadiusM;
            if (hout.surroundRadiusM >= 3.0f) break;
        }
        CHECK(hBackR >= 3.0f);
        CHECK(hMaxAzErr < 0.05f && hMaxElErr < 0.05f);
    }

    // 3. SHOULD-FIX 1: Head roll rocking 45+-5 deg for 1086 frames -> <= 2 reallocs (square cap <= 2.5 MP),
    //    then cleanly shrinks back to full-width landscape bucket after 10 s at roll 0 deg.
    {
        Vec3 anchor = { 0.0f, 0.0f, 0.0f };
        XrPosef sp = identityPose(0.0f, 0.0f, -distM);
        float sFov = 70.0f;
        float sVFov = overlayVerticalFovDeg(sFov, aspect);
        OverlayDanmakuZoneConfig scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.requestedPos = DANMAKU_POS_SURROUND;
        scfg.screenFovDeg = sFov;
        scfg.screenVFovDeg = sVFov;
        scfg.screenDistM = distM;
        scfg.cylinderSupported = 1;
        scfg.fontDeg = 1.4f;
        scfg.requestedRows = 3;
        OverlayDanmakuZoneLayout slay;
        overlayResolveDanmakuZone(&scfg, &slay);
        OverlaySurfaceGeom ssurf;
        CHECK(overlayComputeSurroundSurface(anchor, sp, distM, 1, &slay, &ssurf) == 1);

        XrFovf picoFov;
        picoFov.angleLeft  = -52.0f * deg;
        picoFov.angleRight =  52.0f * deg;
        picoFov.angleUp    =  52.0f * deg;
        picoFov.angleDown  = -52.0f * deg;

        OverlayDanmakuProjPoolState pool;
        overlayDanmakuProjPoolInit(&pool);
        int allocW = 0, allocH = 0;
        int reallocs = 0;
        int64_t tNs = 1000000000LL;
        for (int f = 0; f < 1086; f++) {
            float rollDeg = (f == 0) ? 0.0f : (45.0f + 5.0f * sinf(2.0f * (float)M_PI * (float)f / 90.0f));
            XrPosef ep = identityPose(-0.0315f, 0.0f, 0.0f);
            ep.orientation = quatNorm(quatMul(
                    axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, -20.0f * deg),
                    axisAngleQuat((Vec3){ 0.0f, 0.0f, 1.0f }, rollDeg * deg)));
            OverlayDanmakuProjView pv;
            CHECK(overlayComputeDanmakuProjView(&ssurf, ep, picoFov, 2160, 2160, 4096, 4096, 16384,
                                                OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG, &pv) == 1);
            if (overlayStepDanmakuProjPool(&pool, pv.width, pv.height, 4096, 4096, 0,
                                           tNs, &allocW, &allocH)) {
                reallocs++;
            }
            CHECK((int64_t)allocW * (int64_t)allocH <= (int64_t)OVERLAY_DANMAKU_PROJ_MAX_PIXELS);
            tNs += 11111111LL;
        }
        CHECK(reallocs <= 2);
        CHECK(allocW == allocH && allocW >= 1560 && allocW <= 1584);

        // Return to level head (roll 0 deg): stays at square for < 10 s, then shrinks cleanly after >= 10 s
        XrPosef levelEp = identityPose(-0.0315f, 0.0f, 0.0f);
        OverlayDanmakuProjView levelPv;
        CHECK(overlayComputeDanmakuProjView(&ssurf, levelEp, picoFov, 2160, 2160, 4096, 4096, 16384,
                                            OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG, &levelPv) == 1);
        CHECK(overlayStepDanmakuProjPool(&pool, levelPv.width, levelPv.height, 4096, 4096, 0,
                                         tNs, &allocW, &allocH) == 0);
        CHECK(overlayStepDanmakuProjPool(&pool, levelPv.width, levelPv.height, 4096, 4096, 0,
                                         tNs + 5000000000LL, &allocW, &allocH) == 0);
        CHECK(overlayStepDanmakuProjPool(&pool, levelPv.width, levelPv.height, 4096, 4096, 0,
                                         tNs + 10500000000LL, &allocW, &allocH) == 1);
        CHECK(allocW >= levelPv.width && allocH < 900);
    }

    // 4. SHOULD-FIX 2: Azimuth holds steady when ray elevation magnitude > 80 deg (zenith & nadir)
    {
        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_SURROUND;
        cfg.screenFovDeg = 70.0f;
        cfg.screenVFovDeg = overlayVerticalFovDeg(70.0f, aspect);
        cfg.screenDistM = distM;
        cfg.cylinderSupported = 1;
        cfg.fontDeg = 1.4f;
        cfg.requestedRows = 3;
        cfg.surroundManual = 1;
        cfg.surroundAzOffsetDeg = 25.0f;
        cfg.surroundElevDeg = 50.0f;
        cfg.surroundRadiusM = 2.0f;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);

        DanmakuZoneDragState st;
        danmakuZoneDragInit(&st);
        DanmakuZoneDragInput in;
        memset(&in, 0, sizeof(in));
        in.eligible = 1;
        in.rayHitsOffPictureZone = 1;
        in.aimPoseValid = 1;
        in.surroundAnchorPos = (Vec3){ 0.0f, 0.0f, 0.0f };
        in.screenYawDeg = 0.0f;
        in.layout = lay;
        in.curSurroundManual = 1;
        in.curSurroundAzOffsetDeg = 25.0f;
        in.curSurroundElevDeg = 50.0f;
        in.curSurroundRadiusM = 2.0f;
        in.dt = 1.0f / 72.0f;
        in.nowNs = 1000000000LL;
        // Start drag aiming at az=25, elev=50
        in.aimPose = identityPose(0.0f, 0.0f, 0.0f);
        in.aimPose.orientation = quatNorm(quatMul(
                axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, 25.0f * deg),
                axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, 50.0f * deg)));
        DanmakuZoneDragOutput out;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        in.triggerDown = 1;
        in.nowNs += 14000000LL;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        CHECK(out.started == 1);

        // Sweep wildly in yaw while inside zenith (> +80 deg) and nadir (< -80 deg)
        const float polarElevs[6] = { 82.0f, 87.0f, 89.5f, -82.0f, -87.0f, -89.5f };
        const float polarYaws[6]  = { 15.0f, 120.0f, -165.0f, -35.0f, 175.0f, 60.0f };
        for (int i = 0; i < 6; i++) {
            in.aimPose.orientation = quatNorm(quatMul(
                    axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, polarYaws[i] * deg),
                    axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, polarElevs[i] * deg)));
            in.curSurroundAzOffsetDeg = out.surroundAzOffsetDeg;
            in.curSurroundElevDeg = out.surroundElevDeg;
            in.nowNs += 14000000LL;
            overlayStepDanmakuZoneDrag(&st, &in, &out);
            CHECK_NEAR(out.surroundAzOffsetDeg, 25.0f, 1e-3f);
        }
        // Exit polar cap on the far side (-140 deg yaw, +75 deg elev): zero snap on exit frame
        in.aimPose.orientation = quatNorm(quatMul(
                axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, -140.0f * deg),
                axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, 75.0f * deg)));
        in.curSurroundAzOffsetDeg = out.surroundAzOffsetDeg;
        in.curSurroundElevDeg = out.surroundElevDeg;
        in.nowNs += 14000000LL;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        CHECK_NEAR(out.surroundAzOffsetDeg, 25.0f, 1e-2f);
        // Subsequent drag resumes smoothly (+10 deg yaw delta -> az becomes 35 deg)
        in.aimPose.orientation = quatNorm(quatMul(
                axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, -130.0f * deg),
                axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, 75.0f * deg)));
        in.curSurroundAzOffsetDeg = out.surroundAzOffsetDeg;
        in.curSurroundElevDeg = out.surroundElevDeg;
        in.nowNs += 14000000LL;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        CHECK_NEAR(out.surroundAzOffsetDeg, 35.0f, 0.2f);
    }

    // 5. SHOULD-FIX 3: Surround hover haptic fires once per hover entry with 600 ms rate limit,
    //    and only when no other target is hovered.
    {
        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_SURROUND;
        cfg.screenFovDeg = 70.0f;
        cfg.screenVFovDeg = overlayVerticalFovDeg(70.0f, aspect);
        cfg.screenDistM = distM;
        cfg.cylinderSupported = 1;
        cfg.fontDeg = 1.4f;
        cfg.requestedRows = 3;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);

        DanmakuZoneDragState st;
        danmakuZoneDragInit(&st);
        DanmakuZoneDragInput in;
        memset(&in, 0, sizeof(in));
        in.eligible = 1;
        in.layout = lay;
        in.curSurroundRadiusM = 1.8f;
        DanmakuZoneDragOutput out;

        // First entry at t = 1.00 s, no other target hovered -> fires once
        in.nowNs = 1000000000LL;
        in.rayHitsOffPictureZone = 1;
        in.otherTargetHovered = 0;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        CHECK(out.hover == 1 && out.hoverEntered == 1 && out.hoverHaptic == 1);

        // Staying hovered at t = 1.05 s -> does NOT re-fire
        in.nowNs = 1050000000LL;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        CHECK(out.hover == 1 && out.hoverEntered == 0 && out.hoverHaptic == 0);

        // Rapid off/on sweeps within 600 ms (at 1.20 s, 1.40 s, 1.59 s) -> rate-limited to 0
        const int64_t rapidTimes[3] = { 1200000000LL, 1400000000LL, 1590000000LL };
        for (int i = 0; i < 3; i++) {
            in.nowNs = rapidTimes[i] - 50000000LL;
            in.rayHitsOffPictureZone = 0;
            overlayStepDanmakuZoneDrag(&st, &in, &out);
            in.nowNs = rapidTimes[i];
            in.rayHitsOffPictureZone = 1;
            overlayStepDanmakuZoneDrag(&st, &in, &out);
            CHECK(out.hoverEntered == 1 && out.hoverHaptic == 0);
        }

        // Entry at t = 1.60 s (exactly 600 ms after 1.00 s) -> fires again
        in.nowNs = 1595000000LL;
        in.rayHitsOffPictureZone = 0;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        in.nowNs = 1600000000LL;
        in.rayHitsOffPictureZone = 1;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        CHECK(out.hoverEntered == 1 && out.hoverHaptic == 1);

        // Entry after 600 ms while ANOTHER target is hovered -> suppressed (0) and does NOT burn cooldown
        in.nowNs = 2300000000LL;
        in.rayHitsOffPictureZone = 0;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        in.nowNs = 2400000000LL;
        in.rayHitsOffPictureZone = 1;
        in.otherTargetHovered = 1;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        CHECK(out.hoverEntered == 1 && out.hoverHaptic == 0);

        // Next clean entry (otherTargetHovered = 0) at 2.50 s -> fires immediately
        in.nowNs = 2450000000LL;
        in.rayHitsOffPictureZone = 0;
        in.otherTargetHovered = 0;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        in.nowNs = 2500000000LL;
        in.rayHitsOffPictureZone = 1;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        CHECK(out.hoverEntered == 1 && out.hoverHaptic == 1);
    }
}

static void testSurroundGreatCircleBandGeometryPlacementHitAndDrag(void) {
    const float deg2rad = (float)M_PI / 180.0f;
    const float rad2deg = 180.0f / (float)M_PI;
    const float aspect = 9.0f / 16.0f;
    const Vec3 anchor = { 0.12f, 1.55f, -0.08f };
    const float screenYawDeg = -20.0f;
    const XrPosef screenPose = {
        axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, screenYawDeg * deg2rad),
        { anchor.x + 3.0f * sinf(-screenYawDeg * deg2rad),
          anchor.y,
          anchor.z - 3.0f * cosf(-screenYawDeg * deg2rad) }
    };

    // 1. Geometry across e in {-70, -28, 0, +40, +70} and multiple theta across -75..+75:
    //    - distance from A == r within tessellation tolerance
    //    - every surface point within band angular half-height of great-circle plane through A
    //    - normal points at A everywhere
    //    - row direction at band centre is horizontal (no roll)
    //    - midline world elevation at theta matches asin(sin(e) * cos(theta))
    //    - midline world elevation at azimuth alpha matches atan(tan(e) * cos(alpha))
    //    - arc length per degree of theta is invariant with e (no cos(e) shrink); 1:1 glyph aspect
    //    - e == 0 matches previous vertical-cylinder geometry identically
    const float testElevs[5] = { -70.0f, -28.0f, 0.0f, 40.0f, 70.0f };
    const float testThetas[7] = { -72.0f, -50.0f, -25.0f, 0.0f, 25.0f, 50.0f, 72.0f };
    float refArcPerDeg = -1.0f;
    float refSegWidth = -1.0f;
    float refBandHeight = -1.0f;

    for (int ie = 0; ie < 5; ie++) {
        float eDeg = testElevs[ie];
        float eRad = eDeg * deg2rad;
        float r = 1.8f;

        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_SURROUND;
        cfg.screenFovDeg = 50.0f;
        cfg.screenVFovDeg = overlayVerticalFovDeg(50.0f, aspect);
        cfg.screenDistM = 3.0f;
        cfg.cylinderSupported = 1;
        cfg.fontDeg = 1.4f;
        cfg.requestedRows = 3;
        cfg.surroundManual = 1;
        cfg.surroundAzOffsetDeg = 15.0f;
        cfg.surroundElevDeg = eDeg;
        cfg.surroundRadiusM = r;

        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        OverlaySurfaceGeom surf;
        CHECK(overlayComputeSurroundSurface(anchor, screenPose, 3.0f, 1, &lay, &surf) == 1);
        CHECK(surf.useCylinder == 1 && surf.useConicalProjection == 0);
        CHECK(surf.centralAngle < CYLINDER_MAX_ANGLE);
        CHECK_NEAR(surf.conicalTiltRad, 0.0f, 1e-6f);
        CHECK_NEAR((surf.radius * surf.centralAngle) / surf.aspectRatio, surf.quadHeight, 1e-5f);

        float halfBandDeg = 0.5f * (lay.topElevDeg - lay.botElevDeg);
        float halfTexDeg = halfBandDeg + OVERLAY_ZONE_TEX_MARGIN_DEG * 0.5f;
        float bandYawDeg = screenYawDeg + 15.0f;
        XrQuaternionf expBandOri = quatNorm(quatMul(
                axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, bandYawDeg * deg2rad),
                axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, eRad)));
        Vec3 planeNrm = quatRotate(expBandOri, (Vec3){ 0.0f, 1.0f, 0.0f });
        Vec3 centerRight = quatRotate(surf.quadPose.orientation, (Vec3){ 1.0f, 0.0f, 0.0f });
        // Row direction at band centre is strictly horizontal (zero roll)
        CHECK_NEAR(centerRight.y, 0.0f, 1e-5f);

        // Arc length per degree of theta is identical across every elevation e (no cos(e) shrink);
        // the band angle covered is the image of the 150 deg world-azimuth content window.
        float spanDeg = surf.centralAngle * rad2deg;
        CHECK_NEAR(spanDeg, expectSurroundBandWidthDeg(eDeg, 0.0f), 0.01f);
        float arcPerDeg = surf.quadWidth / spanDeg;
        CHECK_NEAR(arcPerDeg, r * deg2rad, 1e-5f);
        if (refArcPerDeg < 0.0f) refArcPerDeg = arcPerDeg;
        else CHECK_NEAR(arcPerDeg, refArcPerDeg, 1e-5f);

        // 1:1 glyph aspect: physical height per degree == physical width per degree (within small tan(h)/h)
        float expectedBandH = 2.0f * r * tanf(halfTexDeg * deg2rad);
        CHECK_NEAR(surf.quadHeight, expectedBandH, 1e-5f);
        if (refBandHeight < 0.0f) refBandHeight = surf.quadHeight;
        else CHECK_NEAR(surf.quadHeight, refBandHeight, 1e-5f);

        OverlaySurroundSegment segs[OVERLAY_SURROUND_MAX_SEGMENTS];
        int nSeg = overlayBuildSurroundFlatSegments(&surf, segs, OVERLAY_SURROUND_MAX_SEGMENTS);
        CHECK(nSeg == (int)ceilf(spanDeg / OVERLAY_SURROUND_FLAT_SEG_MAX_DEG - 1e-4f));
        float segAngleRad = surf.centralAngle / (float)nSeg;
        float expSegW = 2.0f * r * tanf(segAngleRad * 0.5f);
        CHECK_NEAR(segs[nSeg / 2].width, expSegW, 1e-5f);
        CHECK(segAngleRad * rad2deg <= OVERLAY_SURROUND_FLAT_SEG_MAX_DEG + 1e-4f);
        if (refSegWidth < 0.0f) refSegWidth = segs[nSeg / 2].width;

        // Tessellation corner distance tolerance: r * (sec(halfSeg) * sec(halfTex) - 1)
        float cornerTolM = r * (1.0f / (cosf(segAngleRad * 0.5f) * cosf(halfTexDeg * deg2rad)) - 1.0f) + 0.002f;
        for (int it = 0; it < 7; it++) {
            float thetaDeg = testThetas[it];
            float u = 0.5f + thetaDeg / spanDeg;
            int idx = (int)floorf(u * (float)nSeg);
            if (idx < 0) idx = 0;
            if (idx >= nSeg) idx = nSeg - 1;
            const OverlaySurroundSegment* s = &segs[idx];

            CHECK_NEAR(s->width, expSegW, 1e-5f);
            CHECK_NEAR(s->topWidth, expSegW, 1e-5f);
            CHECK_NEAR(s->botWidth, expSegW, 1e-5f);
            CHECK_NEAR(s->height, expectedBandH, 1e-5f);

            // Check segment centre + all 4 corners
            float hw = s->width * 0.5f;
            float hh = s->height * 0.5f;
            const Vec3 localPts[5] = {
                {  0.0f,  0.0f, 0.0f },
                { -hw,    hh,   0.0f },
                {  hw,    hh,   0.0f },
                { -hw,   -hh,   0.0f },
                {  hw,   -hh,   0.0f }
            };
            Vec3 segNrm = quatRotate(s->pose.orientation, (Vec3){ 0.0f, 0.0f, 1.0f });
            Vec3 segUp = quatRotate(s->pose.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });
            CHECK_NEAR(vecDot(segUp, planeNrm), 1.0f, 1e-4f);

            for (int pi = 0; pi < 5; pi++) {
                Vec3 wOff = quatRotate(s->pose.orientation, localPts[pi]);
                Vec3 wPt = {
                    s->pose.position.x + wOff.x,
                    s->pose.position.y + wOff.y,
                    s->pose.position.z + wOff.z
                };
                Vec3 fromA = vecSub(wPt, anchor);
                float dist = sqrtf(vecDot(fromA, fromA));
                if (pi == 0) {
                    // Midline segment centre lies at exact distance r and in the great-circle plane
                    CHECK_NEAR(dist, r, 1e-4f);
                    float planeAngDeg = fabsf(asinf(fmaxf(-1.0f, fminf(1.0f, vecDot(fromA, planeNrm) / dist)))) * rad2deg;
                    CHECK(planeAngDeg < 0.02f);

                    // Normal points directly at A
                    Vec3 toA = vecNorm(vecSub(anchor, wPt));
                    CHECK(vecDot(segNrm, toA) > cosf(0.1f * deg2rad));

                    // Midline elevation at segment's theta matches asin(sin(e) * cos(theta))
                    float uMid = 0.5f * (s->u0 + s->u1);
                    float segThetaRad = (uMid - 0.5f) * surf.centralAngle;
                    float actualElevDeg = asinf(fmaxf(-1.0f, fminf(1.0f, fromA.y / dist))) * rad2deg;
                    float expElevDeg = asinf(sinf(eRad) * cosf(segThetaRad)) * rad2deg;
                    CHECK_NEAR(actualElevDeg, expElevDeg, 0.05f);

                    // Midline elevation at world azimuth offset alpha matches atan(tan(e) * cos(alpha))
                    float ptYawDeg = atan2f(-fromA.x, -fromA.z) * rad2deg;
                    float alphaDeg = ptYawDeg - bandYawDeg;
                    while (alphaDeg > 180.0f) alphaDeg -= 360.0f;
                    while (alphaDeg <= -180.0f) alphaDeg += 360.0f;
                    float expFromAzDeg = atanf(tanf(eRad) * cosf(alphaDeg * deg2rad)) * rad2deg;
                    CHECK_NEAR(actualElevDeg, expFromAzDeg, 0.05f);
                }
                else {
                    CHECK_NEAR(dist, r, cornerTolM);
                    float planeAngDeg = fabsf(asinf(fmaxf(-1.0f, fminf(1.0f, vecDot(fromA, planeNrm) / dist)))) * rad2deg;
                    CHECK(planeAngDeg <= halfTexDeg + 0.05f);
                }
            }
        }

        // e == 0 coincides bit-for-bit with previous vertical-cylinder geometry
        if (fabsf(eDeg) < 1e-4f) {
            CHECK_NEAR(planeNrm.x, 0.0f, 1e-5f);
            CHECK_NEAR(planeNrm.y, 1.0f, 1e-5f);
            CHECK_NEAR(planeNrm.z, 0.0f, 1e-5f);
            for (int i = 0; i < nSeg; i++) {
                float uMid = 0.5f * (segs[i].u0 + segs[i].u1);
                float localYaw = (0.5f - uMid) * surf.centralAngle;
                float worldYaw = bandYawDeg * deg2rad + localYaw;
                CHECK_NEAR(segs[i].pose.position.x, anchor.x - r * sinf(worldYaw), 1e-4f);
                CHECK_NEAR(segs[i].pose.position.y, anchor.y, 1e-4f);
                CHECK_NEAR(segs[i].pose.position.z, anchor.z - r * cosf(worldYaw), 1e-4f);
                Vec3 segR = quatRotate(segs[i].pose.orientation, (Vec3){ 1.0f, 0.0f, 0.0f });
                CHECK_NEAR(segR.y, 0.0f, 1e-5f);
            }
        }
    }

    // 2. Automatic placement clears screen bottom (4 deg) AND under-screen stack (2 deg) over the
    //    WHOLE horizontal width of wide, curved, tilted, and rolled screens!
    {
        struct AutoCase {
            float fovDeg;
            float distM;
            int curved;
            float elevDeg;
            float pitchDeg;
            float rollDeg;
            float subOffDeg;
        };
        const struct AutoCase cases[] = {
            { 50.0f, 3.0f, 0,   0.0f,   0.0f,  0.0f, 0.0f }, // standard flat
            { 70.0f, 3.0f, 0,   0.0f,   0.0f,  0.0f, 5.2f }, // wide flat + subtitles/bar
            { 90.0f, 2.0f, 0,   0.0f,   0.0f,  0.0f, 0.0f }, // very wide close flat
            { 90.0f, 3.0f, 1,   0.0f,   0.0f,  0.0f, 5.2f }, // very wide curved + subtitles/bar
            { 70.0f, 4.5f, 1, -10.0f,  10.0f,  0.0f, 4.5f }, // lowered tilted curved far screen
            { 70.0f, 3.0f, 0,  -5.0f,   5.0f, 15.0f, 4.5f }, // rolled flat screen (one corner drops!)
            { 80.0f, 1.8f, 1,   0.0f,   0.0f, 12.0f, 0.0f }, // rolled wide curved close screen
        };
        const int nCases = (int)(sizeof(cases) / sizeof(cases[0]));
        for (int ci = 0; ci < nCases; ci++) {
            float S = cases[ci].fovDeg;
            float V = overlayVerticalFovDeg(S, aspect);
            float d = cases[ci].distM;
            int curved = cases[ci].curved;
            float sr = curved ? screenCurvatureRadius(d, 0.6f) : 0.0f;
            float sw = curved ? screenCurvedArcWidth(S, d, 0.6f) : screenFlatWidth(S, d);
            float sh = sw * aspect;
            XrPosef sp;
            sp.orientation = quatNorm(quatMul(
                    axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, -cases[ci].pitchDeg * deg2rad),
                    axisAngleQuat((Vec3){ 0.0f, 0.0f, 1.0f }, cases[ci].rollDeg * deg2rad)));
            sp.position.x = anchor.x;
            sp.position.y = anchor.y + d * sinf(cases[ci].elevDeg * deg2rad);
            sp.position.z = anchor.z - d * cosf(cases[ci].elevDeg * deg2rad);

            OverlaySurroundEdgeProfile scrProf, stackProf;
            overlayComputeScreenBottomEdgeProfile(anchor, sp, sw, sh, sr, curved, &scrProf);
            float picBotRel = -V * 0.5f;
            float subBotRel = picBotRel - cases[ci].subOffDeg;
            float barBotRel = overlayComputeControlBarBottomRelDeg(
                    0, DANMAKU_POS_SURROUND, 0.0f, cases[ci].subOffDeg > 0.1f ? 1 : 0, subBotRel,
                    S, V, 1.0f);
            float stackBotRel = barBotRel < subBotRel ? barBotRel : subBotRel;
            if (cases[ci].subOffDeg > 0.1f) {
                overlayComputeUnderScreenStackBottomEdgeProfile(
                        anchor, sp, sw, sr, curved, d, stackBotRel, &stackProf);
            }

            OverlayDanmakuZoneConfig cfg;
            memset(&cfg, 0, sizeof(cfg));
            cfg.requestedPos = DANMAKU_POS_SURROUND;
            cfg.screenFovDeg = S;
            cfg.screenVFovDeg = V;
            cfg.screenCenterElevDeg = cases[ci].elevDeg;
            cfg.hasScreenPitch = 1;
            cfg.screenPitchDeg = cases[ci].pitchDeg;
            cfg.hasScreenBotProfile = 1;
            cfg.screenBotProfile = scrProf;
            cfg.screenDistM = d;
            cfg.cylinderSupported = 1;
            cfg.screenCurved = curved;
            cfg.screenRadius = sr;
            cfg.fontDeg = 1.4f;
            cfg.requestedRows = 3;
            cfg.belowTopOffsetDeg = cases[ci].subOffDeg;
            if (cases[ci].subOffDeg > 0.1f) {
                cfg.hasUnderScreenStackBotProfile = 1;
                cfg.underScreenStackBotProfile = stackProf;
            }
            OverlayDanmakuZoneLayout lay;
            overlayResolveDanmakuZone(&cfg, &lay);
            float center = 0.5f * (lay.topElevDeg + lay.botElevDeg);
            float halfH = 0.5f * (lay.topElevDeg - lay.botElevDeg);
            CHECK(center <= OVERLAY_SURROUND_DEFAULT_CENTER_DEG + 1e-3f);
            CHECK(center >= OVERLAY_SURROUND_MIN_CENTER_DEG - 1e-3f);

            // Check clearance at EVERY sample across full width (including corners!)
            for (int si = 0; si < scrProf.count; si++) {
                float bandTopAtAz = overlaySurroundWorldElevAtAzimuth(
                        center, halfH, scrProf.azOffsetDeg[si], NULL);
                if (center > OVERLAY_SURROUND_MIN_CENTER_DEG + 0.05f) {
                    CHECK(bandTopAtAz <= scrProf.worldElevDeg[si] - OVERLAY_SURROUND_SCREEN_CLEARANCE_DEG + 0.1f);
                }
                else {
                    CHECK(bandTopAtAz < scrProf.worldElevDeg[si] - 0.5f);
                }
            }
            if (cases[ci].subOffDeg > 0.1f && center > OVERLAY_SURROUND_MIN_CENTER_DEG + 0.05f) {
                for (int si = 0; si < stackProf.count; si++) {
                    float bandTopAtAz = overlaySurroundWorldElevAtAzimuth(
                            center, halfH, stackProf.azOffsetDeg[si], NULL);
                    CHECK(bandTopAtAz <= stackProf.worldElevDeg[si] - OVERLAY_SURROUND_STACK_CLEARANCE_DEG + 0.1f);
                }
            }
        }

        // Explicit great-circle edge-rise test: wide 90 deg curved screen whose bottom is at -20 deg everywhere.
        // Centre alone would allow default -28 deg (top -25.02 < -24), but at az = +-45 deg the great circle
        // rises toward the horizon so automatic placement MUST push centre lower than -28 deg!
        OverlaySurroundEdgeProfile wideCurvedProf;
        memset(&wideCurvedProf, 0, sizeof(wideCurvedProf));
        wideCurvedProf.count = OVERLAY_SURROUND_EDGE_SAMPLES;
        for (int i = 0; i < OVERLAY_SURROUND_EDGE_SAMPLES; i++) {
            wideCurvedProf.azOffsetDeg[i] = -45.0f + 90.0f * ((float)i / (float)(OVERLAY_SURROUND_EDGE_SAMPLES - 1));
            wideCurvedProf.worldElevDeg[i] = -20.0f;
        }
        int effRows = 0;
        float cElev = 0.0f, tElev = 0.0f, bElev = 0.0f;
        overlayComputeSurroundVerticalBoundsFromProfiles(&wideCurvedProf, NULL, 3, 1.4f,
                                                         &effRows, &cElev, &tElev, &bElev);
        CHECK(effRows == 3);
        CHECK(cElev < -33.0f); // pushed significantly lower than -28 deg to clear +-45 deg edges!
        float edgeTop45 = overlaySurroundWorldElevAtAzimuth(cElev, 0.5f * (tElev - bElev), 45.0f, NULL);
        CHECK(edgeTop45 < -24.0f);
        // exact 4 deg clearance at the +-45 deg corners for the band levelled 10 deg (gaze margin) away
        float edgeTopMargin = overlaySurroundWorldElevAtAzimuth(
                cElev, 0.5f * (tElev - bElev), 45.0f + OVERLAY_SURROUND_AUTO_GAZE_MARGIN_DEG, NULL);
        CHECK_NEAR(edgeTopMargin, -24.0f, 0.05f);
    }

    // 3. Ray hit testing in band frame (theta, phi) on BOTH projection segments AND pitched cylinder fallback:
    //    - Ray through known (theta, phi) on tilted band reports exact (theta, phi) and hits
    //    - Ray at the same world elevation as centre but far off in azimuth (where great circle left e) misses!
    {
        const float hitElevs[4] = { -70.0f, -28.0f, 40.0f, 70.0f };
        for (int ie = 0; ie < 4; ie++) {
            float eDeg = hitElevs[ie];
            float azOff = 35.0f;
            float bandYawDeg = screenYawDeg + azOff;
            float r = 1.8f;

            OverlayDanmakuZoneConfig cfg;
            memset(&cfg, 0, sizeof(cfg));
            cfg.requestedPos = DANMAKU_POS_SURROUND;
            cfg.screenFovDeg = 50.0f;
            cfg.screenVFovDeg = overlayVerticalFovDeg(50.0f, aspect);
            cfg.screenDistM = 3.0f;
            cfg.cylinderSupported = 1;
            cfg.fontDeg = 1.4f;
            cfg.requestedRows = 3;
            cfg.surroundManual = 1;
            cfg.surroundAzOffsetDeg = azOff;
            cfg.surroundElevDeg = eDeg;
            cfg.surroundRadiusM = r;
            OverlayDanmakuZoneLayout lay;
            overlayResolveDanmakuZone(&cfg, &lay);

            OverlaySurfaceGeom projSurf, cylSurf;
            CHECK(overlayComputeSurroundSurface(anchor, screenPose, 3.0f, 0, &lay, &projSurf) == 1);
            CHECK(projSurf.useCylinder == 0 && projSurf.useConicalProjection == 1);
            CHECK(overlayComputeSurroundSurface(anchor, screenPose, 3.0f, 1, &lay, &cylSurf) == 1);
            CHECK(cylSurf.useCylinder == 1 && cylSurf.useConicalProjection == 0);

            XrQuaternionf bandOri = quatNorm(quatMul(
                    axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, bandYawDeg * deg2rad),
                    axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, eDeg * deg2rad)));

            // 3a. Ray through known (theta=+42 deg, phi=+1.5 deg) -> hits shipped overlayDanmakuZoneRayHit
            //     at exact band-frame (u, v) on BOTH native pitched cylinder AND cylinderless projection surfaces!
            float targetTheta = 42.0f;
            float targetPhi = 1.5f;
            Vec3 localDir = {
                cosf(targetPhi * deg2rad) * sinf(targetTheta * deg2rad),
                sinf(targetPhi * deg2rad),
                -cosf(targetPhi * deg2rad) * cosf(targetTheta * deg2rad)
            };
            Vec3 worldDir = quatRotate(bandOri, localDir);
            Vec3 worldPt = {
                anchor.x + worldDir.x * r,
                anchor.y + worldDir.y * r,
                anchor.z + worldDir.z * r
            };
            Vec3 handO = { anchor.x + 0.14f, anchor.y - 0.16f, anchor.z - 0.08f };
            XrPosef aimKnown = makeAimPoseToward(handO, worldPt);

            float pu = -1.0f, pv = -1.0f, cu = -1.0f, cv = -1.0f;
            CHECK(overlayDanmakuZoneRayHit(aimKnown, &projSurf, &lay, 0, &pu, &pv, NULL) == 1);
            CHECK(overlayDanmakuZoneRayHit(aimKnown, &cylSurf, &lay, 0, &cu, &cv, NULL) == 1);
            float expU = 0.5f + targetTheta / (cylSurf.centralAngle * rad2deg);
            float expV = 0.5f - (r * tanf(targetPhi * deg2rad)) / cylSurf.quadHeight;
            CHECK_NEAR(pu, expU, 0.015f);
            CHECK_NEAR(cu, expU, 0.015f);
            CHECK_NEAR(pv, expV, 0.015f);
            CHECK_NEAR(cv, expV, 0.015f);
            CHECK(pv > lay.texMarginV && pv < 0.5f); // phi > 0 -> upper half of band (v < 0.5)

            // 3b. Ray at the SAME world elevation eDeg as centre, but 55 deg off in azimuth -> MUST MISS!
            float offAzDeg = bandYawDeg + 55.0f;
            XrPosef aimSameWorldElev = identityPose(anchor.x, anchor.y, anchor.z);
            aimSameWorldElev.orientation = quatNorm(quatMul(
                    axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, offAzDeg * deg2rad),
                    axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, eDeg * deg2rad)));
            CHECK(overlayDanmakuZoneRayHit(aimSameWorldElev, &projSurf, &lay, 0, NULL, NULL, NULL) == 0);
            CHECK(overlayDanmakuZoneRayHit(aimSameWorldElev, &cylSurf, &lay, 0, NULL, NULL, NULL) == 0);
        }
    }

    // 4. Great-circle drag at e = +40 deg grabbed at off-centre (theta=+40, phi=+1.5):
    //    no jump on grab, grabbed point stays locked under ray across moves, no jump on release!
    {
        float initAzOff = 10.0f;
        float initElev = 40.0f;
        float initR = 2.0f;
        float bandYaw0 = screenYawDeg + initAzOff;

        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_SURROUND;
        cfg.screenFovDeg = 50.0f;
        cfg.screenVFovDeg = overlayVerticalFovDeg(50.0f, aspect);
        cfg.screenDistM = 3.0f;
        cfg.cylinderSupported = 1;
        cfg.fontDeg = 1.4f;
        cfg.requestedRows = 3;
        cfg.surroundManual = 1;
        cfg.surroundAzOffsetDeg = initAzOff;
        cfg.surroundElevDeg = initElev;
        cfg.surroundRadiusM = initR;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);

        XrQuaternionf bandOri0 = quatNorm(quatMul(
                axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, bandYaw0 * deg2rad),
                axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, initElev * deg2rad)));
        float gTheta = 40.0f * deg2rad;
        float gPhi = 1.5f * deg2rad;
        Vec3 grabLocalDir = { cosf(gPhi) * sinf(gTheta), sinf(gPhi), -cosf(gPhi) * cosf(gTheta) };
        Vec3 grabWorldDir = quatRotate(bandOri0, grabLocalDir);
        Vec3 grabWorldPt = {
            anchor.x + grabWorldDir.x * initR,
            anchor.y + grabWorldDir.y * initR,
            anchor.z + grabWorldDir.z * initR
        };
        Vec3 handO = { anchor.x + 0.12f, anchor.y - 0.14f, anchor.z - 0.06f };

        DanmakuZoneDragState st;
        danmakuZoneDragInit(&st);
        DanmakuZoneDragInput in;
        DanmakuZoneDragOutput out;
        memset(&in, 0, sizeof(in));
        in.eligible = 1;
        in.rayHitsOffPictureZone = 1;
        in.layout = lay;
        in.surroundAnchorPos = anchor;
        in.screenYawDeg = screenYawDeg;
        in.curSurroundManual = 1;
        in.curSurroundAzOffsetDeg = initAzOff;
        in.curSurroundElevDeg = initElev;
        in.curSurroundRadiusM = initR;
        in.aimPose = makeAimPoseToward(handO, grabWorldPt);
        in.aimPoseValid = 1;
        in.dt = 0.016f;
        in.nowNs = 1000000000LL;

        // Hover then press -> zero jump on grab!
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        in.triggerDown = 1;
        in.nowNs += 16000000LL;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        CHECK(out.active == 1 && out.started == 1);
        CHECK_NEAR(out.surroundAzOffsetDeg, initAzOff, 1e-3f);
        CHECK_NEAR(out.surroundElevDeg, initElev, 1e-3f);
        CHECK_NEAR(out.surroundRadiusM, initR, 1e-4f);

        // Move ray to 6 diverse target directions (all reachable without clamping +-70). The band
        // yaw follows the head (supersedes the grabbed-point lock): the hit point's elevation change
        // moves e 1:1 and its azimuth change moves the content window azimuth 1:1.
        const float moveYaws[6]  = { -15.0f, 30.0f, -80.0f, 130.0f, -155.0f, 5.0f };
        const float moveElevs[6] = {  25.0f, 45.0f, -10.0f, -35.0f,   15.0f, 35.0f };
        float prevHitAz = 0.0f, prevHitEl = 0.0f;
        CHECK(overlaySurroundRaySphereAngles(in.aimPose, anchor, initR, &prevHitAz, &prevHitEl, NULL) == 1);
        float expAz = initAzOff, expEl = initElev;
        (void)grabLocalDir;
        for (int mi = 0; mi < 6; mi++) {
            float ty = moveYaws[mi] * deg2rad;
            float te = moveElevs[mi] * deg2rad;
            Vec3 tgtDir = { -cosf(te) * sinf(ty), sinf(te), -cosf(te) * cosf(ty) };
            Vec3 tgtPt = {
                anchor.x + tgtDir.x * initR,
                anchor.y + tgtDir.y * initR,
                anchor.z + tgtDir.z * initR
            };
            in.aimPose = makeAimPoseToward(handO, tgtPt);
            in.curSurroundAzOffsetDeg = out.surroundAzOffsetDeg;
            in.curSurroundElevDeg = out.surroundElevDeg;
            in.nowNs += 16000000LL;
            overlayStepDanmakuZoneDrag(&st, &in, &out);
            CHECK(out.active == 1);
            CHECK(fabsf(out.surroundElevDeg) < OVERLAY_SURROUND_DRAG_MAX_ELEV_DEG - 0.1f);
            float hitAz = 0.0f, hitEl = 0.0f;
            CHECK(overlaySurroundRaySphereAngles(in.aimPose, anchor, initR, &hitAz, &hitEl, NULL) == 1);
            CHECK_NEAR(hitEl, moveElevs[mi], 0.01f);
            float dAz = hitAz - prevHitAz;
            while (dAz > 180.0f) dAz -= 360.0f;
            while (dAz < -180.0f) dAz += 360.0f;
            expAz += dAz;
            while (expAz > 180.0f) expAz -= 360.0f;
            while (expAz < -180.0f) expAz += 360.0f;
            expEl += hitEl - prevHitEl;
            CHECK_NEAR(out.surroundElevDeg, expEl, 0.01f);
            float azErr = out.surroundAzOffsetDeg - expAz;
            while (azErr > 180.0f) azErr -= 360.0f;
            while (azErr < -180.0f) azErr += 360.0f;
            CHECK(fabsf(azErr) < 0.01f);
            prevHitAz = hitAz;
            prevHitEl = hitEl;
        }

        // Release -> zero jump on release!
        float lastAz = out.surroundAzOffsetDeg;
        float lastElev = out.surroundElevDeg;
        float lastR = out.surroundRadiusM;
        in.triggerDown = 0;
        in.nowNs += 16000000LL;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        CHECK(out.saved == 1 && out.active == 0);
        CHECK_NEAR(out.surroundAzOffsetDeg, lastAz, 1e-5f);
        CHECK_NEAR(out.surroundElevDeg, lastElev, 1e-5f);
        CHECK_NEAR(out.surroundRadiusM, lastR, 1e-5f);
    }

    // 5. Projection FOV coverage & swapchain sizing at extreme e = +-70 deg and r = 0.8 m
    //    (including head lean 0.35 m toward band and oblique look): every visible vertex lands inside pv.fov!
    {
        XrFovf picoFov = { -52.0f * deg2rad, 52.0f * deg2rad, 52.0f * deg2rad, -52.0f * deg2rad };
        const float extElevs[2] = { -70.0f, 70.0f };
        for (int ie = 0; ie < 2; ie++) {
            OverlayDanmakuZoneConfig cfg;
            memset(&cfg, 0, sizeof(cfg));
            cfg.requestedPos = DANMAKU_POS_SURROUND;
            cfg.screenFovDeg = 50.0f;
            cfg.screenVFovDeg = overlayVerticalFovDeg(50.0f, aspect);
            cfg.screenDistM = 3.0f;
            cfg.cylinderSupported = 1;
            cfg.fontDeg = 1.4f;
            cfg.requestedRows = 5; // tallest band
            cfg.surroundManual = 1;
            cfg.surroundAzOffsetDeg = 0.0f;
            cfg.surroundElevDeg = extElevs[ie];
            cfg.surroundRadiusM = 0.8f;
            OverlayDanmakuZoneLayout lay;
            overlayResolveDanmakuZone(&cfg, &lay);
            OverlaySurfaceGeom surf;
            CHECK(overlayComputeSurroundSurface(anchor, identityPose(anchor.x, anchor.y, anchor.z - 3.0f),
                                                3.0f, 1, &lay, &surf) == 1);
            OverlaySurroundSegment segs[OVERLAY_SURROUND_MAX_SEGMENTS];
            int nSeg = overlayBuildSurroundFlatSegments(&surf, segs, OVERLAY_SURROUND_MAX_SEGMENTS);
            CHECK(nSeg == (int)ceilf(surf.centralAngle * rad2deg / OVERLAY_SURROUND_FLAT_SEG_MAX_DEG - 1e-4f));

            // Look directly at the +-70 deg band while leaned 0.30 m toward it (distance only 0.50 m!)
            XrQuaternionf lookQ = axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, extElevs[ie] * deg2rad);
            Vec3 lookFwd = quatRotate(lookQ, (Vec3){ 0.0f, 0.0f, -1.0f });
            XrPosef eyePose;
            eyePose.orientation = lookQ;
            eyePose.position.x = anchor.x + lookFwd.x * 0.30f - 0.0315f;
            eyePose.position.y = anchor.y + lookFwd.y * 0.30f;
            eyePose.position.z = anchor.z + lookFwd.z * 0.30f;

            OverlayDanmakuProjView pv;
            CHECK(overlayComputeDanmakuProjView(&surf, eyePose, picoFov,
                                                2160, 2160, 4096, 4096, 4096,
                                                OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG, &pv) == 1);
            CHECK(pv.visible == 1);
            CHECK((int64_t)pv.width * (int64_t)pv.height <= OVERLAY_DANMAKU_PROJ_MAX_PIXELS);
            // Verify every vertex inside eyeFullFov projects strictly inside pv.fov!
            Vec3 eyeP = { eyePose.position.x, eyePose.position.y, eyePose.position.z };
            XrQuaternionf invEye = quatConj(eyePose.orientation);
            int checkedInside = 0;
            for (int i = 0; i < nSeg; i++) {
                Vec3 sp = { segs[i].pose.position.x, segs[i].pose.position.y, segs[i].pose.position.z };
                Vec3 pEye = quatRotate(invEye, vecSub(sp, eyeP));
                if (-pEye.z > 0.05f) {
                    float ax = atan2f(pEye.x, -pEye.z);
                    float ay = atan2f(pEye.y, -pEye.z);
                    if (ax >= picoFov.angleLeft && ax <= picoFov.angleRight
                            && ay >= picoFov.angleDown && ay <= picoFov.angleUp) {
                        CHECK(ax >= pv.fov.angleLeft - 1e-3f && ax <= pv.fov.angleRight + 1e-3f);
                        CHECK(ay >= pv.fov.angleDown - 1e-3f && ay <= pv.fov.angleUp + 1e-3f);
                        checkedInside++;
                    }
                }
            }
            CHECK(checkedInside > 20);
        }
    }

    // 6. Avoidance uses exact per-column 3D screen projection of the great-circle footprint across
    //    flat, 90 deg curved (curve=0.6 & 1.0), and 15 deg rolled screens!
    {
        float wideS = 90.0f;
        float wideV = overlayVerticalFovDeg(wideS, aspect);
        float dRef = 3.0f;
        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_SURROUND;
        cfg.screenFovDeg = wideS;
        cfg.screenVFovDeg = wideV;
        cfg.screenDistM = dRef;
        cfg.cylinderSupported = 1;
        cfg.fontDeg = 1.4f;
        cfg.requestedRows = 3;
        cfg.surroundManual = 1;
        cfg.surroundAzOffsetDeg = 0.0f;
        cfg.surroundElevDeg = -26.0f;
        cfg.surroundRadiusM = 1.8f;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        float halfH = 0.5f * (lay.topElevDeg - lay.botElevDeg);
        float expEdgeTopWorld = overlaySurroundWorldElevAtAzimuth(-26.0f, halfH, 45.0f, NULL);
        float expEdgeBotWorld = overlaySurroundWorldElevAtAzimuth(-26.0f, -halfH, 45.0f, NULL);
        CHECK(expEdgeTopWorld > lay.topElevDeg + 4.0f);

        // 6a. Flat 90 deg screen: band top & bottom project to exact atan(tan(worldElev)/cos(45))
        OverlayDanmakuAvoidance avFlat;
        overlayComputeDanmakuAvoidanceInputs(1, &lay, 0, 0.0f, wideS, wideV, 0.0f, 0.0f, &avFlat);
        float expFlatTop = atanf(tanf(expEdgeTopWorld * deg2rad) / cosf(45.0f * deg2rad)) * rad2deg;
        float expFlatBot = atanf(tanf(expEdgeBotWorld * deg2rad) / cosf(45.0f * deg2rad)) * rad2deg;
        CHECK(avFlat.belowSubOccActive == 1);
        CHECK_NEAR(avFlat.belowSubOccTopRelDeg, expFlatTop, 0.08f);
        CHECK_NEAR(avFlat.belowSubOccBotRelDeg, expFlatBot, 0.08f);

        // 6b. 90 deg curved screen (curve=1.0 -> viewer-centred cylinder R = dRef):
        //     every column is at horizontal distance dRef so projected relTop == exact worldElev (-15.85 deg)!
        {
            float sr1 = screenCurvatureRadius(dRef, 1.0f);
            float sw1 = screenCurvedArcWidth(wideS, dRef, 1.0f);
            float sh1 = sw1 * aspect;
            XrPosef sp1 = identityPose(0.0f, 0.0f, -dRef);
            OverlayDanmakuAvoidance avCurved1;
            overlayComputeDanmakuAvoidanceInputsForScreen(
                    1, &lay, 0, 0.0f, (Vec3){ 0.0f, 0.0f, 0.0f }, sp1, sw1, sh1, sr1, 1, dRef,
                    wideS, wideV, 0.0f, 0.0f, &avCurved1);
            CHECK(avCurved1.belowSubOccActive == 1);
            CHECK_NEAR(avCurved1.belowSubOccTopRelDeg, expEdgeTopWorld, 0.08f);
            CHECK_NEAR(avCurved1.belowSubOccBotRelDeg, lay.botElevDeg, 0.08f);
            CHECK(avCurved1.belowSubOccTopRelDeg > avFlat.belowSubOccTopRelDeg + 5.0f);
        }

        // 6c. 90 deg curved screen (curve=0.6 -> coaxial cylinder R = dRef/0.6):
        //     projected relTop sits strictly between flat and curve=1.0, and below-screen subtitles
        //     avoiding avCurved06 clear EVERY column of the curved screen with zero overlap!
        {
            float sr06 = screenCurvatureRadius(dRef, 0.6f);
            float sw06 = screenCurvedArcWidth(wideS, dRef, 0.6f);
            float sh06 = sw06 * aspect;
            XrPosef sp06 = identityPose(0.0f, 0.0f, -dRef);
            OverlayDanmakuAvoidance avCurved06;
            overlayComputeDanmakuAvoidanceInputsForScreen(
                    1, &lay, 0, 0.0f, (Vec3){ 0.0f, 0.0f, 0.0f }, sp06, sw06, sh06, sr06, 1, dRef,
                    wideS, wideV, 0.0f, 0.0f, &avCurved06);
            CHECK(avCurved06.belowSubOccActive == 1);
            CHECK(avCurved06.belowSubOccTopRelDeg > avFlat.belowSubOccTopRelDeg + 1.5f);
            CHECK(avCurved06.belowSubOccTopRelDeg < expEdgeTopWorld - 0.5f);
            // Independent check at the exact cylinder edge (beta = +-halfAngle)
            float halfBeta = 0.5f * cylinderAngle(sw06, sr06);
            float edgeX = sr06 * sinf(halfBeta);
            float edgeZ = dRef - sr06 * (1.0f - cosf(halfBeta));
            float edgeHoriz = sqrtf(edgeX * edgeX + edgeZ * edgeZ);
            float expCurved06Top = atanf((edgeHoriz * tanf(expEdgeTopWorld * deg2rad)) / dRef) * rad2deg;
            CHECK_NEAR(avCurved06.belowSubOccTopRelDeg, expCurved06Top, 0.08f);
        }

        // 6d. Independent 20,001-sample dense 3D plane/cylinder reference check across rolled,
        //     pitched, and curved+pitched+rolled screens (tolerance 0.05 deg on BOTH top & bottom),
        //     including reviewer worst cases: roll 15 deg S=70 e=15 az=50 (truth top ~28.35 deg with
        //     the band levelled at the screen-centre gaze),
        //     pitch 20 deg flat, and curve 0.6 + roll 10 deg + pitch 15 deg!
        {
            struct DenseAvoidCase {
                float fovDeg;
                float curve;
                float scrElevDeg;
                float scrPitchDeg;
                float scrRollDeg;
                float bandElevDeg;
                float bandAzOffDeg;
            };
            const struct DenseAvoidCase dcases[4] = {
                { 70.0f, 0.0f,   0.0f,  0.0f, 15.0f,  15.0f, 50.0f }, // reviewer worst case: roll 15, S=70, e=15, az=50
                { 70.0f, 0.0f, -20.0f, 20.0f,  0.0f, -26.0f,  0.0f }, // 20 deg pitched flat screen
                { 70.0f, 0.6f, -15.0f, 15.0f, 10.0f, -15.0f, 25.0f }, // curve 0.6 + pitch 15 + roll 10
                { 70.0f, 0.0f,   0.0f,  0.0f, 15.0f, -26.0f,  0.0f }, // 15 deg rolled flat screen centred
            };
            for (int ci = 0; ci < 4; ci++) {
                const struct DenseAvoidCase* dc = &dcases[ci];
                float cS = dc->fovDeg;
                float cV = overlayVerticalFovDeg(cS, aspect);
                int cCurved = dc->curve > SCREEN_CURVE_EPS ? 1 : 0;
                float cR = cCurved ? screenCurvatureRadius(dRef, dc->curve) : 0.0f;
                float cW = cCurved ? screenCurvedArcWidth(cS, dRef, dc->curve)
                                   : screenFlatWidth(cS, dRef);
                float cH = cW * aspect;
                XrPosef cPose;
                cPose.orientation = quatNorm(quatMul(
                        axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, -dc->scrPitchDeg * deg2rad),
                        axisAngleQuat((Vec3){ 0.0f, 0.0f, 1.0f }, dc->scrRollDeg * deg2rad)));
                cPose.position.x = 0.0f;
                cPose.position.y = dRef * sinf(dc->scrElevDeg * deg2rad);
                cPose.position.z = -dRef * cosf(dc->scrElevDeg * deg2rad);

                OverlayDanmakuZoneConfig dcfg = cfg;
                dcfg.screenFovDeg = cS;
                dcfg.screenVFovDeg = cV;
                dcfg.surroundElevDeg = dc->bandElevDeg;
                dcfg.surroundAzOffsetDeg = dc->bandAzOffDeg;
                OverlayDanmakuZoneLayout dlay;
                overlayResolveDanmakuZone(&dcfg, &dlay);

                OverlayDanmakuAvoidance av;
                overlayComputeDanmakuAvoidanceInputsForScreen(
                        1, &dlay, 0, 0.0f, (Vec3){ 0.0f, 0.0f, 0.0f }, cPose,
                        cW, cH, cR, cCurved, dRef, cS, cV, dc->scrElevDeg, dc->scrPitchDeg, &av);
                CHECK(av.belowSubOccActive == 1);

                // Independent 20,001-sample dense reference along both band edges (+halfH, -halfH).
                // The band is levelled at the gaze on the screen centre (yaw 0 here) and covers the
                // 150 deg world-azimuth window centred on the azimuth offset: on the midline, world
                // azimuth delta maps to band angle atan2(sin delta cos e, cos delta) (left-positive;
                // the sample angle below is right-positive).
                float dHalfH = 0.5f * (dlay.topElevDeg - dlay.botElevDeg);
                float dCe = cosf(dc->bandElevDeg * deg2rad);
                float dWinL = (dc->bandAzOffDeg + 0.5f * dlay.widthDeg) * deg2rad;
                float dWinR = (dc->bandAzOffDeg - 0.5f * dlay.widthDeg) * deg2rad;
                float dThMin = -atan2f(sinf(dWinL) * dCe, cosf(dWinL)) * rad2deg;
                float dThMax = -atan2f(sinf(dWinR) * dCe, cosf(dWinR)) * rad2deg;
                XrQuaternionf bOri = axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, dc->bandElevDeg * deg2rad);
                XrQuaternionf invScr = quatConj(cPose.orientation);
                Vec3 oLoc = quatRotate(invScr, (Vec3){ -cPose.position.x, -cPose.position.y, -cPose.position.z });
                float cHalfAng = cCurved ? 0.5f * cylinderAngle(cW, cR) : 0.0f;

                int refAny = 0;
                float refTop = -90.0f, refBot = 90.0f;
                const float phis[2] = { dHalfH, -dHalfH };
                for (int pi = 0; pi < 2; pi++) {
                    float ph = phis[pi] * deg2rad;
                    float cPh = cosf(ph);
                    float sPh = sinf(ph);
                    for (int si = 0; si <= 20000; si++) {
                        float th = (dThMin + ((dThMax - dThMin) * (float)si) / 20000.0f) * deg2rad;
                        Vec3 uB = { cPh * sinf(th), sPh, -cPh * cosf(th) };
                        Vec3 wDir = vecNorm(quatRotate(bOri, uB));
                        Vec3 dLoc = quatRotate(invScr, wDir);
                        float hy = 0.0f;
                        int hit = 0;
                        if (cCurved) {
                            float oz = oLoc.z - cR;
                            float a = dLoc.x * dLoc.x + dLoc.z * dLoc.z;
                            float b = 2.0f * (oLoc.x * dLoc.x + oz * dLoc.z);
                            float c = oLoc.x * oLoc.x + oz * oz - cR * cR;
                            float disc = b * b - 4.0f * a * c;
                            if (a >= 1e-6f && disc >= 0.0f) {
                                float sd = sqrtf(disc);
                                float t = (c < 0.0f) ? ((-b + sd) / (2.0f * a))
                                                     : ((-b - sd) / (2.0f * a));
                                if (t <= 0.05f || (cR - (oLoc.z + t * dLoc.z)) <= 0.0f) {
                                    t = (-b + sd) / (2.0f * a);
                                }
                                if (t > 0.05f && (cR - (oLoc.z + t * dLoc.z)) > 0.0f) {
                                    float hx = oLoc.x + t * dLoc.x;
                                    float hz = oLoc.z + t * dLoc.z;
                                    if (fabsf(atan2f(hx, cR - hz)) <= cHalfAng + 1e-3f) {
                                        hy = oLoc.y + t * dLoc.y;
                                        hit = 1;
                                    }
                                }
                            }
                        }
                        else if (dLoc.z < -1e-3f) {
                            float t = -oLoc.z / dLoc.z;
                            if (t > 0.05f && fabsf(oLoc.x + t * dLoc.x) <= cW * 0.5f + 1e-3f) {
                                hy = oLoc.y + t * dLoc.y;
                                hit = 1;
                            }
                        }
                        if (hit) {
                            float rel = atan2f(hy, dRef) * rad2deg;
                            if (rel < -85.0f) rel = -85.0f;
                            if (rel > 85.0f) rel = 85.0f;
                            if (!refAny || rel > refTop) refTop = rel;
                            if (!refAny || rel < refBot) refBot = rel;
                            refAny = 1;
                        }
                    }
                }
                CHECK(refAny == 1);
                CHECK_NEAR(av.belowSubOccTopRelDeg, refTop, 0.05f);
                CHECK_NEAR(av.belowSubOccBotRelDeg, refBot, 0.05f);
            }
        }
    }

    // 7. Hinged ABOVE/BELOW strips remain conical frustums (non-zero tilt, trapezoid topWidth != botWidth)
    {
        float sFov = 70.0f;
        float sVFov = overlayVerticalFovDeg(sFov, aspect);
        float sr = screenCurvatureRadius(3.0f, 0.6f);
        float sw = screenCurvedArcWidth(sFov, 3.0f, 0.6f);
        float sh = sw * aspect;
        OverlayDanmakuZoneConfig acfg;
        memset(&acfg, 0, sizeof(acfg));
        acfg.requestedPos = DANMAKU_POS_ABOVE;
        acfg.screenFovDeg = sFov;
        acfg.screenVFovDeg = sVFov;
        acfg.screenDistM = 3.0f;
        acfg.cylinderSupported = 1;
        acfg.screenCurved = 1;
        acfg.screenRadius = sr;
        acfg.fontDeg = 1.4f;
        acfg.requestedRows = 3;
        acfg.requestedOverhangDeg = 10.0f;
        acfg.requestedGapDeg = 1.5f;
        OverlayDanmakuZoneLayout alay;
        overlayResolveDanmakuZone(&acfg, &alay);
        OverlaySurfaceGeom asurf;
        CHECK(overlayComputeDanmakuZoneSurface(identityPose(0.0f, 0.0f, -3.0f), sw, sh, sr, 1, 1, 0,
                                               3.0f, 0.0f, 2.4f, &alay, &asurf) == 1);
        CHECK(asurf.useConicalProjection == 1);
        CHECK(fabsf(asurf.conicalTiltRad) > 0.05f);
        OverlaySurroundSegment asegs[OVERLAY_SURROUND_MAX_SEGMENTS];
        int nA = overlayBuildSurroundFlatSegments(&asurf, asegs, OVERLAY_SURROUND_MAX_SEGMENTS);
        CHECK(nA > 0 && asegs[0].topWidth < asegs[0].botWidth);
    }

    // 8. Native pitched cylinder path for SURROUND (default when cylinderSupported == 1) vs
    //    cylinderless projection & flat-quad fallback: verify cylinder limits, 1:1 glyph mapping
    //    across 1..5 rows & font sizes, edge feathering, frame-state direct submission (no proj pass),
    //    and compact single-layer pixel area (~0.50 MP at 3 rows).
    {
        const float fontSizes[3] = { 1.15f, 1.4f, 1.75f };
        for (int fi = 0; fi < 3; fi++) {
            for (int rows = 1; rows <= 5; rows++) {
                OverlayDanmakuZoneConfig scfg;
                memset(&scfg, 0, sizeof(scfg));
                scfg.requestedPos = DANMAKU_POS_SURROUND;
                scfg.screenFovDeg = 50.0f;
                scfg.screenVFovDeg = overlayVerticalFovDeg(50.0f, aspect);
                scfg.screenDistM = 3.0f;
                scfg.cylinderSupported = 1;
                scfg.fontDeg = fontSizes[fi];
                scfg.requestedRows = rows;
                scfg.surroundManual = 1;
                scfg.surroundAzOffsetDeg = 20.0f;
                scfg.surroundElevDeg = -35.0f;
                scfg.surroundRadiusM = 1.8f;
                OverlayDanmakuZoneLayout slay;
                overlayResolveDanmakuZone(&scfg, &slay);

                // Direct cylinder texture layout: 150 deg width, 12 deg edge feathering, +2 deg margin
                CHECK_NEAR(slay.widthDeg, OVERLAY_SURROUND_SPAN_DEG, 1e-4f);
                CHECK_NEAR(slay.featherDeg, OVERLAY_SURROUND_FEATHER_DEG, 1e-4f);
                float paddedH = slay.heightDeg + OVERLAY_ZONE_TEX_MARGIN_DEG;
                CHECK_NEAR(slay.texMarginV, (OVERLAY_ZONE_TEX_MARGIN_DEG * 0.5f) / paddedH, 1e-5f);
                CHECK(slay.texW == DANMAKU_TEX_W);
                CHECK(slay.texH >= 64 && slay.texH <= DANMAKU_TEX_H && (slay.texH % 4) == 0);
                // Pixel density matches horizontally & vertically (1:1 texels per degree within 4-px alignment)
                float pxPerDegX = (float)slay.texW / slay.widthDeg;
                float pxPerDegY = (float)slay.texH / paddedH;
                CHECK_NEAR(pxPerDegY, pxPerDegX, 4.0f / paddedH + 0.05f);

                // Native cylinder surface (default when cylinderSupported == 1)
                OverlaySurfaceGeom cyl;
                CHECK(overlayComputeSurroundSurface(anchor, screenPose, 3.0f, 1, &slay, &cyl) == 1);
                CHECK(cyl.useCylinder == 1 && cyl.useConicalProjection == 0);
                CHECK(cyl.radius > 0.0f && cyl.centralAngle > 0.0f && cyl.centralAngle < CYLINDER_MAX_ANGLE);
                CHECK(cyl.aspectRatio > 0.0f);
                float cylH = (cyl.radius * cyl.centralAngle) / cyl.aspectRatio;
                float expCylH = 2.0f * cyl.radius * tanf(0.5f * paddedH * deg2rad);
                CHECK_NEAR(cylH, expCylH, 1e-5f);
                // Physical meters-per-degree vertically vs horizontally stays 1:1 (< 0.6% tangent error even
                // at 5 large rows); the texture's horizontal span is the band angle it covers.
                float mPerDegH = (cyl.radius * cyl.centralAngle) / (cyl.centralAngle * (180.0f / (float)M_PI));
                float mPerDegV = cylH / paddedH;
                CHECK_NEAR(mPerDegV / mPerDegH, 1.0f, 0.006f);

                // Frame state selects direct single-eye cylinder layer with ZERO projection pass!
                OverlayDanmakuFrameState fsDirect;
                overlayResolveDanmakuFrameState(1, 1, 12, 0, cyl.useConicalProjection, 0, 1, 1, &fsDirect);
                CHECK(fsDirect.zoneActive == 1 && fsDirect.submitDirectEyes == 1 && fsDirect.submitProjLayer == 0);

                // Missing cylinder extension (cylinderSupported == 0): takes segmented projection path,
                // and falls back to 60 deg facing flat quad when projection is disabled/unavailable
                OverlaySurfaceGeom noCylProj;
                CHECK(overlayComputeSurroundSurface(anchor, screenPose, 3.0f, 0, &slay, &noCylProj) == 1);
                CHECK(noCylProj.useCylinder == 0 && noCylProj.useConicalProjection == 1);
                OverlaySurfaceGeom noCylQuad;
                CHECK(overlayComputeDanmakuFallbackSurface(anchor, screenPose, 2.8f, 1.57f, 0.0f, 0, 0, 0,
                                                           3.0f, 0.0f, 1.8f, &slay, &noCylQuad) == 1);
                CHECK(noCylQuad.useCylinder == 0 && noCylQuad.useConicalProjection == 0);
                CHECK(noCylQuad.quadWidth > 0.5f && noCylQuad.quadHeight > 0.05f);
            }
        }
    }
}

static void testGreatCircleReviewRound1Fixes(void) {
    const float deg2rad = (float)M_PI / 180.0f;
    const float rad2deg = 180.0f / (float)M_PI;
    const float aspect = 9.0f / 16.0f;

    // 1. Off-anchor controller, zenith hold and radius changes (supersedes the grabbed-point lock:
    //    the band has no azimuth of its own any more, its yaw follows the head). While the ray is
    //    within 10 deg of the zenith the content azimuth holds, a radius change (stick) moves
    //    nothing, leaving the hold never jumps, and afterwards the azimuth / elevation follow the
    //    ray's hit point on the sphere 1:1 (elevation accumulated, shown clamped to +70).
    {
        Vec3 anchor = { 0.0f, 0.0f, 0.0f };
        Vec3 ctrlPos = { 0.20f, -0.35f, -0.25f };
        float startAz = 15.0f;
        float startElev = 50.0f;
        float startR = 6.0f;

        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_SURROUND;
        cfg.screenFovDeg = 50.0f;
        cfg.screenVFovDeg = overlayVerticalFovDeg(50.0f, aspect);
        cfg.screenDistM = 3.0f;
        cfg.cylinderSupported = 1;
        cfg.fontDeg = 1.4f;
        cfg.requestedRows = 3;
        cfg.surroundManual = 1;
        cfg.surroundAzOffsetDeg = startAz;
        cfg.surroundElevDeg = startElev;
        cfg.surroundRadiusM = startR;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);

        XrQuaternionf bandOri0 = quatNorm(quatMul(
                axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, startAz * deg2rad),
                axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, startElev * deg2rad)));
        Vec3 cPt6 = quatRotate(bandOri0, (Vec3){ 0.0f, 0.0f, -startR });
        XrPosef grabAim = makeAimPoseToward(ctrlPos, cPt6);

        for (int caseB = 0; caseB < 2; caseB++) {
            DanmakuZoneDragState st;
            danmakuZoneDragInit(&st);
            DanmakuZoneDragInput in;
            DanmakuZoneDragOutput out;
            memset(&in, 0, sizeof(in));
            in.eligible = 1;
            in.rayHitsOffPictureZone = 1;
            in.aimPose = grabAim;
            in.aimPoseValid = 1;
            in.surroundAnchorPos = anchor;
            in.screenYawDeg = 0.0f;
            in.layout = lay;
            in.curSurroundManual = 1;
            in.curSurroundAzOffsetDeg = startAz;
            in.curSurroundElevDeg = startElev;
            in.curSurroundRadiusM = startR;
            in.dt = 1.0f / 72.0f;
            in.nowNs = 1000000000LL;

            overlayStepDanmakuZoneDrag(&st, &in, &out);
            in.triggerDown = 1;
            in.nowNs += 14000000LL;
            overlayStepDanmakuZoneDrag(&st, &in, &out);
            CHECK(out.started == 1 && out.active == 1);
            CHECK_NEAR(out.surroundAzOffsetDeg, startAz, 1e-4f);
            CHECK_NEAR(out.surroundElevDeg, startElev, 1e-4f);

            // Case A: aim nearly straight up; case B: +81.5 deg on the 6 m sphere, where the
            // off-anchor parallax pulls the hit below 80 deg once the radius shrinks.
            Vec3 holdPt = caseB
                    ? (Vec3){ 0.0f, startR * sinf(81.5f * deg2rad), -startR * cosf(81.5f * deg2rad) }
                    : (Vec3){ 0.02f, 6.0f, -0.02f };
            in.aimPose = makeAimPoseToward(ctrlPos, holdPt);
            in.nowNs += 14000000LL;
            overlayStepDanmakuZoneDrag(&st, &in, &out);
            CHECK(st.surroundZenithHold == 1);
            CHECK_NEAR(out.surroundAzOffsetDeg, startAz, 1e-4f);
            CHECK(out.surroundElevDeg <= OVERLAY_SURROUND_DRAG_MAX_ELEV_DEG + 1e-4f);
            float heldAz = out.surroundAzOffsetDeg;
            float heldEl = out.surroundElevDeg;
            float heldRaw = st.surroundRawElevDeg;

            // Shrink the radius with the stick: nothing but the radius moves
            int exitedOnShrink = 0;
            for (int f = 0; f < 300; f++) {
                in.rStickY = -1.0f;
                in.nowNs += 14000000LL;
                overlayStepDanmakuZoneDrag(&st, &in, &out);
                CHECK_NEAR(out.surroundAzOffsetDeg, heldAz, 1e-4f);
                CHECK_NEAR(out.surroundElevDeg, heldEl, 1e-4f);
                CHECK_NEAR(st.surroundRawElevDeg, heldRaw, 1e-3f);
                if (caseB && !st.surroundZenithHold) {
                    exitedOnShrink = 1;
                    break;
                }
                if (!caseB && out.surroundRadiusM <= 1.55f) break;
            }
            if (caseB) {
                CHECK(exitedOnShrink == 1);
            }
            else {
                CHECK(out.surroundRadiusM < 1.6f);
                CHECK(st.surroundZenithHold == 1);
            }
            float newR = out.surroundRadiusM;
            in.rStickY = 0.0f;

            // Leave the hold (case A) / move on (case B), then follow: deltas match the hit 1:1
            const float followYaws[4]  = { -35.0f, -20.0f, 10.0f, 40.0f };
            const float followElevs[4] = {  55.0f,  45.0f, 20.0f, -15.0f };
            float prevHitAz = 0.0f, prevHitEl = 0.0f;
            CHECK(overlaySurroundRaySphereAngles(in.aimPose, anchor, newR, &prevHitAz, &prevHitEl, NULL) == 1);
            float expAz = out.surroundAzOffsetDeg;
            float expRaw = st.surroundRawElevDeg;
            for (int fi = 0; fi < 4; fi++) {
                float fy = followYaws[fi] * deg2rad;
                float fe = followElevs[fi] * deg2rad;
                Vec3 tgtPt = { -newR * cosf(fe) * sinf(fy), newR * sinf(fe), -newR * cosf(fe) * cosf(fy) };
                in.aimPose = makeAimPoseToward(ctrlPos, tgtPt);
                in.nowNs += 14000000LL;
                overlayStepDanmakuZoneDrag(&st, &in, &out);
                float hitAz = 0.0f, hitEl = 0.0f;
                CHECK(overlaySurroundRaySphereAngles(in.aimPose, anchor, newR, &hitAz, &hitEl, NULL) == 1);
                CHECK_NEAR(hitEl, followElevs[fi], 0.05f);
                expRaw += hitEl - prevHitEl;
                int wasHeld = fabsf(prevHitEl) > OVERLAY_SURROUND_ZENITH_HOLD_DEG;
                if (!wasHeld) {
                    float d = hitAz - prevHitAz;
                    while (d > 180.0f) d -= 360.0f;
                    while (d < -180.0f) d += 360.0f;
                    expAz += d;
                }
                // Leaving the hold never jumps the azimuth
                CHECK_NEAR(out.surroundAzOffsetDeg, expAz, 0.02f);
                CHECK_NEAR(out.surroundElevDeg,
                           fminf(fmaxf(expRaw, OVERLAY_SURROUND_DRAG_MIN_ELEV_DEG),
                                 OVERLAY_SURROUND_DRAG_MAX_ELEV_DEG), 0.02f);
                CHECK(st.surroundZenithHold == 0);
                prevHitAz = hitAz;
                prevHitEl = hitEl;
            }
        }
        (void)rad2deg;
    }

    // 2. MUST 1 (C side): Verify all 4 reviewer probe configs + flat 16:9 with/without subtitles
    //    report identical (rows, texH) between real 3D screen profiles AND synthetic curved/flat
    //    profiles (mirrored bit-for-bit in Kotlin DanmakuDepthMath.resolveZoneLayout), AND verify
    //    1:1 glyph cell aspect across every config.
    {
        struct ProbeCase {
            float fovDeg;
            float distM;
            int curved;
            float curve;
            float elevDeg;
            float pitchDeg;
            float subReserveDeg;
            int expRows;
            int expTexH;
        };
        // Exact reviewer probe configs (requestedRows=5, fontDeg=1.4, 16:9) + flat 16:9 with/without subtitles.
        // The curved ones at the vertical angle the frame hands the danmaku (xr_layers.c:
        // overlayPictureVFovDeg, the picture as drawn): 90 deg at 3 m is 50.1 deg tall, not the
        // flat formula's 58.7, so its bottom is 4.3 deg higher and 4 rows fit under it, not 1
        const struct ProbeCase probes[6] = {
            {  90.0f, 3.0f, 1, 0.6f,   0.0f,  0.0f, 5.2f, 4, 200 }, // 90 deg curved, 3 m, subtitles
            {  70.0f, 4.5f, 1, 0.6f, -10.0f, 10.0f, 4.5f, 4, 200 }, // 70 deg curved, 4.5 m, pitch 10 deg, subtitles
            { 110.0f, 2.0f, 1, 0.6f,   0.0f,  0.0f, 0.0f, 3, 164 }, // 110 deg curved, 2 m, no subtitles
            { 110.0f, 1.5f, 1, 0.6f,   0.0f,  0.0f, 6.2f, 1,  88 }, // 110 deg curved, 1.5 m, subtitles
            {  50.0f, 3.0f, 0, 0.0f,   0.0f,  0.0f, 0.0f, 5, 240 }, // flat 16:9 50 deg, 3 m, no subtitles
            {  50.0f, 3.0f, 0, 0.0f,   0.0f,  0.0f, 5.2f, 5, 240 }, // flat 16:9 50 deg, 3 m, subtitles
        };
        Vec3 anchor = { 0.0f, 0.0f, 0.0f };
        for (int pi = 0; pi < 6; pi++) {
            const struct ProbeCase* p = &probes[pi];
            float sr = p->curved ? screenCurvatureRadius(p->distM, p->curve) : 0.0f;
            float sw = p->curved ? screenCurvedArcWidth(p->fovDeg, p->distM, p->curve)
                                 : screenFlatWidth(p->fovDeg, p->distM);
            float V = overlayPictureVFovDeg(p->fovDeg, aspect, sw, sr, p->curved, p->distM);
            if (p->curved) {
                CHECK(V < overlayVerticalFovDeg(p->fovDeg, aspect) * 0.95f);
            }
            else {
                CHECK(V == overlayVerticalFovDeg(p->fovDeg, aspect));
            }
            float sh = sw * aspect;
            XrPosef sp;
            sp.orientation = axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, -p->pitchDeg * deg2rad);
            sp.position.x = 0.0f;
            sp.position.y = p->distM * sinf(p->elevDeg * deg2rad);
            sp.position.z = -p->distM * cosf(p->elevDeg * deg2rad);

            OverlaySurroundEdgeProfile scrProf, stackProf;
            overlayComputeScreenBottomEdgeProfile(anchor, sp, sw, sh, sr, p->curved, &scrProf);
            float picBotRel = -V * 0.5f;
            float subBotRel = picBotRel - p->subReserveDeg;
            float barBotRel = overlayComputeControlBarBottomRelDeg(
                    0, DANMAKU_POS_SURROUND, 0.0f, p->subReserveDeg > 0.1f ? 1 : 0, subBotRel,
                    p->fovDeg, V, 1.0f);
            float stackBotRel = barBotRel < subBotRel ? barBotRel : subBotRel;
            if (p->subReserveDeg > 0.1f) {
                overlayComputeUnderScreenStackBottomEdgeProfile(
                        anchor, sp, sw, sr, p->curved, p->distM, stackBotRel, &stackProf);
            }

            // (a) Real 3D profile resolution (as xr_danmaku.c runs every frame)
            OverlayDanmakuZoneConfig realCfg;
            memset(&realCfg, 0, sizeof(realCfg));
            realCfg.requestedPos = DANMAKU_POS_SURROUND;
            realCfg.screenFovDeg = p->fovDeg;
            realCfg.screenVFovDeg = V;
            realCfg.screenCenterElevDeg = p->elevDeg;
            realCfg.hasScreenPitch = 1;
            realCfg.screenPitchDeg = p->pitchDeg;
            realCfg.hasScreenBotProfile = 1;
            realCfg.screenBotProfile = scrProf;
            realCfg.screenDistM = p->distM;
            realCfg.cylinderSupported = 1;
            realCfg.screenCurved = p->curved;
            realCfg.screenRadius = sr;
            realCfg.fontDeg = 1.4f;
            realCfg.requestedRows = 5;
            realCfg.belowTopOffsetDeg = p->subReserveDeg;
            if (p->subReserveDeg > 0.1f) {
                realCfg.hasUnderScreenStackBotProfile = 1;
                realCfg.underScreenStackBotProfile = stackProf;
            }
            OverlayDanmakuZoneLayout realLay;
            overlayResolveDanmakuZone(&realCfg, &realLay);
            CHECK(realLay.rows == p->expRows);
            CHECK(realLay.texH == p->expTexH);

            // (b) Synthetic profile resolution (exact algorithm mirrored in Kotlin offline fallback)
            OverlayDanmakuZoneConfig synthCfg = realCfg;
            synthCfg.hasScreenBotProfile = 0;
            synthCfg.hasUnderScreenStackBotProfile = 0;
            OverlayDanmakuZoneLayout synthLay;
            overlayResolveDanmakuZone(&synthCfg, &synthLay);
            CHECK(synthLay.rows == realLay.rows);
            CHECK(synthLay.texH == realLay.texH);
            CHECK_NEAR(synthLay.heightDeg, realLay.heightDeg, 1e-3f);
            CHECK_NEAR(synthLay.texMarginV, realLay.texMarginV, 1e-5f);
        }
    }

    // 3. MUST 1 (C render-thread transition safety): Zero squashed frames when native effective rows
    //    shrink (5 -> 1 and 5 -> 3 on SURROUND, and 5 -> 2 on ABOVE) BEFORE Kotlin's next tick arrives!
    {
        OverlayDanmakuZoneConfig cfg5;
        memset(&cfg5, 0, sizeof(cfg5));
        cfg5.requestedPos = DANMAKU_POS_SURROUND;
        cfg5.screenFovDeg = 50.0f;
        cfg5.screenVFovDeg = overlayVerticalFovDeg(50.0f, aspect);
        cfg5.screenDistM = 3.0f;
        cfg5.cylinderSupported = 1;
        cfg5.fontDeg = 1.4f;
        cfg5.requestedRows = 5;
        OverlayDanmakuZoneLayout lay5;
        overlayResolveDanmakuZone(&cfg5, &lay5);
        CHECK(lay5.rows == 5 && lay5.texH == 240);

        // Build a 1-row and 3-row target renderLayout (as when subtitles appear on 90 deg curved 3 m)
        OverlayDanmakuZoneConfig cfg1 = cfg5;
        cfg1.requestedRows = 1;
        OverlayDanmakuZoneLayout lay1;
        overlayResolveDanmakuZone(&cfg1, &lay1);
        CHECK(lay1.rows == 1 && lay1.texH == 88);

        OverlayDanmakuZoneConfig cfg3 = cfg5;
        cfg3.requestedRows = 3;
        OverlayDanmakuZoneLayout lay3;
        overlayResolveDanmakuZone(&cfg3, &lay3);
        CHECK(lay3.rows == 3 && lay3.texH == 164);

        // Snapshot laid out by Kotlin for 5 rows: 5 SCROLL items (lanes 0..4) + 1 TOP + 1 BOTTOM fixed item
        float pitchDeg = 1.4f * OVERLAY_TRACK_PITCH_RATIO; // 1.82 deg
        float paddedH5 = lay5.heightDeg + OVERLAY_ZONE_TEX_MARGIN_DEG; // 11.60 deg
        float hNorm5 = pitchDeg / paddedH5;
        float topMargin5 = OVERLAY_ZONE_TEX_MARGIN_DEG * 0.5f;
        DanmakuNativeItem items[7];
        memset(items, 0, sizeof(items));
        DanmakuUploadSlotEvent uploads[7];
        for (int i = 0; i < 5; i++) {
            items[i].x0 = 0.5f;
            items[i].y0 = (topMargin5 + 0.25f + (float)i * pitchDeg) / paddedH5;
            items[i].w = 10.0f / 150.0f;
            items[i].h = hNorm5;
            items[i].velXPerSec = -0.05f;
            items[i].du = 0.1f;
            items[i].dv = 0.05f;
            items[i].r = 1.0f; items[i].g = 1.0f; items[i].b = 1.0f; items[i].baseAlpha = 1.0f;
            items[i].spawnTimeSec = 1.0f;
            items[i].durationSec = 20.0f;
            items[i].mode = DANMAKU_MODE_SCROLL;
            items[i].trackIndex = i;
            items[i].slotIndex = i;
            items[i].slotGen = 1;
            uploads[i].isClear = 0;
            uploads[i].slotIndex = i;
            uploads[i].slotGen = 1;
        }
        // Bottom-fixed item anchored to bottom row (track 0 from bottom)
        items[5] = items[0];
        items[5].mode = DANMAKU_MODE_BOTTOM;
        items[5].trackIndex = 0;
        items[5].velXPerSec = 0.0f;
        items[5].y0 = (topMargin5 + lay5.heightDeg - 0.25f - pitchDeg) / paddedH5;
        items[5].slotIndex = 5;
        items[5].slotGen = 1;
        uploads[5].isClear = 0;
        uploads[5].slotIndex = 5;
        uploads[5].slotGen = 1;
        // Top-fixed item anchored to top row (track 0 from top)
        items[6] = items[0];
        items[6].mode = DANMAKU_MODE_TOP;
        items[6].trackIndex = 0;
        items[6].velXPerSec = 0.0f;
        items[6].y0 = (topMargin5 + 0.25f) / paddedH5;
        items[6].slotIndex = 6;
        items[6].slotGen = 1;
        uploads[6].isClear = 0;
        uploads[6].slotIndex = 6;
        uploads[6].slotGen = 1;

        DanmakuFramePipeline pipe;
        danmakuPipelineInit(&pipe);
        DanmakuSnapshotInput snap;
        memset(&snap, 0, sizeof(snap));
        snap.hasSnapshot = 1;
        snap.enabled = 1;
        snap.anchorTimelineMs = 1000;
        snap.anchorMonoNs = 1000000000LL;
        snap.clockReset = 1;
        snap.items = items;
        snap.itemCount = 7;
        snap.hasLayoutMeta = 1;
        snap.layoutEffectivePos = DANMAKU_POS_SURROUND;
        snap.layoutWidthDeg = lay5.widthDeg;
        snap.layoutHeightDeg = lay5.heightDeg;
        snap.layoutTexMarginDeg = OVERLAY_ZONE_TEX_MARGIN_DEG;
        snap.renderLayout = &lay1; // Native dropped 5 -> 1 BEFORE Kotlin ticked!

        DanmakuGpuInstance gpuOut[16];
        int nVis1 = danmakuPipelineStepFrame(&pipe, uploads, 7, &snap,
                                             1000000000LL, 0.016f, gpuOut, 16, NULL);
        // Lanes 1..4 AND fixed TOP/BOTTOM items are dropped cleanly at 1 SURROUND row so scrolling
        // row 0 never runs over a fixed comment -> only SCROLL lane 0 survives (1 item)!
        CHECK(nVis1 == 1);
        float paddedH1 = lay1.heightDeg + OVERLAY_ZONE_TEX_MARGIN_DEG; // 4.32 deg
        float expH1 = pitchDeg / paddedH1;
        float expY1 = (1.0f + 0.25f) / paddedH1;
        // Exact 1:1 glyph cell height (no squashing!) and exact top alignment
        CHECK_NEAR(gpuOut[0].rect[3], expH1, 1e-5f);
        CHECK_NEAR(gpuOut[0].rect[3] * paddedH1, pitchDeg, 1e-4f);
        CHECK_NEAR(gpuOut[0].rect[1], expY1, 1e-5f);

        // Now render the SAME held 5-row snapshot into 3-row lay3 (no new snapshot needed)
        snap.hasSnapshot = 0;
        snap.renderLayout = &lay3;
        int nVis3 = danmakuPipelineStepFrame(&pipe, NULL, 0, &snap,
                                             1016000000LL, 0.016f, gpuOut, 16, NULL);
        // At >= 2 rows: SCROLL lanes 0, 1, 2 + BOTTOM lane 0 + TOP lane 0 survive (5 items); lanes 3, 4 dropped!
        CHECK(nVis3 == 5);
        float paddedH3 = lay3.heightDeg + OVERLAY_ZONE_TEX_MARGIN_DEG; // 7.96 deg
        float expH3 = pitchDeg / paddedH3;
        for (int k = 0; k < 3; k++) {
            CHECK_NEAR(gpuOut[k].rect[3], expH3, 1e-5f);
            CHECK_NEAR(gpuOut[k].rect[1], (1.0f + 0.25f + (float)k * pitchDeg) / paddedH3, 1e-5f);
        }
        // Zero vertical overlap between adjacent surviving rows!
        CHECK(gpuOut[1].rect[1] >= gpuOut[0].rect[1] + gpuOut[0].rect[3] - 1e-5f);
        CHECK(gpuOut[2].rect[1] >= gpuOut[1].rect[1] + gpuOut[1].rect[3] - 1e-5f);
        // BOTTOM item sits cleanly on row 2 (bottom of 3-row band), TOP item on row 0
        CHECK_NEAR(gpuOut[3].rect[1], (1.0f + lay3.heightDeg - 0.25f - pitchDeg) / paddedH3, 1e-5f);
        CHECK_NEAR(gpuOut[4].rect[1], (1.0f + 0.25f) / paddedH3, 1e-5f);

        // Also test ABOVE strip shrink (5 -> 2 rows, e.g. user moves screen upward toward +55 deg)
        OverlayDanmakuZoneConfig above5, above2;
        memset(&above5, 0, sizeof(above5));
        above5.requestedPos = DANMAKU_POS_ABOVE;
        above5.screenFovDeg = 50.0f;
        above5.screenVFovDeg = overlayVerticalFovDeg(50.0f, aspect);
        above5.screenDistM = 3.0f;
        above5.cylinderSupported = 1;
        above5.fontDeg = 1.4f;
        above5.requestedOverhangDeg = 10.0f;
        above5.requestedGapDeg = 1.0f;
        above5.requestedRows = 5;
        above2 = above5;
        above2.requestedRows = 2;
        OverlayDanmakuZoneLayout alay5, alay2;
        overlayResolveDanmakuZone(&above5, &alay5);
        overlayResolveDanmakuZone(&above2, &alay2);
        CHECK(alay5.rows == 5 && alay2.rows == 2);

        DanmakuNativeItem aItem = items[0];
        aItem.y0 = (1.0f + 0.25f + pitchDeg) / (alay5.heightDeg + 2.0f); // lane 1
        aItem.h = pitchDeg / (alay5.heightDeg + 2.0f);
        aItem.trackIndex = 1;
        float ax = 0.4f, ay = aItem.y0, aw = 0.2f, ah = aItem.h;
        CHECK(overlayRemapDanmakuItemToLayout(&aItem, DANMAKU_POS_ABOVE,
                                              alay5.widthDeg, alay5.heightDeg, 2.0f,
                                              &alay2, &ax, &ay, &aw, &ah) == 1);
        float aPad2 = alay2.heightDeg + 2.0f;
        CHECK_NEAR(ah * aPad2, pitchDeg, 1e-4f);
        CHECK_NEAR(ay, (1.0f + 0.25f + pitchDeg) / aPad2, 1e-5f);
        // Lane 2 (trackIndex=2 >= 2) is cleanly dropped
        aItem.trackIndex = 2;
        CHECK(overlayRemapDanmakuItemToLayout(&aItem, DANMAKU_POS_ABOVE,
                                              alay5.widthDeg, alay5.heightDeg, 2.0f,
                                              &alay2, &ax, &ay, &aw, &ah) == 0);
    }

    // 4. SHOULD 2 (round 3): Exact-input avoidance cache hits on bit-identical inputs, reuses 3D
    //    projection sub-cache across two-pass subtitle avoidance calls, and recomputes (matching
    //    uncached bit-for-bit) on ANY single input change with zero tolerance!
    {
        float dRef = 3.0f;
        float sFov = 70.0f;
        float sVFov = overlayVerticalFovDeg(sFov, aspect);
        float sr = screenCurvatureRadius(dRef, 0.6f);
        float sw = screenCurvedArcWidth(sFov, dRef, 0.6f);
        float sh = sw * aspect;
        Vec3 anchor = { 0.05f, 1.45f, -0.02f };
        XrPosef sp;
        sp.orientation = quatNorm(quatMul(
                axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, -15.0f * deg2rad),
                axisAngleQuat((Vec3){ 0.0f, 0.0f, 1.0f }, 10.0f * deg2rad)));
        sp.position.x = anchor.x;
        sp.position.y = anchor.y + dRef * sinf(-15.0f * deg2rad);
        sp.position.z = anchor.z - dRef * cosf(-15.0f * deg2rad);

        OverlayDanmakuZoneConfig mcfg;
        memset(&mcfg, 0, sizeof(mcfg));
        mcfg.requestedPos = DANMAKU_POS_SURROUND;
        mcfg.screenFovDeg = sFov;
        mcfg.screenVFovDeg = sVFov;
        mcfg.screenDistM = dRef;
        mcfg.cylinderSupported = 1;
        mcfg.fontDeg = 1.4f;
        mcfg.requestedRows = 3;
        mcfg.surroundManual = 1;
        mcfg.surroundAzOffsetDeg = 12.0f;
        mcfg.surroundElevDeg = -22.0f;
        mcfg.surroundRadiusM = 1.8f;
        OverlayDanmakuZoneLayout mlay;
        overlayResolveDanmakuZone(&mcfg, &mlay);

        OverlayDanmakuAvoidanceCache cache;
        overlayDanmakuAvoidanceCacheInit(&cache);
        OverlayDanmakuAvoidance cached, ref;

        // First call -> miss (0), recomputes projection once, bit-exact match with uncached
        CHECK(overlayComputeDanmakuAvoidanceInputsForScreenCached(
                &cache, 1, &mlay, 1, -24.0f, anchor, sp, sw, sh, sr, 1, dRef,
                sFov, sVFov, -15.0f, 15.0f, &cached) == 0);
        CHECK(cache.projRecomputeCount == 1);
        overlayComputeDanmakuAvoidanceInputsForScreen(
                1, &mlay, 1, -24.0f, anchor, sp, sw, sh, sr, 1, dRef,
                sFov, sVFov, -15.0f, 15.0f, &ref);
        CHECK(memcmp(&cached, &ref, sizeof(ref)) == 0);

        // Identical second call -> exact cache hit (1), zero recomputation
        CHECK(overlayComputeDanmakuAvoidanceInputsForScreenCached(
                &cache, 1, &mlay, 1, -24.0f, anchor, sp, sw, sh, sr, 1, dRef,
                sFov, sVFov, -15.0f, 15.0f, &cached) == 1);
        CHECK(cache.projRecomputeCount == 1);
        CHECK(memcmp(&cached, &ref, sizeof(ref)) == 0);

        // Two-pass subtitle avoidance call: ONLY subtitleSlotBotElevDeg changes -> full-key miss (0)
        // so control-bar yield re-evaluates, while 3D projection sub-cache is reused (projRecomputeCount == 1)!
        CHECK(overlayComputeDanmakuAvoidanceInputsForScreenCached(
                &cache, 1, &mlay, 1, -34.0f, anchor, sp, sw, sh, sr, 1, dRef,
                sFov, sVFov, -15.0f, 15.0f, &cached) == 0);
        CHECK(cache.projRecomputeCount == 1);
        overlayComputeDanmakuAvoidanceInputsForScreen(
                1, &mlay, 1, -34.0f, anchor, sp, sw, sh, sr, 1, dRef,
                sFov, sVFov, -15.0f, 15.0f, &ref);
        CHECK(memcmp(&cached, &ref, sizeof(ref)) == 0);

        // Every single geometry/layout mutation (even tiny deltas, zero tolerance) MUST miss & recompute!
        uint32_t expectedRecomputes = 1;
        // (a) layout.surroundAzOffsetDeg +0.001 deg
        OverlayDanmakuZoneLayout layAz = mlay;
        layAz.surroundAzOffsetDeg += 0.001f;
        CHECK(overlayComputeDanmakuAvoidanceInputsForScreenCached(
                &cache, 1, &layAz, 1, -34.0f, anchor, sp, sw, sh, sr, 1, dRef,
                sFov, sVFov, -15.0f, 15.0f, &cached) == 0);
        CHECK(cache.projRecomputeCount == ++expectedRecomputes);
        overlayComputeDanmakuAvoidanceInputsForScreen(
                1, &layAz, 1, -34.0f, anchor, sp, sw, sh, sr, 1, dRef,
                sFov, sVFov, -15.0f, 15.0f, &ref);
        CHECK(memcmp(&cached, &ref, sizeof(ref)) == 0);

        // (b) layout.topElevDeg / botElevDeg +0.001 deg
        OverlayDanmakuZoneLayout layEl = layAz;
        layEl.topElevDeg += 0.001f;
        layEl.botElevDeg += 0.001f;
        CHECK(overlayComputeDanmakuAvoidanceInputsForScreenCached(
                &cache, 1, &layEl, 1, -34.0f, anchor, sp, sw, sh, sr, 1, dRef,
                sFov, sVFov, -15.0f, 15.0f, &cached) == 0);
        CHECK(cache.projRecomputeCount == ++expectedRecomputes);

        // (c) anchorPos +0.0005 m
        Vec3 anchor2 = { anchor.x + 0.0005f, anchor.y, anchor.z };
        CHECK(overlayComputeDanmakuAvoidanceInputsForScreenCached(
                &cache, 1, &layEl, 1, -34.0f, anchor2, sp, sw, sh, sr, 1, dRef,
                sFov, sVFov, -15.0f, 15.0f, &cached) == 0);
        CHECK(cache.projRecomputeCount == ++expectedRecomputes);

        // (d) screenPose orientation rolled +0.01 deg
        XrPosef sp2 = sp;
        sp2.orientation = quatNorm(quatMul(sp.orientation,
                axisAngleQuat((Vec3){ 0.0f, 0.0f, 1.0f }, 0.01f * deg2rad)));
        CHECK(overlayComputeDanmakuAvoidanceInputsForScreenCached(
                &cache, 1, &layEl, 1, -34.0f, anchor2, sp2, sw, sh, sr, 1, dRef,
                sFov, sVFov, -15.0f, 15.0f, &cached) == 0);
        CHECK(cache.projRecomputeCount == ++expectedRecomputes);
        overlayComputeDanmakuAvoidanceInputsForScreen(
                1, &layEl, 1, -34.0f, anchor2, sp2, sw, sh, sr, 1, dRef,
                sFov, sVFov, -15.0f, 15.0f, &ref);
        CHECK(memcmp(&cached, &ref, sizeof(ref)) == 0);

        // (e) screenCurved toggled 1 -> 0
        CHECK(overlayComputeDanmakuAvoidanceInputsForScreenCached(
                &cache, 1, &layEl, 1, -34.0f, anchor2, sp2, sw, sh, sr, 0, dRef,
                sFov, sVFov, -15.0f, 15.0f, &cached) == 0);
        CHECK(cache.projRecomputeCount == ++expectedRecomputes);
        overlayComputeDanmakuAvoidanceInputsForScreen(
                1, &layEl, 1, -34.0f, anchor2, sp2, sw, sh, sr, 0, dRef,
                sFov, sVFov, -15.0f, 15.0f, &ref);
        CHECK(memcmp(&cached, &ref, sizeof(ref)) == 0);

        // (f) screenRadius / screenWidth / screenDistM / zoneActive / surroundManual changes all miss!
        CHECK(overlayComputeDanmakuAvoidanceInputsForScreenCached(
                &cache, 1, &layEl, 1, -34.0f, anchor2, sp2, sw + 0.001f, sh, sr, 0, dRef,
                sFov, sVFov, -15.0f, 15.0f, &cached) == 0);
        CHECK(cache.projRecomputeCount == ++expectedRecomputes);
        CHECK(overlayComputeDanmakuAvoidanceInputsForScreenCached(
                &cache, 1, &layEl, 1, -34.0f, anchor2, sp2, sw + 0.001f, sh, sr, 0, dRef + 0.001f,
                sFov, sVFov, -15.0f, 15.0f, &cached) == 0);
        CHECK(cache.projRecomputeCount == ++expectedRecomputes);
        CHECK(overlayComputeDanmakuAvoidanceInputsForScreenCached(
                &cache, 0, &layEl, 1, -34.0f, anchor2, sp2, sw + 0.001f, sh, sr, 0, dRef + 0.001f,
                sFov, sVFov, -15.0f, 15.0f, &cached) == 0);
        CHECK(cached.active == 0);
    }
}

static float levelTestWrapDeg(float a) {
    while (a > 180.0f) a -= 360.0f;
    while (a <= -180.0f) a += 360.0f;
    return a;
}

static float levelTestSmoothstep(float e0, float e1, float x) {
    float t = (x - e0) / (e1 - e0);
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    return t * t * (3.0f - 2.0f * t);
}

// World direction of band texture point (u, v) on a SURROUND cylinder surface (independent of the
// band helpers: the cylinder layer's own geometry, u = 0 at the left edge, v = 0 at the top).
static Vec3 levelTestSurfaceDir(const OverlaySurfaceGeom* surf, float u, float v) {
    float beta = (0.5f - u) * surf->centralAngle;
    Vec3 local = { -surf->radius * sinf(beta), (0.5f - v) * surf->quadHeight,
                   -surf->radius * cosf(beta) };
    return vecNorm(quatRotate(surf->axisPose.orientation, local));
}

static void levelTestDirAngles(Vec3 d, float* azDeg, float* elDeg) {
    const float rad2deg = 180.0f / (float)M_PI;
    *azDeg = atan2f(-d.x, -d.z) * rad2deg;
    *elDeg = atan2f(d.y, sqrtf(d.x * d.x + d.z * d.z)) * rad2deg;
}

// Elevation (deg) of a flat screen's edge line at local height yLocal, seen from `anchor` at world
// azimuth azDeg; 0 when the azimuth is outside the edge's span (bisection along the edge).
static int levelTestEdgeElevAt(Vec3 anchor, XrPosef screenPose, float width, float yLocal,
                               float azDeg, float* outElev) {
    float az0 = 0.0f, az1 = 0.0f, el = 0.0f;
    Vec3 p0 = quatRotate(screenPose.orientation, (Vec3){ -0.5f * width, yLocal, 0.0f });
    Vec3 p1 = quatRotate(screenPose.orientation, (Vec3){ 0.5f * width, yLocal, 0.0f });
    Vec3 d0 = { screenPose.position.x + p0.x - anchor.x, screenPose.position.y + p0.y - anchor.y,
                screenPose.position.z + p0.z - anchor.z };
    Vec3 d1 = { screenPose.position.x + p1.x - anchor.x, screenPose.position.y + p1.y - anchor.y,
                screenPose.position.z + p1.z - anchor.z };
    levelTestDirAngles(vecNorm(d0), &az0, &el);
    levelTestDirAngles(vecNorm(d1), &az1, &el);
    // u = 0 is the left end (larger azimuth)
    if (levelTestWrapDeg(azDeg - az1) < 0.0f || levelTestWrapDeg(az0 - azDeg) < 0.0f) {
        return 0;
    }
    float lo = 0.0f, hi = 1.0f;
    for (int i = 0; i < 40; i++) {
        float mid = 0.5f * (lo + hi);
        Vec3 pm = quatRotate(screenPose.orientation, (Vec3){ (mid - 0.5f) * width, yLocal, 0.0f });
        Vec3 dm = { screenPose.position.x + pm.x - anchor.x, screenPose.position.y + pm.y - anchor.y,
                    screenPose.position.z + pm.z - anchor.z };
        float azm = 0.0f;
        levelTestDirAngles(vecNorm(dm), &azm, &el);
        if (levelTestWrapDeg(azm - azDeg) > 0.0f) lo = mid; else hi = mid;
    }
    Vec3 pf = quatRotate(screenPose.orientation, (Vec3){ (0.5f * (lo + hi) - 0.5f) * width, yLocal, 0.0f });
    Vec3 df = { screenPose.position.x + pf.x - anchor.x, screenPose.position.y + pf.y - anchor.y,
                screenPose.position.z + pf.z - anchor.z };
    float azf = 0.0f;
    levelTestDirAngles(vecNorm(df), &azf, outElev);
    return 1;
}

// Surround danmaku levelled where the viewer looks: the band is the great circle through the
// anchor with frame yaw(psi) * pitch(e), psi = head yaw. Geometry, world-azimuth anchoring of
// comments, psi-independent rows / texture height, auto clearance at every psi, head-yaw input,
// lane compression, 1:1 drag and no jump on grab / release / upgrade.
static void testSurroundBandLevelledAtHeadYaw(void) {
    const float deg2rad = (float)M_PI / 180.0f;
    const float rad2deg = 180.0f / (float)M_PI;
    const float aspect = 9.0f / 16.0f;
    const Vec3 anchor = { 0.05f, 1.6f, -0.02f };
    const float screenYawDeg = 12.0f;
    const float distM = 3.0f;
    const float sFov = 50.0f;
    const float sW = screenFlatWidth(sFov, distM);
    const float sH = sW * aspect;
    XrPosef screenPose;
    screenPose.orientation = axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, screenYawDeg * deg2rad);
    screenPose.position.x = anchor.x - distM * sinf(screenYawDeg * deg2rad);
    screenPose.position.y = anchor.y;
    screenPose.position.z = anchor.z - distM * cosf(screenYawDeg * deg2rad);

    const float psis[6] = { 0.0f, 30.0f, -30.0f, 90.0f, -90.0f, 180.0f };
    const float elevs[4] = { -50.0f, -28.0f, 0.0f, 40.0f };

    OverlayDanmakuZoneConfig mcfg;
    memset(&mcfg, 0, sizeof(mcfg));
    mcfg.requestedPos = DANMAKU_POS_SURROUND;
    mcfg.screenFovDeg = sFov;
    mcfg.screenVFovDeg = overlayVerticalFovDeg(sFov, aspect);
    mcfg.screenDistM = distM;
    mcfg.cylinderSupported = 1;
    mcfg.fontDeg = 1.4f;
    mcfg.requestedRows = 3;
    mcfg.surroundManual = 1;
    mcfg.surroundAzOffsetDeg = 0.0f;
    mcfg.surroundRadiusM = 2.0f;

    // 1. Geometry for psi x e: plane normal of yaw(psi) * pitch(e), tangent horizontal at psi,
    //    roll 0, every segment on the sphere and on the through-centre plane, texture edges at the
    //    content window's world azimuths.
    for (int ie = 0; ie < 4; ie++) {
        float eDeg = elevs[ie];
        float e = eDeg * deg2rad;
        OverlayDanmakuZoneConfig cfg = mcfg;
        cfg.surroundElevDeg = eDeg;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        CHECK_NEAR(0.5f * (lay.topElevDeg + lay.botElevDeg), eDeg, 1e-3f);
        float r = 2.0f;
        for (int ip = 0; ip < 6; ip++) {
            float psiDeg = psis[ip];
            float psi = psiDeg * deg2rad;
            OverlaySurfaceGeom surf;
            CHECK(overlayComputeSurroundSurfaceAtHeadYaw(anchor, screenPose, distM, 1, &lay, psi, &surf) == 1);
            OverlaySurroundBandFrame bf;
            CHECK(overlayComputeSurroundBandFrame(anchor, screenPose, &lay, psi, &bf) == 1);
            CHECK_NEAR(surf.radius, r, 1e-5f);

            Vec3 n = quatRotate(surf.axisPose.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });
            CHECK_NEAR(n.x, sinf(e) * sinf(psi), 1e-5f);
            CHECK_NEAR(n.y, cosf(e), 1e-5f);
            CHECK_NEAR(n.z, sinf(e) * cosf(psi), 1e-5f);

            // Band frame B (texture frame turned back by the texture's centre band angle)
            XrQuaternionf B = quatNorm(quatMul(surf.axisPose.orientation,
                    axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, -bf.bandCenterDeg * deg2rad)));
            Vec3 bx = quatRotate(B, (Vec3){ 1.0f, 0.0f, 0.0f });
            Vec3 bfwd = quatRotate(B, (Vec3){ 0.0f, 0.0f, -1.0f });
            CHECK_NEAR(bx.y, 0.0f, 1e-5f);                       // roll 0
            float fAz = 0.0f, fEl = 0.0f;
            levelTestDirAngles(bfwd, &fAz, &fEl);
            CHECK(fabsf(levelTestWrapDeg(fAz - psiDeg)) < 1e-3f);   // centred where the viewer looks
            CHECK_NEAR(fEl, eDeg, 1e-3f);

            // The band point at azimuth psi and its tangent: horizontal
            Vec3 f = { -cosf(e) * sinf(psi), sinf(e), -cosf(e) * cosf(psi) };
            CHECK_NEAR(vecDot(n, f), 0.0f, 1e-5f);
            Vec3 t = vecCross(n, f);
            CHECK_NEAR(t.y, 0.0f, 1e-5f);
            CHECK_NEAR(sqrtf(vecDot(t, t)), 1.0f, 1e-5f);

            OverlaySurroundSegment segs[OVERLAY_SURROUND_MAX_SEGMENTS];
            int nSeg = overlayBuildSurroundFlatSegments(&surf, segs, OVERLAY_SURROUND_MAX_SEGMENTS);
            CHECK(nSeg >= 40);
            float maxPlaneDeg = 0.0f;
            for (int si = 0; si < nSeg; si++) {
                Vec3 fromA = vecSub((Vec3){ segs[si].pose.position.x, segs[si].pose.position.y,
                                            segs[si].pose.position.z }, anchor);
                float dist = sqrtf(vecDot(fromA, fromA));
                CHECK_NEAR(dist, r, 1e-4f);
                float pd = fabsf(asinf(vecDot(fromA, n) / dist)) * rad2deg;
                if (pd > maxPlaneDeg) maxPlaneDeg = pd;
                Vec3 segUp = quatRotate(segs[si].pose.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });
                CHECK_NEAR(vecDot(segUp, n), 1.0f, 1e-4f);
            }
            CHECK(maxPlaneDeg < 0.02f);

            // Texture edges and centre sit at the content window's world azimuths on the midline,
            // with elevation atan(tan e cos(alpha - psi)).
            float contentYawDeg = screenYawDeg;
            for (int k = 0; k <= 4; k++) {
                float u = 0.25f * (float)k;
                float az = 0.0f, el = 0.0f;
                levelTestDirAngles(levelTestSurfaceDir(&surf, u, 0.5f), &az, &el);
                float expAz = contentYawDeg + (0.5f - u) * OVERLAY_SURROUND_SPAN_DEG;
                if (k == 0 || k == 4) {
                    // (the texture centre is the band-angle midpoint, not the content centre:
                    // content is placed by world azimuth, section 2)
                    CHECK(fabsf(levelTestWrapDeg(az - expAz)) < 0.01f);
                }
                float expEl = atanf(tanf(e) * cosf((az - psiDeg) * deg2rad)) * rad2deg;
                CHECK_NEAR(el, expEl, 0.01f);
            }
        }
    }

    // 2. Comments stay at their world azimuth for every head yaw (exact per row, not only on the
    //    midline), keep their true band-angle width, and the midline elevation is
    //    atan(tan e cos(alpha - psi)).
    for (int ie = 0; ie < 4; ie++) {
        float eDeg = elevs[ie];
        float e = eDeg * deg2rad;
        OverlayDanmakuZoneConfig cfg = mcfg;
        cfg.surroundElevDeg = eDeg;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        const float azRel[5] = { -60.0f, -30.0f, 0.0f, 25.0f, 55.0f };
        const float rowV[2] = { 0.5f, lay.texMarginV + 0.5f * (1.0f - 2.0f * lay.texMarginV) / (float)lay.rows };
        DanmakuGpuInstance src[10];
        memset(src, 0, sizeof(src));
        for (int a = 0; a < 5; a++) {
            for (int rv = 0; rv < 2; rv++) {
                DanmakuGpuInstance* it = &src[a * 2 + rv];
                it->rect[2] = 0.02f;
                it->rect[3] = 0.2f;
                it->rect[0] = (0.5f - azRel[a] / OVERLAY_SURROUND_SPAN_DEG) - 0.5f * it->rect[2];
                it->rect[1] = rowV[rv] - 0.5f * it->rect[3];
                it->colorAlpha[3] = 0.9f;
            }
        }
        float firstEl[10];
        for (int ip = 0; ip < 6; ip++) {
            float psiDeg = psis[ip];
            float psi = psiDeg * deg2rad;
            OverlaySurfaceGeom surf;
            CHECK(overlayComputeSurroundSurfaceAtHeadYaw(anchor, screenPose, distM, 1, &lay, psi, &surf) == 1);
            OverlaySurroundBandFrame bf;
            CHECK(overlayComputeSurroundBandFrame(anchor, screenPose, &lay, psi, &bf) == 1);
            DanmakuGpuInstance inst[10];
            memcpy(inst, src, sizeof(inst));
            int kept = overlaySurroundRemapInstances(&bf, NULL, inst, 10);
            CHECK(kept == 10);
            for (int i = 0; i < 10 && i < kept; i++) {
                float uC = inst[i].rect[0] + 0.5f * inst[i].rect[2];
                float vC = inst[i].rect[1] + 0.5f * inst[i].rect[3];
                CHECK_NEAR(inst[i].rect[1], src[i].rect[1], 1e-6f);   // rows untouched
                CHECK_NEAR(inst[i].rect[3], src[i].rect[3], 1e-6f);
                CHECK_NEAR(inst[i].colorAlpha[3], 0.9f, 1e-6f);
                CHECK_NEAR(inst[i].rect[2] * surf.centralAngle * rad2deg,
                           src[i].rect[2] * OVERLAY_SURROUND_SPAN_DEG, 1e-3f);
                float az = 0.0f, el = 0.0f;
                levelTestDirAngles(levelTestSurfaceDir(&surf, uC, vC), &az, &el);
                float expAz = screenYawDeg + azRel[i / 2];
                CHECK(fabsf(levelTestWrapDeg(az - expAz)) < 0.02f);
                if ((i % 2) == 0) {
                    float expEl = atanf(tanf(e) * cosf((expAz - psiDeg) * deg2rad)) * rad2deg;
                    CHECK_NEAR(el, expEl, 0.02f);
                }
                if (ip == 0) firstEl[i] = el;
            }
        }
        // The head turn moves comments only vertically: at psi = alpha they sit at e
        (void)firstEl;
    }

    // 3. Rows, band height and texture height do not change with psi (dense sweep), the manual
    //    avoidance footprint has no psi input, and the auto placement clears the screen bottom
    //    (-4 deg) and the under-screen stack (-2 deg) at every psi: comments whose top enters the
    //    clearance fade over 1.5 deg and are gone beyond it; within the 10 deg gaze margin of the
    //    screen nothing fades.
    {
        OverlaySurroundEdgeProfile scrProf, stackProf;
        overlayComputeScreenBottomEdgeProfile(anchor, screenPose, sW, sH, 0.0f, 0, &scrProf);
        const float stackRelDeg = -24.0f;   // stack bottom 24 deg below the screen centre
        overlayComputeUnderScreenStackBottomEdgeProfile(anchor, screenPose, sW, 0.0f, 0, distM,
                                                        stackRelDeg, &stackProf);
        OverlayDanmakuZoneConfig acfg = mcfg;
        acfg.surroundManual = 0;
        acfg.hasScreenBotProfile = 1;
        acfg.screenBotProfile = scrProf;
        acfg.hasUnderScreenStackBotProfile = 1;
        acfg.underScreenStackBotProfile = stackProf;
        OverlayDanmakuZoneLayout alay;
        overlayResolveDanmakuZone(&acfg, &alay);
        CHECK(alay.effectivePos == DANMAKU_POS_SURROUND && alay.surroundManual == 0);
        CHECK(alay.rows == 3);
        float aCenter = 0.5f * (alay.topElevDeg + alay.botElevDeg);
        CHECK(aCenter < -28.0f && aCenter >= OVERLAY_SURROUND_MIN_CENTER_DEG);

        OverlaySurroundClearance clr;
        memset(&clr, 0, sizeof(clr));
        clr.active = 1;
        clr.screenBot = scrProf;
        clr.hasStackBot = 1;
        clr.stackBot = stackProf;

        float stackY = distM * tanf(stackRelDeg * deg2rad);
        float refHalfSpan = -1.0f, refQuadH = -1.0f;
        int sawFade = 0, sawDrop = 0, checkedPts = 0;
        for (int psiStep = -60; psiStep <= 60; psiStep++) {
            float psiDeg = screenYawDeg + 3.0f * (float)psiStep;
            float psi = psiDeg * deg2rad;
            OverlaySurroundBandFrame bf;
            CHECK(overlayComputeSurroundBandFrame(anchor, screenPose, &alay, psi, &bf) == 1);
            OverlaySurfaceGeom surf;
            CHECK(overlayComputeSurroundSurfaceAtHeadYaw(anchor, screenPose, distM, 1, &alay, psi, &surf) == 1);
            if (refHalfSpan < 0.0f) {
                refHalfSpan = bf.halfSpanDeg;
                refQuadH = surf.quadHeight;
            }
            CHECK_NEAR(bf.halfSpanDeg, refHalfSpan, 1e-6f);
            CHECK_NEAR(surf.quadHeight, refQuadH, 1e-6f);

            OverlayDanmakuAvoidance av;
            overlayComputeDanmakuAvoidanceInputsForScreen(
                    1, &alay, 0, 0.0f, anchor, screenPose, sW, sH, 0.0f, 0, distM, sFov,
                    acfg.screenVFovDeg, 0.0f, 0.0f, &av);
            CHECK(av.active == 1 && av.effectivePos == DANMAKU_POS_SURROUND);

            float rowH = (1.0f - 2.0f * alay.texMarginV) / (float)alay.rows;
            for (int xi = 0; xi <= 100; xi++) {
                DanmakuGpuInstance it;
                memset(&it, 0, sizeof(it));
                it.rect[2] = 0.03f;
                it.rect[3] = rowH;
                it.rect[0] = 0.01f * (float)xi - 0.5f * it.rect[2];
                it.rect[1] = alay.texMarginV;      // top row
                it.colorAlpha[3] = 1.0f;
                int kept = overlaySurroundRemapInstances(&bf, &clr, &it, 1);
                if (fabsf(3.0f * (float)psiStep) <= OVERLAY_SURROUND_AUTO_GAZE_MARGIN_DEG) {
                    CHECK(kept == 1);
                    if (kept == 1) CHECK(it.colorAlpha[3] > 0.999f);
                }
                if (kept == 0) {
                    if (xi > 5 && xi < 95) sawDrop = 1;
                    continue;
                }
                if (it.colorAlpha[3] < 0.999f) sawFade = 1;
                // Independent intrusion of the comment's top edge (9 points) above the true
                // screen-bottom / stack-bottom lines at its azimuth
                float maxI = -90.0f;
                for (int k = 0; k <= 8; k++) {
                    float u = it.rect[0] + it.rect[2] * (float)k / 8.0f;
                    float az = 0.0f, el = 0.0f;
                    levelTestDirAngles(levelTestSurfaceDir(&surf, u, it.rect[1]), &az, &el);
                    float scrEl = 0.0f, stEl = 0.0f;
                    if (levelTestEdgeElevAt(anchor, screenPose, sW, -0.5f * sH, az, &scrEl)) {
                        float I = el - (scrEl - OVERLAY_SURROUND_SCREEN_CLEARANCE_DEG);
                        if (I > maxI) maxI = I;
                        checkedPts++;
                    }
                    if (levelTestEdgeElevAt(anchor, screenPose, sW, stackY, az, &stEl)) {
                        float I = el - (stEl - OVERLAY_SURROUND_STACK_CLEARANCE_DEG);
                        if (I > maxI) maxI = I;
                    }
                }
                CHECK(maxI <= OVERLAY_SURROUND_CLEARANCE_FADE_DEG + 0.1f);
                float maxKeep = 1.0f - levelTestSmoothstep(0.0f, OVERLAY_SURROUND_CLEARANCE_FADE_DEG, maxI - 0.1f);
                CHECK(it.colorAlpha[3] <= maxKeep + 1e-3f);
            }
            // The remap skips the profile lookups for comments that cannot reach the lowest
            // ceiling: every row keeps exactly the alpha of the full five-point evaluation.
            float dcRef = levelTestWrapDeg((bf.contentYawRad - bf.headYawRad) * rad2deg);
            float tanHalf = tanf(bf.halfSpanDeg * deg2rad);
            for (int r = 0; r < alay.rows; r++) {
                for (int xi = -2; xi <= 102; xi += 4) {
                    DanmakuGpuInstance it;
                    memset(&it, 0, sizeof(it));
                    it.rect[2] = 0.05f;
                    it.rect[3] = rowH;
                    it.rect[0] = 0.01f * (float)xi - 0.5f * it.rect[2];
                    it.rect[1] = alay.texMarginV + rowH * (float)r;
                    it.colorAlpha[3] = 1.0f;
                    float azC = dcRef + (0.5f - (it.rect[0] + 0.5f * it.rect[2])) * bf.contentWidthDeg;
                    float phiC = atanf((0.5f - (it.rect[1] + 0.5f * it.rect[3])) * 2.0f * tanHalf) * rad2deg;
                    float phiTop = atanf((0.5f - it.rect[1]) * 2.0f * tanHalf) * rad2deg;
                    float thC = overlaySurroundBandAngleForAzimuth(bf.centerElevDeg, phiC, azC);
                    float wB = it.rect[2] * bf.contentWidthDeg / bf.bandWidthDeg;
                    float uC = 0.5f - (thC - bf.bandCenterDeg) / bf.bandWidthDeg;
                    int inBand = (uC + 0.5f * wB > 0.0f && uC - 0.5f * wB < 1.0f) ? 1 : 0;
                    float halfTh = 0.5f * wB * bf.bandWidthDeg;
                    float refI = -90.0f;
                    for (int k = -2; k <= 2; k++) {
                        float az = 0.0f, el = 0.0f;
                        overlaySurroundBandPointWorld(bf.centerElevDeg, thC + 0.5f * (float)k * halfTh,
                                                      phiTop, &az, &el);
                        float I = el - overlaySurroundClearanceCeilingDeg(
                                &clr, az + (bf.headYawRad - bf.screenYawRad) * rad2deg);
                        if (I > refI) refI = I;
                    }
                    float refKeep = 1.0f - levelTestSmoothstep(0.0f, OVERLAY_SURROUND_CLEARANCE_FADE_DEG, refI);
                    int kept = overlaySurroundRemapInstances(&bf, &clr, &it, 1);
                    CHECK(kept == ((inBand && refKeep > 0.004f) ? 1 : 0));
                    if (kept == 1) CHECK_NEAR(it.colorAlpha[3], refKeep, 1e-5f);
                }
            }
        }
        CHECK(sawFade == 1 && sawDrop == 1 && checkedPts > 1000);
    }

    // 4. Head yaw input: exact for any pitch / roll below the pole, deadband 0.05 deg, continuous
    //    through straight up / down, held when tracking gives nothing usable.
    {
        const float yaws[6] = { 0.0f, 30.0f, -30.0f, 90.0f, -90.0f, 180.0f };
        const float pitches[4] = { -60.0f, 0.0f, 45.0f, 69.0f };
        const float rolls[3] = { -40.0f, 0.0f, 30.0f };
        for (int iy = 0; iy < 6; iy++) {
            for (int ipt = 0; ipt < 4; ipt++) {
                for (int ir = 0; ir < 3; ir++) {
                    XrQuaternionf q = quatNorm(quatMul(quatMul(
                            axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, yaws[iy] * deg2rad),
                            axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, pitches[ipt] * deg2rad)),
                            axisAngleQuat((Vec3){ 0.0f, 0.0f, 1.0f }, rolls[ir] * deg2rad)));
                    int valid = 0;
                    float y = overlaySurroundStepHeadYaw(q, 0.0f, 0, &valid);
                    CHECK(valid == 1);
                    CHECK(fabsf(levelTestWrapDeg(y * rad2deg - yaws[iy])) < 1e-3f);
                }
            }
        }
        // Deadband: 0.03 deg jitter keeps psi, 0.08 deg moves it exactly
        XrQuaternionf q0 = axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, 20.0f * deg2rad);
        int valid = 0;
        float y0 = overlaySurroundStepHeadYaw(q0, 0.0f, 0, &valid);
        XrQuaternionf q1 = axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, 20.03f * deg2rad);
        CHECK(overlaySurroundStepHeadYaw(q1, y0, 1, &valid) == y0);
        XrQuaternionf q2 = axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, 20.08f * deg2rad);
        CHECK_NEAR(overlaySurroundStepHeadYaw(q2, y0, 1, &valid) * rad2deg, 20.08f, 1e-3f);
        // Through the pole (pitch 0 -> 90 -> back over to 180 = facing behind upside down) with
        // 8 deg roll: no step larger than 1.2 deg per 0.5 deg of pitch, exact at 90 without roll
        for (int ir = 0; ir < 2; ir++) {
            float roll = ir == 0 ? 0.0f : 8.0f;
            float prev = 0.0f;
            int prevValid = 0;
            float maxStep = 0.0f;
            for (int i = 0; i <= 180; i++) {
                float p = 0.5f * (float)i;
                XrQuaternionf q = quatNorm(quatMul(quatMul(
                        axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, 40.0f * deg2rad),
                        axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, p * deg2rad)),
                        axisAngleQuat((Vec3){ 0.0f, 0.0f, 1.0f }, roll * deg2rad)));
                float y = overlaySurroundStepHeadYaw(q, prev, prevValid, &prevValid);
                if (i > 0) {
                    float step = fabsf(levelTestWrapDeg((y - prev) * rad2deg));
                    if (step > maxStep) maxStep = step;
                }
                prev = y;
                CHECK(prevValid == 1);
                if (roll == 0.0f) CHECK(fabsf(levelTestWrapDeg(y * rad2deg - 40.0f)) < 1e-3f);
            }
            CHECK(maxStep < 1.2f);
        }
    }

    // 5. Lane compression: the per-row band-angle rate d(theta)/d(alpha) over every azimuth from
    //    the gaze never falls below overlaySurroundLaneCompression (Kotlin's gap divisor), and the
    //    per-row inverse maps band points back to their world azimuth.
    for (int ie = 0; ie < 4; ie++) {
        float eDeg = elevs[ie];
        OverlayDanmakuZoneConfig cfg = mcfg;
        cfg.surroundElevDeg = eDeg;
        cfg.requestedRows = 5;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        float halfH = 0.5f * (lay.topElevDeg - lay.botElevDeg);
        float k = overlaySurroundLaneCompression(lay.topElevDeg, lay.botElevDeg);
        float outer = fmaxf(fabsf(lay.topElevDeg), fabsf(lay.botElevDeg));
        CHECK_NEAR(k, fminf(1.0f, cosf(outer * deg2rad) / cosf(halfH * deg2rad)), 1e-5f);
        float minRate = 10.0f;
        const float phis[3] = { halfH, 0.0f, -halfH };
        for (int pi = 0; pi < 3; pi++) {
            for (int di = -360; di < 360; di++) {
                float d = 0.5f * (float)di;
                float t0 = overlaySurroundBandAngleForAzimuth(eDeg, phis[pi], d - 0.05f);
                float t1 = overlaySurroundBandAngleForAzimuth(eDeg, phis[pi], d + 0.05f);
                float rate = (t1 - t0) / 0.1f;
                if (rate < minRate) minRate = rate;
            }
            // Inverse check through the independent band-point geometry
            for (int ti = -7; ti <= 7; ti++) {
                float th = 20.0f * (float)ti;
                float ph = phis[pi] * deg2rad;
                XrQuaternionf Bq = axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, eDeg * deg2rad);
                Vec3 dir = quatRotate(Bq, (Vec3){ -sinf(th * deg2rad) * cosf(ph), sinf(ph),
                                                  -cosf(th * deg2rad) * cosf(ph) });
                float az = 0.0f, el = 0.0f;
                levelTestDirAngles(dir, &az, &el);
                float back = overlaySurroundBandAngleForAzimuth(eDeg, phis[pi], az);
                CHECK(fabsf(levelTestWrapDeg(back - th)) < 0.01f);
            }
        }
        CHECK(minRate >= k - 2e-3f);
    }
    {
        // Numbers quoted for the default band (e = -28 deg, 3 rows of 1.4 deg font)
        OverlayDanmakuZoneConfig cfg = mcfg;
        cfg.surroundElevDeg = -28.0f;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        float k = overlaySurroundLaneCompression(lay.topElevDeg, lay.botElevDeg);
        CHECK(k > 0.84f && k < 0.87f);
    }

    // 6. Drag: with the ray from the anchor, vertical ray motion changes e exactly 1:1 and
    //    horizontal motion moves the content window azimuth 1:1; nothing moves on grab or release,
    //    so the band (at any head yaw) is identical before the grab and after the release.
    {
        float e0 = -28.0f, az0 = 0.0f, r0 = 2.0f;
        OverlayDanmakuZoneConfig cfg = mcfg;
        cfg.surroundElevDeg = e0;
        cfg.surroundAzOffsetDeg = az0;
        cfg.surroundRadiusM = r0;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        OverlaySurfaceGeom before;
        CHECK(overlayComputeSurroundSurfaceAtHeadYaw(anchor, screenPose, distM, 1, &lay, 25.0f * deg2rad, &before) == 1);

        DanmakuZoneDragState st;
        danmakuZoneDragInit(&st);
        DanmakuZoneDragInput in;
        DanmakuZoneDragOutput out;
        memset(&in, 0, sizeof(in));
        memset(&out, 0, sizeof(out));
        in.eligible = 1;
        in.rayHitsOffPictureZone = 1;
        in.layout = lay;
        in.surroundAnchorPos = anchor;
        in.screenYawDeg = screenYawDeg;
        in.curSurroundManual = 1;
        in.curSurroundAzOffsetDeg = az0;
        in.curSurroundElevDeg = e0;
        in.curSurroundRadiusM = r0;
        in.aimPoseValid = 1;
        in.dt = 0.011f;
        in.nowNs = 1000000000LL;
        float aimAz = screenYawDeg + 10.0f, aimEl = -27.0f;
        XrPosef aim = identityPose(anchor.x, anchor.y, anchor.z);
        aim.orientation = quatNorm(quatMul(axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, aimAz * deg2rad),
                                           axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, aimEl * deg2rad)));
        in.aimPose = aim;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        in.triggerDown = 1;
        in.nowNs += 11000000LL;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        CHECK(out.active == 1 && out.started == 1);
        CHECK(out.surroundElevDeg == e0);
        CHECK(out.surroundAzOffsetDeg == az0);
        CHECK(out.surroundRadiusM == r0);

        const float dEl[6] = { 0.5f, 3.0f, 12.0f, -20.0f, -31.0f, 9.5f };
        const float dAz[6] = { 0.0f, 0.0f, 0.0f, 0.0f, 14.0f, -40.0f };
        float expEl = e0, expAz = az0;
        for (int i = 0; i < 6; i++) {
            aimEl += dEl[i];
            aimAz += dAz[i];
            expEl += dEl[i];
            expAz += dAz[i];
            in.aimPose.orientation = quatNorm(quatMul(
                    axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, aimAz * deg2rad),
                    axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, aimEl * deg2rad)));
            in.curSurroundAzOffsetDeg = out.surroundAzOffsetDeg;
            in.curSurroundElevDeg = out.surroundElevDeg;
            in.nowNs += 11000000LL;
            overlayStepDanmakuZoneDrag(&st, &in, &out);
            CHECK(out.active == 1);
            CHECK_NEAR(out.surroundElevDeg, expEl, 2e-3f);
            CHECK(fabsf(levelTestWrapDeg(out.surroundAzOffsetDeg - expAz)) < 2e-3f);
            CHECK_NEAR(out.surroundRadiusM, r0, 1e-5f);
        }
        // Back to the grab direction: back to the grab placement exactly (no slip)
        aimEl = -27.0f;
        aimAz = screenYawDeg + 10.0f;
        in.aimPose.orientation = quatNorm(quatMul(
                axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, aimAz * deg2rad),
                axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, aimEl * deg2rad)));
        in.curSurroundAzOffsetDeg = out.surroundAzOffsetDeg;
        in.curSurroundElevDeg = out.surroundElevDeg;
        in.nowNs += 11000000LL;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        CHECK_NEAR(out.surroundElevDeg, e0, 2e-3f);
        CHECK(fabsf(levelTestWrapDeg(out.surroundAzOffsetDeg - az0)) < 2e-3f);
        float relEl = out.surroundElevDeg, relAz = out.surroundAzOffsetDeg;

        in.triggerDown = 0;
        in.curSurroundAzOffsetDeg = relAz;
        in.curSurroundElevDeg = relEl;
        in.nowNs += 11000000LL;
        overlayStepDanmakuZoneDrag(&st, &in, &out);
        CHECK(out.saved == 1 && out.active == 0);
        CHECK(out.surroundElevDeg == relEl);
        CHECK(out.surroundAzOffsetDeg == relAz);

        cfg.surroundElevDeg = out.surroundElevDeg;
        cfg.surroundAzOffsetDeg = out.surroundAzOffsetDeg;
        cfg.surroundRadiusM = out.surroundRadiusM;
        OverlayDanmakuZoneLayout lay2;
        overlayResolveDanmakuZone(&cfg, &lay2);
        OverlaySurfaceGeom after;
        CHECK(overlayComputeSurroundSurfaceAtHeadYaw(anchor, screenPose, distM, 1, &lay2, 25.0f * deg2rad, &after) == 1);
        CHECK_NEAR(after.quadPose.position.x, before.quadPose.position.x, 1e-4f);
        CHECK_NEAR(after.quadPose.position.y, before.quadPose.position.y, 1e-4f);
        CHECK_NEAR(after.quadPose.position.z, before.quadPose.position.z, 1e-4f);
        CHECK_NEAR(after.centralAngle, before.centralAngle, 1e-5f);
        XrQuaternionf qa = after.axisPose.orientation, qb = before.axisPose.orientation;
        CHECK(fabsf(qa.x * qb.x + qa.y * qb.y + qa.z * qb.z + qa.w * qb.w) > 1.0f - 1e-5f);
    }

    // 7. Upgrade: a placement saved before the band followed the head (azimuth offset 35, e -28)
    //    keeps its meaning (the content window centre). Seen at its centre it is the same great
    //    circle as before, with its centre comment at the same place.
    {
        OverlayDanmakuZoneConfig cfg = mcfg;
        cfg.surroundElevDeg = -28.0f;
        cfg.surroundAzOffsetDeg = 35.0f;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        float cYaw = (screenYawDeg + 35.0f) * deg2rad;
        OverlaySurfaceGeom surf;
        CHECK(overlayComputeSurroundSurfaceAtHeadYaw(anchor, screenPose, distM, 1, &lay, cYaw, &surf) == 1);
        XrQuaternionf oldOri = quatNorm(quatMul(axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, cYaw),
                                                axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, -28.0f * deg2rad)));
        Vec3 nOld = quatRotate(oldOri, (Vec3){ 0.0f, 1.0f, 0.0f });
        Vec3 nNew = quatRotate(surf.axisPose.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });
        CHECK(vecDot(nOld, nNew) > 1.0f - 1e-6f);
        Vec3 cOld = quatRotate(oldOri, (Vec3){ 0.0f, 0.0f, -1.0f });
        Vec3 cNew = levelTestSurfaceDir(&surf, 0.5f, 0.5f);
        CHECK(vecDot(cOld, cNew) > 1.0f - 1e-6f);
        // The overlayComputeSurroundSurface wrapper is this surface (viewer facing the content)
        OverlaySurfaceGeom legacy;
        CHECK(overlayComputeSurroundSurface(anchor, screenPose, distM, 1, &lay, &legacy) == 1);
        CHECK_NEAR(legacy.centralAngle, surf.centralAngle, 1e-6f);
        CHECK_NEAR(legacy.quadPose.position.x, surf.quadPose.position.x, 1e-5f);
        CHECK_NEAR(legacy.quadPose.position.z, surf.quadPose.position.z, 1e-5f);
    }
}

// Item 3: with the screen pulled in to or inside the 1.5 m comfort floor (local
// playback now reaches 0.5 m) every overlay sits on the screen plane: no float,
// never behind it, nothing negative or NaN, and the surround band keeps its
// 0.8 m minimum radius
static void testNearScreenOverlaysSitOnTheScreenPlane(void) {
    const float dists[3] = { 0.5f, 1.0f, 1.5f };
    const int positions[2] = { DANMAKU_POS_CROSS, DANMAKU_POS_INSIDE };
    for (int i = 0; i < 3; i++) {
        float d = dists[i];
        CHECK(overlayMaxPhiAtDistDeg(d) == 0.0f);
        CHECK(overlayMaxFloatPctAtDist(d) == 0.0f);
        for (int p = 0; p < 2; p++) {
            // Auto float with strong 3D content in front, and a fixed 35 % float,
            // with the viewer at the screen distance and with it unknown
            for (int variant = 0; variant < 4; variant++) {
                int floatAuto = variant < 2;
                float viewer = (variant % 2) ? 0.0f : d;
                OverlayDepthLayers dl;
                overlayComputeDepthLayersPctForViewer(floatAuto ? 0.8f : 0.0f, floatAuto, 35.0f,
                                                      10.0f, d, viewer, positions[p], 0, &dl);
                CHECK(dl.clampedByDist == 1);
                CHECK(dl.farPct == 0.0f);
                CHECK(dl.midPct == 0.0f);
                CHECK(dl.nearPct == 0.0f);
                CHECK(dl.maxFloatPct == 0.0f);
                CHECK(dl.maxPhiDeg == 0.0f);
                CHECK_NEAR(dl.farDistM, d, 1e-6f);
                CHECK_NEAR(dl.midDistM, d, 1e-6f);
                CHECK_NEAR(dl.nearDistM, d, 1e-6f);
                CHECK(dl.farPhiDeg == 0.0f && dl.midPhiDeg == 0.0f && dl.nearPhiDeg == 0.0f);
                CHECK(isfinite(dl.appliedSpreadPct) && dl.appliedSpreadPct == 0.0f);
                CHECK(isfinite(dl.appliedDeltaDeg) && dl.appliedDeltaDeg == 0.0f);
            }
        }

        // Subtitles: on the screen plane, nothing popped out, for AI 3D, native
        // SBS and the stateless path alike
        SubtitleDepthTracker tr;
        float phi = -1.0f;
        float pop = -1.0f;
        subtitleDepthReset(&tr);
        float sd = subtitleDepthStep(&tr, 1, 1, STEREO_SRC_AUTO, 0.6f, 1u, 1, 6, 0, d, 0, 0.011f,
                                     &phi, &pop);
        sd = subtitleDepthStep(&tr, 1, 1, STEREO_SRC_AUTO, 0.6f, 2u, 1, 6, 0, d, 0, 0.25f, &phi,
                               &pop);
        CHECK_NEAR(sd, d, 1e-5f);
        CHECK(phi == 0.0f);
        CHECK(pop == 0.0f);
        subtitleDepthReset(&tr);
        sd = subtitleDepthStep(&tr, 2, 1, STEREO_SRC_SBS, 0.0f, 0u, 1, 0, 0, d, 0, 0.011f, &phi,
                               &pop);
        CHECK_NEAR(sd, d, 1e-5f);
        CHECK(phi == 0.0f && pop == 0.0f);
        sd = subtitleDepthStep(NULL, 3, 1, STEREO_SRC_AUTO, 0.9f, 0u, 1, 0, 0, d, 0, 0.011f, &phi,
                               &pop);
        CHECK_NEAR(sd, d, 1e-5f);
        CHECK(phi == 0.0f && pop == 0.0f);
    }

    // Past the floor the overlays float again
    CHECK(overlayMaxPhiAtDistDeg(2.0f) > 0.0f);
    CHECK(overlayMaxFloatPctAtDist(2.0f) > 0.0f);
    OverlayDepthLayers at2;
    overlayComputeDepthLayersPctForViewer(0.0f, 0, 35.0f, 10.0f, 2.0f, 2.0f, DANMAKU_POS_CROSS, 0,
                                          &at2);
    CHECK(at2.nearPct > 0.0f);
    CHECK(at2.nearDistM < 2.0f && at2.nearDistM >= OVERLAY_MIN_EYE_DIST_M - 1e-3f);

    // A distance that is not a number floats nothing rather than NaN
    CHECK(overlayMaxPhiAtDistDeg(NAN) == 0.0f);
    CHECK(overlayMaxFloatPctAtDist(NAN) == 0.0f);

    // Strips keep the angular layout they had at 1.2 m below it (3/1.2 = 2.5
    // was already the cap), and the surround band keeps its 0.8 m radius
    CHECK_NEAR(overlayStripDistanceScale(0.5f), 2.5f, 1e-6f);
    CHECK_NEAR(overlayStripDistanceScale(1.2f), 2.5f, 1e-6f);
    CHECK_NEAR(overlayStripDistanceScale(3.0f), 1.0f, 1e-6f);
    CHECK_NEAR(overlaySurroundRadiusM(0.5f), OVERLAY_SURROUND_RADIUS_MIN_M, 1e-6f);
    CHECK_NEAR(overlaySurroundRadiusM(1.0f), OVERLAY_SURROUND_RADIUS_MIN_M, 1e-6f);
    CHECK_NEAR(overlaySurroundRadiusM(1.2f), OVERLAY_SURROUND_RADIUS_MIN_M, 1e-6f);
    OverlayDepthLayers sur;
    overlayComputeDepthLayersPctForViewer(0.0f, 1, 20.0f, 10.0f, 0.5f, 0.5f, DANMAKU_POS_SURROUND, 0,
                                          &sur);
    CHECK_NEAR(sur.farDistM, OVERLAY_SURROUND_RADIUS_MIN_M, 1e-6f);
    CHECK_NEAR(sur.nearDistM, OVERLAY_SURROUND_RADIUS_MIN_M, 1e-6f);
    CHECK(sur.nearPct == 0.0f);
}

// B4 / pole: exact image of a surround band (double precision, independent of xr_overlay.c's
// own maths): the band's midline tilt where it crosses the gaze column, seen from an eye at E
typedef struct { double x, y, z; } B4V;
#define B4_DEG2RAD ((float)M_PI / 180.0f)
#define B4_RAD2DEG (180.0f / (float)M_PI)
static B4V b4Rot(XrQuaternionf q, B4V v) {
    double qw = q.w, qx = q.x, qy = q.y, qz = q.z;
    double tx = 2.0 * (qy * v.z - qz * v.y), ty = 2.0 * (qz * v.x - qx * v.z),
           tz = 2.0 * (qx * v.y - qy * v.x);
    B4V r = { v.x + qw * tx + (qy * tz - qz * ty), v.y + qw * ty + (qz * tx - qx * tz),
              v.z + qw * tz + (qx * ty - qy * tx) };
    return r;
}
static B4V b4CylPoint(const OverlaySurfaceGeom* s, double ang, double y) {
    B4V loc = { -s->radius * sin(ang), y, -s->radius * cos(ang) };
    B4V w = b4Rot(s->axisPose.orientation, loc);
    B4V r = { w.x + s->axisPose.position.x, w.y + s->axisPose.position.y,
              w.z + s->axisPose.position.z };
    return r;
}
static int b4Img(B4V e, XrQuaternionf head, B4V p, double* ix, double* iy) {
    XrQuaternionf inv = { -head.x, -head.y, -head.z, head.w };
    B4V d = { p.x - e.x, p.y - e.y, p.z - e.z };
    B4V c = b4Rot(inv, d);
    if (c.z > -1e-6) return 0;
    *ix = c.x / -c.z;
    *iy = c.y / -c.z;
    return 1;
}
// Tilt (deg) of the band midline at the image column x = 0, the crossing nearest the gaze
static int b4GazeTilt(const OverlaySurfaceGeom* s, B4V e, XrQuaternionf head, double* outTilt,
                      double* outIyDeg) {
    const int n = 2000;
    double c0 = -0.5 * s->centralAngle, c1 = 0.5 * s->centralAngle;
    double pa = 0.0, px = NAN, bestIy = 1e9;
    int found = 0;
    for (int i = 0; i <= n; i++) {
        double a = c0 + (c1 - c0) * i / n, ix, iy;
        if (!b4Img(e, head, b4CylPoint(s, a, 0.0), &ix, &iy)) { px = NAN; continue; }
        if (!isnan(px) && px * ix <= 0.0 && fabs(ix - px) < 1.0) {
            double aa = pa + (a - pa) * (0.0 - px) / (ix - px);
            double h = 1e-5, x0, y0, x1, y1;
            if (b4Img(e, head, b4CylPoint(s, aa - h, 0.0), &x0, &y0)
                && b4Img(e, head, b4CylPoint(s, aa + h, 0.0), &x1, &y1)) {
                double qy = 0.5 * (y0 + y1);
                if (fabs(qy) < fabs(bestIy)) {
                    double t = atan2(y1 - y0, x1 - x0) * 180.0 / M_PI;
                    while (t > 90.0) t -= 180.0;
                    while (t <= -90.0) t += 180.0;
                    bestIy = qy;
                    *outTilt = t;
                    found = 1;
                }
            }
        }
        pa = a;
        px = ix;
    }
    if (found) *outIyDeg = atan(bestIy) * 180.0 / M_PI;
    return found;
}
static XrQuaternionf b4Head(float yawDeg, float pitchDeg, float rollDeg) {
    return quatNorm(quatMul(quatMul(
            axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, yawDeg * B4_DEG2RAD),
            axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, pitchDeg * B4_DEG2RAD)),
            axisAngleQuat((Vec3){ 0.0f, 0.0f, 1.0f }, rollDeg * B4_DEG2RAD)));
}
static void b4Layout(OverlayDanmakuZoneLayout* l, float e, float radius) {
    memset(l, 0, sizeof(*l));
    l->effectivePos = DANMAKU_POS_SURROUND;
    l->widthDeg = 150.0f;
    l->topElevDeg = e + 4.0f;
    l->botElevDeg = e - 4.0f;
    l->heightDeg = 8.0f;
    l->surroundManual = 1;
    l->surroundRadiusM = radius;
    l->texMarginV = 1.0f / 10.0f;
    l->texW = 2048;
    l->texH = 256;
}

// B4: off the anchor the band is level where the gaze column crosses it (before, levelled at
// the head's heading, it tilted there 1.4 deg 0.2 m off a 0.8 m sphere and 13.5 deg 0.5 m off);
// with the head at the anchor it is the heading. Pole NIT: the yaw is roll-free up to 80 deg
// of pitch (before 8.4 deg at roll 10, pitch 80) and continuous through straight up / down
// (before it flipped 180 deg at pitch 104.6), from orientation alone.
static void testBandLevelAtGazeAndThroughPole(void) {
    XrPosef scr;
    memset(&scr, 0, sizeof(scr));
    scr.orientation.w = 1.0f;
    scr.position.z = -3.0f;
    Vec3 anchor = { 0.0f, 0.0f, 0.0f };
    const float offs[4] = { 0.1f, 0.2f, 0.3f, 0.5f };
    const float radii[5] = { 0.8f, 1.2f, 1.8f, 3.0f, 6.0f };
    const float elevs[4] = { -50.0f, -28.0f, 0.0f, 40.0f };
    const B4V dirs[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 },
                          { 0, 0, -1 } };
    double before[4][5], after[4][5], maxDev[4];
    int measured = 0;
    for (int io = 0; io < 4; io++) {
        maxDev[io] = 0.0;
        for (int ir = 0; ir < 5; ir++) {
            before[io][ir] = 0.0;
            after[io][ir] = 0.0;
            for (int ie = 0; ie < 4; ie++) {
                OverlayDanmakuZoneLayout lay;
                b4Layout(&lay, elevs[ie], radii[ir]);
                for (int yaw = 0; yaw < 360; yaw += 30) {
                    for (int d = 0; d < 6; d++) {
                        B4V e = { dirs[d].x * offs[io], dirs[d].y * offs[io], dirs[d].z * offs[io] };
                        Vec3 ef = { (float)e.x, (float)e.y, (float)e.z };
                        XrQuaternionf head = b4Head((float)yaw, elevs[ie], 0.0f);
                        int ok = 0;
                        float h = overlaySurroundStepHeadYaw(head, 0.0f, 0, &ok);
                        float psi = overlaySurroundStepLevelYaw(head, ef, anchor, &lay, 3.0f, 0.0f, 0, &ok);
                        CHECK(ok == 1);
                        double dev = fabs(levelTestWrapDeg((psi - h) * B4_RAD2DEG));
                        if (dev > maxDev[io]) maxDev[io] = dev;
                        for (int k = 0; k < 2; k++) {
                            OverlaySurfaceGeom sg;
                            if (!overlayComputeSurroundSurfaceAtHeadYaw(anchor, scr, 3.0f, 1, &lay,
                                                                        k ? psi : h, &sg)) continue;
                            double t = 0.0, iy = 0.0;
                            if (!b4GazeTilt(&sg, e, head, &t, &iy) || fabs(iy) > 40.0) continue;
                            double* slot = k ? &after[io][ir] : &before[io][ir];
                            if (fabs(t) > *slot) *slot = fabs(t);
                            measured++;
                        }
                    }
                }
            }
        }
    }
    CHECK(measured > 4000);
    // before: the reviewer's numbers
    CHECK(before[1][0] > 1.3 && before[3][0] > 13.0);
    for (int io = 0; io < 4; io++) {
        for (int ir = 0; ir < 5; ir++) {
            if (io == 3 && ir == 0) {
                // 0.5 m off a 0.8 m sphere is 0.625 of it, most of the way through the fade back
                // to the heading (0.50..0.65), which leaves the level wOff = 0.074 of its say: the
                // tilt is the heading's (13.54 deg) less that share of it, 12.54. Measured 12.57,
                // the tilt not being quite linear in the yaw; the 0.15 deg allowed is what a
                // change of 0.011 in the share would move it, so the share is what is pinned.
                // 1.5 deg with the old 0.63..0.65, which turned the yaw up to 17 deg per cm of
                // walking
                double x = (0.625 - OVERLAY_SURROUND_LEVEL_OFFSET_FADE_FROM)
                        / (OVERLAY_SURROUND_LEVEL_OFFSET_FADE_TO - OVERLAY_SURROUND_LEVEL_OFFSET_FADE_FROM);
                double wOff = 1.0 - x * x * (3.0 - 2.0 * x);
                CHECK(wOff > 0.07 && wOff < 0.08);
                CHECK_NEAR(after[io][ir], before[io][ir] * (1.0 - wOff), 0.15);
            }
            else {
                CHECK(after[io][ir] < 0.05);
            }
            CHECK(after[io][ir] <= before[io][ir] + 1e-3);
        }
    }
    printf("  band level at the gaze: 0.5 m off a 0.8 m sphere %.3f deg (heading %.3f)\n",
           after[3][0], before[3][0]);
    // It stays near the heading (the band's top/bottom still where the viewer faces)
    CHECK(maxDev[0] < 1.0 && maxDev[1] < 3.0 && maxDev[2] < 6.0 && maxDev[3] < 20.0);

    // With the head at the anchor, or no usable position, it is the heading
    {
        OverlayDanmakuZoneLayout lay;
        b4Layout(&lay, -28.0f, 1.2f);
        for (int yaw = -180; yaw < 180; yaw += 20) {
            for (int p = -60; p <= 60; p += 20) {
                XrQuaternionf head = b4Head((float)yaw, (float)p, 7.0f);
                int ok = 0;
                float h = overlaySurroundStepHeadYaw(head, 0.0f, 0, &ok);
                float a = overlaySurroundStepLevelYaw(head, anchor, anchor, &lay, 3.0f, 0.0f, 0, &ok);
                Vec3 nanPos = { NAN, 0.0f, 0.0f };
                float b = overlaySurroundStepLevelYaw(head, nanPos, anchor, &lay, 3.0f, 0.0f, 0, &ok);
                CHECK(ok == 1);
                CHECK(fabsf(levelTestWrapDeg((a - h) * B4_RAD2DEG)) < 1e-3f);
                CHECK(fabsf(levelTestWrapDeg((b - h) * B4_RAD2DEG)) < 1e-3f);
            }
        }
        // Sway of 1 mm moves psi less than the deadband: it is held exactly
        XrQuaternionf head = b4Head(25.0f, -20.0f, 0.0f);
        Vec3 p0 = { 0.2f, 0.0f, -0.1f };
        Vec3 p1 = { 0.201f, 0.0005f, -0.1f };
        int ok = 0;
        float y0 = overlaySurroundStepLevelYaw(head, p0, anchor, &lay, 3.0f, 0.0f, 0, &ok);
        CHECK(overlaySurroundStepLevelYaw(head, p1, anchor, &lay, 3.0f, y0, 1, &ok) == y0);
        // Nothing usable from tracking: the previous yaw is held
        XrQuaternionf lost = { NAN, NAN, NAN, NAN };
        CHECK(overlaySurroundStepLevelYaw(lost, p0, anchor, &lay, 3.0f, y0, 1, &ok) == y0 && ok == 1);
        // NIT: an all-zero orientation (an unset pose) is no heading either (before: ok, yaw 0)
        XrQuaternionf zero = { 0.0f, 0.0f, 0.0f, 0.0f };
        ok = 1;
        overlaySurroundStepLevelYaw(zero, p0, anchor, &lay, 3.0f, 0.0f, 0, &ok);
        CHECK(ok == 0);
        ok = 1;
        overlaySurroundStepHeadYaw(zero, 0.0f, 0, &ok);
        CHECK(ok == 0);
        CHECK(overlaySurroundStepLevelYaw(zero, p0, anchor, &lay, 3.0f, y0, 1, &ok) == y0 && ok == 1);
        CHECK(overlaySurroundStepHeadYaw(zero, y0, 1, &ok) == y0 && ok == 1);
        // A scaled orientation is the same orientation
        XrQuaternionf hs = { 2.0f * head.x, 2.0f * head.y, 2.0f * head.z, 2.0f * head.w };
        float ys = overlaySurroundStepLevelYaw(hs, p0, anchor, &lay, 3.0f, 0.0f, 0, &ok);
        CHECK(ok == 1 && fabsf(levelTestWrapDeg((ys - y0) * B4_RAD2DEG)) < 1e-3f);
    }

    // NIT: the head far off the anchor (no re-anchor), up to the sphere itself: from 0.65 of the
    // radius levelling tilted the band at the gaze worse than the heading (0.6 m off a 0.8 m
    // sphere 50 deg against 25); it now fades to the heading there, and at no offset does any
    // gaze see the band tilt more than with the heading. NIT: the fade over 0.50..0.65 turns
    // the yaw back at most 1.5 deg per cm of head offset (over 0.63..0.65: 17 deg per cm, the
    // band tilting 5..8 deg within ~80 ms of walking)
    {
        const float radii2[2] = { 0.8f, 1.8f };
        int compared = 0, worse = 0, notHeading = 0;
        for (int ik = 0; ik <= 24; ik++) {
            float k = ik < 10 ? 0.48f + 0.02f * (float)ik : 0.70f + 0.02f * (float)(ik - 10);
            for (int ir = 0; ir < 2; ir++) {
                for (int ie = 0; ie < 4; ie++) {
                    OverlayDanmakuZoneLayout lay;
                    b4Layout(&lay, elevs[ie], radii2[ir]);
                    float off = k * radii2[ir];
                    for (int yaw = 0; yaw < 360; yaw += 60) {
                        for (int d = 0; d < 6; d++) {
                            B4V e = { dirs[d].x * off, dirs[d].y * off, dirs[d].z * off };
                            Vec3 ef = { (float)e.x, (float)e.y, (float)e.z };
                            XrQuaternionf head = b4Head((float)yaw, elevs[ie], 0.0f);
                            int ok = 0;
                            float h = overlaySurroundStepHeadYaw(head, 0.0f, 0, &ok);
                            float psi = overlaySurroundStepLevelYaw(head, ef, anchor, &lay, 3.0f,
                                                                    0.0f, 0, &ok);
                            CHECK(ok == 1);
                            if (k >= OVERLAY_SURROUND_LEVEL_OFFSET_FADE_TO && psi != h) notHeading++;
                            double t2[2] = { 0.0, 0.0 };
                            int got = 0;
                            for (int kk = 0; kk < 2; kk++) {
                                OverlaySurfaceGeom sg;
                                double t = 0.0, iy = 0.0;
                                if (overlayComputeSurroundSurfaceAtHeadYaw(anchor, scr, 3.0f, 1, &lay,
                                                                           kk ? psi : h, &sg)
                                    && b4GazeTilt(&sg, e, head, &t, &iy) && fabs(iy) <= 40.0) {
                                    t2[kk] = fabs(t);
                                    got++;
                                }
                            }
                            if (got == 2) {
                                compared++;
                                if (t2[1] > t2[0] + 0.05) worse++;
                            }
                        }
                    }
                }
            }
        }
        CHECK(compared > 1000);
        CHECK(worse == 0);
        CHECK(notHeading == 0);
        // How fast the yaw goes back to the heading as the head moves out through the fade: the
        // most it turns per cm of head offset
        float steep = 0.0f;
        for (int ir = 0; ir < 2; ir++) {
            for (int ie = 0; ie < 4; ie++) {
                OverlayDanmakuZoneLayout lay;
                b4Layout(&lay, elevs[ie], radii2[ir]);
                for (int yaw = 0; yaw < 360; yaw += 60) {
                    for (int d = 0; d < 6; d++) {
                        XrQuaternionf head = b4Head((float)yaw, elevs[ie], 0.0f);
                        float prev = 0.0f;
                        for (int ik = 0; ik <= 120; ik++) {
                            float off = (0.40f + 0.0025f * (float)ik) * radii2[ir];
                            Vec3 ef = { (float)dirs[d].x * off, (float)dirs[d].y * off,
                                        (float)dirs[d].z * off };
                            int ok = 0;
                            float psi = overlaySurroundStepLevelYaw(head, ef, anchor, &lay, 3.0f,
                                                                    0.0f, 0, &ok);
                            float dpsi = fabsf(levelTestWrapDeg((psi - prev) * B4_RAD2DEG));
                            float perCm = dpsi / (0.0025f * radii2[ir] * 100.0f);
                            if (ik > 0 && perCm > steep) steep = perCm;
                            prev = psi;
                        }
                    }
                }
            }
        }
        printf("  level yaw back to the heading through the fade: at most %.2f deg per cm of head offset\n",
               steep);
        CHECK(steep < 2.0f);
    }

    // Pole: roll-free to 80 deg of pitch, continuous through the pole, exact without roll
    {
        for (int p = 60; p <= 80; p += 2) {
            for (int r = -20; r <= 20; r += 10) {
                int ok = 0;
                float y = overlaySurroundStepHeadYaw(b4Head(30.0f, (float)p, (float)r), 0.0f, 0, &ok);
                CHECK(fabsf(levelTestWrapDeg(y * B4_RAD2DEG - 30.0f)) < 0.01f);
                y = overlaySurroundStepHeadYaw(b4Head(30.0f, (float)-p, (float)r), 0.0f, 0, &ok);
                CHECK(fabsf(levelTestWrapDeg(y * B4_RAD2DEG - 30.0f)) < 0.01f);
            }
        }
        for (int ir = 0; ir < 2; ir++) {
            float roll = ir ? 10.0f : 0.0f;
            OverlayDanmakuZoneLayout lay;
            b4Layout(&lay, -28.0f, 1.2f);
            for (int which = 0; which < 2; which++) {
                float prev = 0.0f, maxStep = 0.0f, maxErr = 0.0f;
                int prevValid = 0;
                for (int i = 0; i <= 4800; i++) {
                    float p = -120.0f + 0.05f * (float)i;
                    XrQuaternionf head = b4Head(30.0f, p, roll);
                    Vec3 pos = { 0.2f, 0.05f, -0.1f };
                    int valid = 0;
                    float y = which ? overlaySurroundStepLevelYaw(head, pos, anchor, &lay, 3.0f, prev,
                                                                  prevValid, &valid)
                                    : overlaySurroundStepHeadYaw(head, prev, prevValid, &valid);
                    CHECK(valid == 1);
                    if (i > 0) {
                        float st = fabsf(levelTestWrapDeg((y - prev) * B4_RAD2DEG));
                        if (st > maxStep) maxStep = st;
                    }
                    float er = fabsf(levelTestWrapDeg(y * B4_RAD2DEG - 30.0f));
                    if (er > maxErr) maxErr = er;
                    prev = y;
                    prevValid = valid;
                }
                CHECK(maxStep < 0.2f);
                if (!which && roll == 0.0f) CHECK(maxErr < 1e-3f);
                if (!which && roll != 0.0f) CHECK(maxErr < roll + 0.1f);
            }
        }
    }
}

// B3: where a manual band levelled at head yaw psi crosses a flat screen at -dRef in front
// of the anchor: the highest point of its top edge on the screen, densely sampled in double
// (independent of overlay's own sampling), as screen-relative degrees
static int b3DrawnTopOnFlatScreen(double psi, double e, double halfH, double winW, double W,
                                  double dRef, double* outTop) {
    double ce = cos(e);
    double aL = -psi + winW / 2.0, aR = -psi - winW / 2.0;
    double thL = atan2(sin(aL) * ce, cos(aL));
    double thR = atan2(sin(aR) * ce, cos(aR));
    int any = 0;
    double top = -90.0;
    for (int i = 0; i <= 20000; i++) {
        double th = thR + (thL - thR) * i / 20000.0;
        // Band frame: yaw psi then pitch e; the edge at band angle th, halfH up
        double ux = -cos(halfH) * sin(th), uy = sin(halfH), uz = -cos(halfH) * cos(th);
        // Pitch about +x by e, then yaw about +y by psi
        double py = uy * cos(e) - uz * sin(e);
        double pz = uy * sin(e) + uz * cos(e);
        double px = ux;
        double wx = px * cos(psi) + pz * sin(psi);
        double wz = -px * sin(psi) + pz * cos(psi);
        double wy = py;
        if (wz > -1e-6) continue;
        double t = -dRef / wz;
        double hx = wx * t, hy = wy * t;
        if (fabs(hx) > W / 2.0) continue;
        double rel = atan2(hy, dRef) * 180.0 / M_PI;
        if (rel > top) top = rel;
        any = 1;
    }
    *outTop = top;
    return any;
}

// S2: the band levelled at head yaw psi as drawn on a screen straight ahead at -dRef (flat, or
// a cylinder of radius R about the anchor's vertical), densely sampled in double independently
// of overlay's own sampling: the highest and lowest point of either edge, screen-relative
// degrees, counting only what a head looking along psi has within viewHalf (rad; < 0: all)
static int s2DrawnBand(double psi, double e, double halfH, double winW, double W, double R,
                       int curved, double dRef, double viewHalf, double* outTop, double* outBot) {
    double ce = cos(e);
    double aL = -psi + winW / 2.0, aR = -psi - winW / 2.0;
    double thL = atan2(sin(aL) * ce, cos(aL));
    double thR = atan2(sin(aR) * ce, cos(aR));
    double half = curved ? 0.5 * W / R : 0.0;
    int any = 0;
    double top = -90.0, bot = 90.0;
    for (int pi = 0; pi < 2; pi++) {
        double ph = pi ? -halfH : halfH;
        for (int i = 0; i <= 12000; i++) {
            double th = thR + (thL - thR) * i / 12000.0;
            double ux = -cos(ph) * sin(th), uy = sin(ph), uz = -cos(ph) * cos(th);
            double py = uy * cos(e) - uz * sin(e);
            double pz = uy * sin(e) + uz * cos(e);
            double wx = ux * cos(psi) + pz * sin(psi);
            double wz = -ux * sin(psi) + pz * cos(psi);
            double wy = py;
            if (viewHalf >= 0.0) {
                double az = atan2(-wx, -wz) - psi;
                while (az > M_PI) az -= 2.0 * M_PI;
                while (az <= -M_PI) az += 2.0 * M_PI;
                if (fabs(az) > viewHalf) continue;
            }
            // Screen frame: the screen centre at the origin, the anchor at +dRef
            double hy = 0.0;
            if (curved) {
                double oz = dRef - R;
                double a = wx * wx + wz * wz, b = 2.0 * oz * wz, c = oz * oz - R * R;
                double disc = b * b - 4.0 * a * c;
                if (a < 1e-12 || disc < 0.0) continue;
                double t = (-b + sqrt(disc)) / (2.0 * a);
                double hx = t * wx, hz = dRef + t * wz;
                if (t <= 0.05 || R - hz <= 0.0 || fabs(atan2(hx, R - hz)) > half) continue;
                hy = t * wy;
            }
            else {
                if (wz > -1e-9) continue;
                double t = dRef / -wz;
                if (fabs(wx * t) > W / 2.0) continue;
                hy = wy * t;
            }
            double rel = atan2(hy, dRef) * 180.0 / M_PI;
            if (rel > top) top = rel;
            if (rel < bot) bot = rel;
            any = 1;
        }
    }
    *outTop = top;
    *outBot = bot;
    return any;
}

typedef struct {
    float S, V, W, H, R;
    int curved;
    XrPosef sp;
} S2Screen;

// The renderer's screen at 3 m (screenPlacementForLocal; a curved one about the anchor), its
// height the width times the aspect and its vertical angle as drawn (overlayPictureVFovDeg)
static void s2Screen(S2Screen* sc, float S, int curved) {
    memset(sc, 0, sizeof(*sc));
    float w = 0.0f, r = 0.0f;
    screenPlacementForLocal(S, 3.0f, curved ? 1.0f : 0.0f, 1, &w, &r);
    sc->curved = curved;
    sc->R = curved ? r : 0.0f;
    sc->W = w;
    sc->H = w * 9.0f / 16.0f;
    sc->S = screenFovFromPlacement(w, 3.0f, sc->R, curved);
    sc->V = overlayPictureVFovDeg(sc->S, 9.0f / 16.0f, w, sc->R, curved, 3.0f);
    sc->sp.orientation.w = 1.0f;
    sc->sp.position.z = -3.0f;
}

static void s2Band(const S2Screen* sc, float elev, OverlayDanmakuZoneLayout* L) {
    OverlayDanmakuZoneConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.requestedPos = DANMAKU_POS_SURROUND;
    cfg.screenFovDeg = sc->S;
    cfg.screenVFovDeg = sc->V;
    cfg.screenDistM = 3.0f;
    cfg.cylinderSupported = 1;
    cfg.fontDeg = 1.4f;
    cfg.requestedRows = 3;
    cfg.surroundManual = 1;
    cfg.surroundElevDeg = elev;
    cfg.surroundRadiusM = 1.8f;
    overlayResolveDanmakuZone(&cfg, L);
}

// A double quaternion for the general-pose reference below
typedef struct { double w, x, y, z; } S2Q;
static S2Q s2qAxis(double ax, double ay, double az, double a) {
    S2Q q = { cos(0.5 * a), ax * sin(0.5 * a), ay * sin(0.5 * a), az * sin(0.5 * a) };
    return q;
}
static S2Q s2qMul(S2Q a, S2Q b) {
    S2Q q = { a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
              a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
              a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
              a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w };
    return q;
}
static void s2qRot(S2Q q, const double v[3], double out[3]) {
    double tx = 2.0 * (q.y * v[2] - q.z * v[1]);
    double ty = 2.0 * (q.z * v[0] - q.x * v[2]);
    double tz = 2.0 * (q.x * v[1] - q.y * v[0]);
    out[0] = v[0] + q.w * tx + (q.y * tz - q.z * ty);
    out[1] = v[1] + q.w * ty + (q.z * tx - q.x * tz);
    out[2] = v[2] + q.w * tz + (q.x * ty - q.y * tx);
}

// What the footprint is grown by either way for a head up to OVERLAY_SURROUND_AVOID_HEAD_SHIFT_M
// off the anchor: atan(s / rB) - atan(s / D)
static double s2HeadShiftMarginDeg(const OverlayDanmakuZoneLayout* L, double dRef) {
    double rB = L->surroundRadiusM;
    if (rB < OVERLAY_SURROUND_DRAG_MIN_RADIUS_M) rB = OVERLAY_SURROUND_DRAG_MIN_RADIUS_M;
    if (rB > OVERLAY_SURROUND_DRAG_MAX_RADIUS_M) rB = OVERLAY_SURROUND_DRAG_MAX_RADIUS_M;
    double sh = OVERLAY_SURROUND_AVOID_HEAD_SHIFT_M;
    return fabs(atan(sh / rB) - atan(sh / dRef)) * 180.0 / M_PI;
}

// The renderer's frame for a below-screen subtitle: the avoidance, then the placement under (or
// away from) the band with last frame's state, then the drawn place
static void s2Frame(OverlayDanmakuAvoidanceCache* c, const OverlayDanmakuZoneLayout* L,
                    const S2Screen* sc, int* ioState, OverlaySubtitleSlotEase* ease, float dt,
                    OverlaySubtitlePlacementLayout* outSolved,
                    OverlaySubtitlePlacementLayout* outDrawn) {
    Vec3 anchor = { 0.0f, 0.0f, 0.0f };
    OverlaySubtitlePlacementConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.posMode = SUBTITLE_POS_BELOW;
    cfg.active = 1;
    cfg.visible = 1;
    cfg.screenFovDeg = sc->S;
    cfg.screenVFovDeg = sc->V;
    cfg.screenDistM = 3.0f;
    cfg.contentHeightFrac = 0.38f;
    cfg.reserveHeightFrac = 0.5f;
    OverlaySubtitlePlacementLayout lay;
    overlayResolveSubtitleBelowPlacement(&cfg, &lay);
    OverlayDanmakuAvoidance av;
    overlayComputeDanmakuAvoidanceInputsForScreenCached(c, 1, L, lay.placedBelow, lay.slotBotElevDeg,
                                                        anchor, sc->sp, sc->W, sc->H, sc->R,
                                                        sc->curved, 3.0f, sc->S, sc->V, 0.0f,
                                                        0.0f, &av);
    if (av.belowSubOccActive) {
        cfg.belowDanmakuOccActive = 1;
        cfg.belowDanmakuOccTopRelDeg = av.belowSubOccTopRelDeg;
        cfg.belowDanmakuOccBotRelDeg = av.belowSubOccBotRelDeg;
        cfg.prevBelowDanmakuAvoid = *ioState;
        if (av.active && av.effectivePos == DANMAKU_POS_ABOVE) {
            cfg.aboveDanmakuActive = 1;
            cfg.aboveDanmakuTopElevDeg = av.topElevDeg;
        }
        overlayResolveSubtitleBelowPlacement(&cfg, &lay);
        *ioState = lay.belowDanmakuAvoidState;
    }
    else {
        *ioState = 0;
    }
    *outSolved = lay;
    *outDrawn = lay;
    overlaySubtitleSlotEaseStep(ease, sc->V, dt, outDrawn);
}

// S2+3: the renderer's frame for a below-screen subtitle on a world screen under a manual band
// that follows the head, down to the surface it submits (xr_layers.c: the avoidance, the placement
// and its re-resolve, then addSubtitleLayer: the slot path as eased, or for T8's fallbackInside
// the in-picture path at the user's position, never lifted for the band, cropped to the content),
// and the band as drawn (its cylinder at the yaw it is levelled at for the head) from an eye
// anywhere
typedef struct {
    XrPosef sp;
    float W, H, R;
    int curved;
    float dist, fov, vfov, ec, pitch;
    OverlayDanmakuZoneLayout L;
    OverlayDanmakuAvoidanceCache cache;
    OverlayDanmakuAvoidance av;
    int state;
    OverlaySubtitleSlotEase ease;
    SubtitleAvoidanceState inPic;
    OverlaySubtitlePlacementLayout lay;
    OverlaySurfaceGeom surf;
    float contentFrac;   // the part of the surface from its top the text is in
} S3World;

static void s3Init(S3World* w, const S2Screen* sc, const OverlayDanmakuZoneLayout* L) {
    memset(w, 0, sizeof(*w));
    w->sp = sc->sp;
    w->W = sc->W;
    w->H = sc->H;
    w->R = sc->R;
    w->curved = sc->curved;
    w->dist = 3.0f;
    w->fov = sc->S;
    w->vfov = sc->V;
    w->L = *L;
    overlayDanmakuAvoidanceCacheInit(&w->cache);
    overlaySubtitleSlotEaseReset(&w->ease);
    subtitleAvoidanceReset(&w->inPic);
}

static void s3Frame(S3World* w, float dt) {
    Vec3 anchor = { 0.0f, 0.0f, 0.0f };
    OverlaySubtitlePlacementConfig c;
    memset(&c, 0, sizeof(c));
    c.posMode = SUBTITLE_POS_BELOW;
    c.active = 1;
    c.visible = 1;
    c.screenFovDeg = w->fov;
    c.screenVFovDeg = w->vfov;
    c.screenCenterElevDeg = w->ec;
    c.screenPitchDeg = w->pitch;
    c.screenDistM = w->dist;
    c.contentHeightFrac = 0.38f;
    c.reserveHeightFrac = 0.38f;
    c.inPicturePosDeg = 2.0f;
    OverlaySubtitlePlacementLayout sl;
    overlayResolveSubtitleBelowPlacement(&c, &sl);
    overlayDanmakuAvoidanceCacheSetBandFollowsHead(&w->cache, 1);
    overlayComputeDanmakuAvoidanceInputsForScreenCached(&w->cache, 1, &w->L, sl.placedBelow,
                                                        sl.slotBotElevDeg, anchor, w->sp, w->W,
                                                        w->H, w->R, w->curved, w->dist, w->fov,
                                                        w->vfov, w->ec, w->pitch, &w->av);
    int need = 0;
    if (w->av.belowSubOccActive) {
        c.belowDanmakuOccActive = 1;
        c.belowDanmakuOccTopRelDeg = w->av.belowSubOccTopRelDeg;
        c.belowDanmakuOccBotRelDeg = w->av.belowSubOccBotRelDeg;
        c.prevBelowDanmakuAvoid = w->state;
        need = 1;
    }
    else {
        w->state = 0;
    }
    if (w->av.active && w->av.effectivePos == DANMAKU_POS_ABOVE) {
        c.aboveDanmakuActive = 1;
        c.aboveDanmakuTopElevDeg = w->av.topElevDeg;
        if (sl.fallbackAbove || c.belowDanmakuOccActive) need = 1;
    }
    if (need) {
        overlayResolveSubtitleBelowPlacement(&c, &sl);
        w->state = sl.belowDanmakuAvoidState;
        overlayComputeDanmakuAvoidanceInputsForScreenCached(&w->cache, 1, &w->L,
                                                            sl.placedBelow ? 1 : 0,
                                                            sl.slotBotElevDeg, anchor, w->sp,
                                                            w->W, w->H, w->R, w->curved, w->dist,
                                                            w->fov, w->vfov, w->ec, w->pitch,
                                                            &w->av);
    }
    w->lay = sl;
    if (sl.fallbackInside) {
        overlaySubtitleSlotEaseReset(&w->ease);
        // No pinned palette here, and a band is not an occluder: the comments give way instead
        int occ = 0;
        float occTop = -90.0f;
        float occBot = -90.0f;
        int offY = 0, extH = SUBTITLE_TEX_H;
        overlayComputeSubtitleFallbackInsideRect(0.38f, &offY, &extH);
        float boxH = 1.0f, pos = 2.0f;
        overlaySubtitleInsideBox(w->fov, w->vfov, 9.0f / 16.0f, w->W, w->R, w->curved, w->dist,
                                 extH, 2.0f, &boxH, &pos);
        float vTop = 0.72f, vBot = 0.96f;
        overlayStepSubtitlePlacement(&w->inPic, w->fov, w->vfov, w->ec, pos, boxH, occ, occTop,
                                     occBot, occ, dt, &vTop, &vBot, NULL);
        overlayComputeSurface(w->sp, w->W, w->H, w->R, w->curved, 1, 0, OVERLAY_CURVE_FOLLOW,
                              0.0f, w->dist, vTop, vBot, 0.0f, &w->surf);
        overlayScaleSubtitleSurfaceBottomAnchored(w->sp, &w->surf,
                                                  screenSubtitlePhysicalScale(w->fov, w->dist));
        w->contentFrac = 1.0f;
    }
    else {
        overlaySubtitleSlotEaseStep(&w->ease, w->vfov, dt, &sl);
        overlayComputeSubtitlePlaneSurface(w->sp, w->W, w->H, w->R, w->curved, 1, 0, w->dist,
                                           &sl, &w->surf);
        w->contentFrac = sl.contentHeightFrac > 0.01f ? sl.contentHeightFrac : 0.38f;
    }
}

static S2Q s3qOf(XrQuaternionf q) {
    S2Q r = { q.w, q.x, q.y, q.z };
    return r;
}
static S2Q s3qInv(S2Q q) {
    S2Q r = { q.w, -q.x, -q.y, -q.z };
    return r;
}

// The surface's own frame: its pose, half its across extent (m, or rad on a cylinder), its height
static void s3SurfFrame(const OverlaySurfaceGeom* g, double pos[3], S2Q* q, double* halfAcross,
                        double* height) {
    const XrPosef* p = g->useCylinder ? &g->axisPose : &g->quadPose;
    pos[0] = p->position.x;
    pos[1] = p->position.y;
    pos[2] = p->position.z;
    *q = s3qOf(p->orientation);
    if (g->useCylinder) {
        *halfAcross = 0.5 * g->centralAngle;
        *height = g->radius * g->centralAngle / g->aspectRatio;
    }
    else {
        *halfAcross = 0.5 * g->quadWidth;
        *height = g->quadHeight;
    }
}

// Where the ray from e along d meets the surface (unbounded in height): across in -1..1, height
// from the surface's centre (m); 0 if it misses it across
static int s3Hit(const OverlaySurfaceGeom* g, const double e[3], const double d[3], double* across,
                 double* y) {
    double pos[3], half = 0.0, h = 0.0;
    S2Q q;
    s3SurfFrame(g, pos, &q, &half, &h);
    S2Q iq = s3qInv(q);
    double rel[3] = { e[0] - pos[0], e[1] - pos[1], e[2] - pos[2] }, o[3], dl[3];
    s2qRot(iq, rel, o);
    s2qRot(iq, d, dl);
    if (g->useCylinder) {
        double r = g->radius;
        double a = dl[0] * dl[0] + dl[2] * dl[2], b = 2.0 * (o[0] * dl[0] + o[2] * dl[2]);
        double c = o[0] * o[0] + o[2] * o[2] - r * r, disc = b * b - 4.0 * a * c;
        if (a < 1e-12 || disc < 0.0) return 0;
        double t = (-b + sqrt(disc)) / (2.0 * a);
        if (t <= 0.0) return 0;
        double hx = o[0] + t * dl[0], hz = o[2] + t * dl[2];
        double ang = atan2(-hx, -hz);
        if (fabs(ang) > half) return 0;
        *across = ang / half;
        *y = o[1] + t * dl[1];
        return 1;
    }
    if (fabs(dl[2]) < 1e-12) return 0;
    double t = -o[2] / dl[2];
    if (t <= 0.0) return 0;
    double hx = o[0] + t * dl[0];
    if (fabs(hx) > half) return 0;
    *across = hx / half;
    *y = o[1] + t * dl[1];
    return 1;
}

static void s3SurfPoint(const OverlaySurfaceGeom* g, double across, double y, double out[3]) {
    double pos[3], half = 0.0, h = 0.0;
    S2Q q;
    s3SurfFrame(g, pos, &q, &half, &h);
    double l[3];
    if (g->useCylinder) {
        double a = across * half;
        l[0] = -g->radius * sin(a);
        l[1] = y;
        l[2] = -g->radius * cos(a);
    }
    else {
        l[0] = across * half;
        l[1] = y;
        l[2] = 0.0;
    }
    s2qRot(q, l, out);
    out[0] += pos[0];
    out[1] += pos[1];
    out[2] += pos[2];
}

// In the head's field (tan of its half angles)
static int s3InView(S2Q head, const double e[3], const double p[3], double tH, double tV) {
    double rel[3] = { p[0] - e[0], p[1] - e[1], p[2] - e[2] }, v[3];
    s2qRot(s3qInv(head), rel, v);
    if (v[2] > -1e-6) return 0;
    return fabs(v[0] / -v[2]) <= tH && fabs(v[1] / -v[2]) <= tV;
}

// The band as drawn for a head at e looking along head: its cylinder at the level yaw stepped
// from *ioYaw
static int s3BandAt(S3World* w, S2Q head, const double e[3], float* ioYaw, int* ioYawValid,
                    OverlaySurfaceGeom* band) {
    XrQuaternionf hq = { (float)head.x, (float)head.y, (float)head.z, (float)head.w };
    Vec3 hp = { (float)e[0], (float)e[1], (float)e[2] };
    Vec3 anchor = { 0.0f, 0.0f, 0.0f };
    int valid = 0;
    float lvl = overlaySurroundStepLevelYaw(hq, hp, anchor, &w->L, w->dist, *ioYaw, *ioYawValid,
                                            &valid);
    *ioYaw = lvl;
    *ioYawValid = valid;
    return overlayComputeSurroundSurfaceAtHeadYaw(anchor, w->sp, w->dist, 1, &w->L, lvl, band);
}

// That band over the subtitle text as drawn, from a head at e looking along head: the deepest
// overlap in view (deg, 0 if none) and the least clearance in view between them (deg) where the
// band passes over or under the text
static double s3Overlap(S3World* w, const OverlaySurfaceGeom* bandIn, S2Q head, const double e[3],
                        double tH, double tV, double* minClear) {
    OverlaySurfaceGeom band = *bandIn;
    double bpos[3], bhalf = 0.0, bh = 0.0;
    S2Q bq;
    s3SurfFrame(&band, bpos, &bq, &bhalf, &bh);
    double halfC = 0.5 * (w->L.topElevDeg - w->L.botElevDeg) * M_PI / 180.0;
    double spos[3], shalf = 0.0, sh = 0.0;
    S2Q sq;
    s3SurfFrame(&w->surf, spos, &sq, &shalf, &sh);
    double cTop = 0.5 * sh, cBot = 0.5 * sh - sh * w->contentFrac;
    double worst = 0.0;
    const int cols = 240, rows = 4;
    for (int i = 0; i <= cols; i++) {
        double a = (-1.0 + 2.0 * i / cols) * bhalf;
        double prevAc = 0.0, prevY = 0.0;
        int prevHit = 0;
        for (int k = 0; k <= rows; k++) {
            double lat = -halfC + 2.0 * halfC * k / rows;
            double l[3] = { -band.radius * sin(a), band.radius * tan(lat), -band.radius * cos(a) };
            double p[3];
            s2qRot(bq, l, p);
            p[0] += bpos[0];
            p[1] += bpos[1];
            p[2] += bpos[2];
            double d[3] = { p[0] - e[0], p[1] - e[1], p[2] - e[2] };
            double ac = 0.0, y = 0.0;
            int hit = s3Hit(&w->surf, e, d, &ac, &y);
            if (hit && s3InView(head, e, p, tH, tV)) {
                double gap = y > cTop ? y - cTop : (y < cBot ? cBot - y : 0.0);
                double gDeg = atan(gap / w->dist) * 180.0 / M_PI;
                if (gDeg < *minClear) *minClear = gDeg;
            }
            if (hit && prevHit) {
                double lo = fmax(fmin(y, prevY), cBot), hi = fmin(fmax(y, prevY), cTop);
                if (hi > lo) {
                    double mid[3];
                    s3SurfPoint(&w->surf, 0.5 * (ac + prevAc), 0.5 * (lo + hi), mid);
                    if (s3InView(head, e, mid, tH, tV)) {
                        double dd = (atan(hi / w->dist) - atan(lo / w->dist)) * 180.0 / M_PI;
                        if (dd > worst) worst = dd;
                        *minClear = 0.0;
                    }
                }
            }
            prevHit = hit;
            prevAc = ac;
            prevY = y;
        }
    }
    return worst;
}

// The text's top and bottom as drawn, in degrees from the eye at the anchor over the screen's
// centre column
static void s3TextElev(const S3World* w, double* top, double* bot) {
    double spos[3], shalf = 0.0, sh = 0.0;
    S2Q sq;
    s3SurfFrame(&w->surf, spos, &sq, &shalf, &sh);
    double pt[3], pb[3];
    s3SurfPoint(&w->surf, 0.0, 0.5 * sh, pt);
    s3SurfPoint(&w->surf, 0.0, 0.5 * sh - sh * w->contentFrac, pb);
    *top = atan2(pt[1], sqrt(pt[0] * pt[0] + pt[2] * pt[2])) * 180.0 / M_PI;
    *bot = atan2(pb[1], sqrt(pb[0] * pb[0] + pb[2] * pb[2])) * 180.0 / M_PI;
}

// S2: what subtitles and the control bar avoid is the band's reach over every head yaw from which
// any of the screen can be in view, so nothing that avoids it moves when the head turns.
// Before: the boundary followed a held head yaw, and the subtitles under a -26 deg band moved 39
// times by 0.3..1.17 deg in a head sweep (flat 70 deg); at -40 they flipped between below and
// above the screen (52.6 deg) at yaw -5 / +10.3. Head sweeps over the whole range on a flat
// 70 deg and a curved 90 deg screen at -26 and -40: the drawn subtitles never move, while the
// boundary is the dense in-view reach. That reach leaves no room under the band above -32 deg,
// so the subtitles keep their slot under the picture and the band crosses them there (its
// comments give way: testDanmakuGivesWayToSubtitlesForEveryHeadPose).
static void testManualBandAvoidanceHoldsOverEveryHeadYaw(void) {
    const double dRef = 3.0;
    const double view = OVERLAY_SURROUND_AVOID_FIELD_HALF_DEG * M_PI / 180.0;
    const float dt = 1.0f / 72.0f;
    // The last one's range (102 deg) is off the yaw grid, so the column yaws must find its reach
    struct { float S, e; int curved; } cases[5] = {
        { 70.0f, -26.0f, 0 }, { 70.0f, -40.0f, 0 }, { 90.0f, -26.0f, 1 }, { 90.0f, -40.0f, 1 },
        { 64.0f, -26.0f, 0 }
    };
    for (int ci = 0; ci < 5; ci++) {
        S2Screen sc;
        s2Screen(&sc, cases[ci].S, cases[ci].curved);
        OverlayDanmakuZoneLayout L;
        s2Band(&sc, cases[ci].e, &L);
        double halfH = 0.5 * (L.topElevDeg - L.botElevDeg) * M_PI / 180.0;
        double em = 0.5 * (L.topElevDeg + L.botElevDeg) * M_PI / 180.0;
        double winW = L.widthDeg * M_PI / 180.0;
        Vec3 anchor = { 0.0f, 0.0f, 0.0f };

        float range = overlaySurroundAvoidYawHalfRangeDeg(sc.S);
        CHECK(fabsf(range - fminf(0.5f * sc.S + OVERLAY_SURROUND_AVOID_FIELD_HALF_DEG,
                                  OVERLAY_SURROUND_AVOID_YAW_RANGE_MAX_DEG)) < 1e-4f);

        OverlayDanmakuAvoidance atGaze;
        overlayComputeDanmakuAvoidanceInputsForScreen(1, &L, 0, 0.0f, anchor, sc.sp, sc.W, sc.H,
                                                      sc.R, sc.curved, (float)dRef, sc.S, sc.V,
                                                      0.0f, 0.0f, &atGaze);
        CHECK(atGaze.belowSubOccActive);
        if (ci == 0) {
            // The gaze-centre boundary: turned 30 deg the band stands 12.2 deg over it
            double drawn30 = 0.0;
            CHECK(b3DrawnTopOnFlatScreen(30.0 * M_PI / 180.0, em, halfH, winW, sc.W, dRef, &drawn30));
            CHECK(drawn30 - atGaze.belowSubOccTopRelDeg > 10.0);
        }

        // The boundary is the band's in-view reach over the whole range, densely
        OverlayDanmakuAvoidanceCache c;
        overlayDanmakuAvoidanceCacheInit(&c);
        overlayDanmakuAvoidanceCacheSetBandFollowsHead(&c, 1);
        OverlayDanmakuAvoidance env;
        overlayComputeDanmakuAvoidanceInputsForScreenCached(&c, 1, &L, 0, 0.0f, anchor, sc.sp, sc.W,
                                                            sc.H, sc.R, sc.curved, (float)dRef,
                                                            sc.S, sc.V, 0.0f, 0.0f, &env);
        CHECK(env.belowSubOccActive);
        double dTop = -90.0, dBot = 90.0;
        for (double p = -range; p <= range + 1e-9; p += 0.25) {
            double t = 0.0, b = 0.0;
            if (s2DrawnBand(p * M_PI / 180.0, em, halfH, winW, sc.W, sc.R, sc.curved, dRef, view,
                            &t, &b)) {
                if (t > dTop) dTop = t;
                if (b < dBot) dBot = b;
            }
        }
        // ... grown by the head-shift margin either way
        double hm = s2HeadShiftMarginDeg(&L, dRef);
        CHECK(hm > 2.0);
        CHECK(env.belowSubOccTopRelDeg >= dTop + hm - 0.03
              && env.belowSubOccTopRelDeg <= dTop + hm + 0.1);
        CHECK(env.belowSubOccBotRelDeg <= dBot - hm + 0.03
              && env.belowSubOccBotRelDeg >= dBot - hm - 0.1);
        // Counting the band where it is out of view would put it 29..51 deg higher, past the
        // middle of the picture (+28 deg on the flat 70 deg screen at -26, past its top edge)
        double allTop = -90.0;
        for (double p = -range; p <= range + 1e-9; p += 1.0) {
            double t = 0.0, b = 0.0;
            if (s2DrawnBand(p * M_PI / 180.0, em, halfH, winW, sc.W, sc.R, sc.curved, dRef, -1.0,
                            &t, &b) && t > allTop) allTop = t;
        }
        CHECK(allTop > env.belowSubOccTopRelDeg + 25.0);
        CHECK(allTop > 0.0);
        CHECK(env.belowSubOccTopRelDeg < -3.0f);

        // Sweeping the head across the whole range and back: one projection, the subtitles as
        // drawn (the surface submitted) never move; the band in view crosses their text, which
        // its comments give way to
        S3World w;
        s3Init(&w, &sc, &L);
        for (int i = 0; i < 60; i++) s3Frame(&w, dt);
        OverlaySurfaceGeom first = w.surf;
        OverlaySubtitlePlacementLayout firstLay = w.lay;
        double textTop = 0.0, textBot = 0.0;
        s3TextElev(&w, &textTop, &textBot);
        int moves = 0, crossings = 0, frames = 0;
        OverlaySubtitlePlacementLayout gaze;
        memset(&gaze, 0, sizeof(gaze));
        int gazeCrossings = 0;
        {
            // What the gaze-centre boundary placed them at, for the crossings it lets through
            OverlaySubtitlePlacementConfig g;
            memset(&g, 0, sizeof(g));
            g.posMode = SUBTITLE_POS_BELOW;
            g.active = 1;
            g.visible = 1;
            g.screenFovDeg = sc.S;
            g.screenVFovDeg = sc.V;
            g.screenDistM = 3.0f;
            g.contentHeightFrac = 0.38f;
            g.reserveHeightFrac = 0.38f;
            g.inPicturePosDeg = 2.0f;
            g.belowDanmakuOccActive = 1;
            g.belowDanmakuOccTopRelDeg = atGaze.belowSubOccTopRelDeg;
            g.belowDanmakuOccBotRelDeg = atGaze.belowSubOccBotRelDeg;
            overlayResolveSubtitleBelowPlacement(&g, &gaze);
        }
        for (int pass = 0; pass < 2; pass++) {
            for (double p = -range; p <= range + 1e-9; p += 0.5) {
                double psi = pass ? -p : p;
                s3Frame(&w, dt);
                if (memcmp(&w.surf, &first, sizeof(first)) != 0) moves++;
                frames++;
                double t = 0.0, b = 0.0;
                if (s2DrawnBand(psi * M_PI / 180.0, em, halfH, winW, sc.W, sc.R, sc.curved, dRef,
                                view, &t, &b)) {
                    if (t > textBot && b < textTop) crossings++;
                    if (t > gaze.contentBotElevDeg && b < gaze.contentTopElevDeg) gazeCrossings++;
                }
            }
        }
        CHECK(frames > 600);
        CHECK(moves == 0);
        CHECK(w.cache.projRecomputeCount == 1);
        // A flat screen: the band's low point runs out to its sides as the head turns to them,
        // which the gaze-centre place let it cross
        if (!sc.curved) CHECK(gazeCrossings > 20);
        // Where they are: in every case the band's reach (its sides, levelled at a head turned
        // off the screen, plus the head-shift margin) takes the slot under the picture and leaves
        // no room under it above -32 deg, so they keep their slot under the picture with the
        // band crossing it; never inside the picture, never above the screen. Flat 70: text
        // -29.0..-22.2 (picture -21.5..+21.5); curved 90: see the printout below
        OverlaySubtitlePlacementLayout freeLay;
        {
            OverlaySubtitlePlacementConfig g;
            memset(&g, 0, sizeof(g));
            g.posMode = SUBTITLE_POS_BELOW;
            g.active = 1;
            g.visible = 1;
            g.screenFovDeg = sc.S;
            g.screenVFovDeg = sc.V;
            g.screenDistM = 3.0f;
            g.contentHeightFrac = 0.38f;
            g.reserveHeightFrac = 0.38f;
            g.inPicturePosDeg = 2.0f;
            overlayResolveSubtitleBelowPlacement(&g, &freeLay);
        }
        CHECK(firstLay.placedBelow == 1 && firstLay.fallbackInside == 0
              && firstLay.fallbackAbove == 0);
        CHECK(firstLay.belowDanmakuAvoidState == 2);
        CHECK(firstLay.contentTopElevDeg == freeLay.contentTopElevDeg);
        CHECK(textTop < -0.5 * sc.V);
        CHECK(crossings > 0);
        printf("  head yaw sweep, %s %.0f deg, band %+.0f: under the picture (band crossing, "
               "%d of %d frames), text %+.2f..%+.2f deg (band's reach %+.2f..%+.2f, picture "
               "%+.2f..%+.2f)\n",
               sc.curved ? "curved" : "flat", sc.S, cases[ci].e, crossings, frames, textBot,
               textTop, env.belowSubOccBotRelDeg, env.belowSubOccTopRelDeg, -0.5 * sc.V,
               0.5 * sc.V);

        // Not following the head: the gaze-centre footprint, exactly as before
        overlayDanmakuAvoidanceCacheSetBandFollowsHead(&c, 0);
        OverlayDanmakuAvoidance av;
        overlayComputeDanmakuAvoidanceInputsForScreenCached(&c, 1, &L, 0, 0.0f, anchor, sc.sp, sc.W,
                                                            sc.H, sc.R, sc.curved, (float)dRef,
                                                            sc.S, sc.V, 0.0f, 0.0f, &av);
        CHECK(av.belowSubOccTopRelDeg == atGaze.belowSubOccTopRelDeg);
        CHECK(av.belowSubOccBotRelDeg == atGaze.belowSubOccBotRelDeg);
    }
}


// The band levelled at head yaw psi, densely, on a screen at any pose (centre p, orientation q,
// the anchor at the origin), what of it is within viewHalf of psi: its reach in the screen's
// own vertical degrees (atan(y / dRef))
static int s2DrawnBandOnPose(double psi, double e, double halfH, double winW, const double p[3],
                             S2Q q, double W, double R, int curved, double dRef, double viewHalf,
                             double* outTop, double* outBot) {
    double dc = atan2(-p[0], -p[2]) - psi;
    while (dc > M_PI) dc -= 2.0 * M_PI;
    while (dc <= -M_PI) dc += 2.0 * M_PI;
    double ce = cos(e);
    double aL = dc + winW / 2.0, aR = dc - winW / 2.0;
    double thL = atan2(sin(aL) * ce, cos(aL));
    thL += 2.0 * M_PI * floor((aL - thL) / (2.0 * M_PI) + 0.5);
    double thR = atan2(sin(aR) * ce, cos(aR));
    thR += 2.0 * M_PI * floor((aR - thR) / (2.0 * M_PI) + 0.5);
    S2Q band = s2qMul(s2qAxis(0, 1, 0, psi), s2qAxis(1, 0, 0, e));
    S2Q inv = { q.w, -q.x, -q.y, -q.z };
    double negP[3] = { -p[0], -p[1], -p[2] }, o[3];
    s2qRot(inv, negP, o);
    double half = curved ? 0.5 * W / R : 0.0;
    int any = 0;
    double top = -90.0, bot = 90.0;
    for (int pi = 0; pi < 2; pi++) {
        double ph = pi ? -halfH : halfH;
        for (int i = 0; i <= 6000; i++) {
            double th = thR + (thL - thR) * i / 6000.0;
            double u[3] = { -cos(ph) * sin(th), sin(ph), -cos(ph) * cos(th) }, wd[3], d[3];
            s2qRot(band, u, wd);
            if (viewHalf >= 0.0) {
                double az = atan2(-wd[0], -wd[2]) - psi;
                while (az > M_PI) az -= 2.0 * M_PI;
                while (az <= -M_PI) az += 2.0 * M_PI;
                if (fabs(az) > viewHalf) continue;
            }
            s2qRot(inv, wd, d);
            double hy = 0.0;
            int hit = 0;
            if (curved) {
                double oz = o[2] - R;
                double a = d[0] * d[0] + d[2] * d[2], b = 2.0 * (o[0] * d[0] + oz * d[2]);
                double c = o[0] * o[0] + oz * oz - R * R, disc = b * b - 4.0 * a * c;
                if (a > 1e-12 && disc >= 0.0) {
                    double t = (-b + sqrt(disc)) / (2.0 * a);
                    double hx = o[0] + t * d[0], hz = o[2] + t * d[2];
                    if (t > 0.05 && R - hz > 0.0 && fabs(atan2(hx, R - hz)) <= half) {
                        hy = o[1] + t * d[1];
                        hit = 1;
                    }
                }
            }
            else if (d[2] < -1e-9) {
                double t = -o[2] / d[2];
                if (t > 0.05 && fabs(o[0] + t * d[0]) <= W / 2.0) {
                    hy = o[1] + t * d[1];
                    hit = 1;
                }
            }
            if (!hit) continue;
            double rel = atan2(hy, dRef) * 180.0 / M_PI;
            if (rel > top) top = rel;
            if (rel < bot) bot = rel;
            any = 1;
        }
    }
    *outTop = top;
    *outBot = bot;
    return any;
}

// S2: the envelope on screens that are pitched, yawed off the anchor's front, rolled, or seen
// from an anchor off their axis, against the dense in-view union over the range. A tilted
// screen's columns lean in yaw, so where they cross the band is not where they cross its centre
// line: taken at the centre line the curved case fell 0.15 deg short at the bottom.
static void testManualBandEnvelopeOnTiltedAndOffAxisScreens(void) {
    const double dRef = 3.0;
    const double view = OVERLAY_SURROUND_AVOID_FIELD_HALF_DEG * M_PI / 180.0;
    struct { float S, e, elev, yaw, roll; int curved; float ax, az; } cases[7] = {
        { 70, -26, -15, 0, 0, 0, 0, 0 },   { 70, -26, -15, 0, 0, 1, 0, 0 },
        { 60, -30, -10, 20, 0, 0, 0, 0 },  { 80, -22, -20, -30, 0, 1, 0, 0 },
        { 70, -26, 0, 0, 8, 0, 0, 0 },     { 70, -26, -12, 0, 0, 0, 0.3f, 0.2f },
        { 90, -35, -15, 10, 0, 1, -0.2f, 0.1f }
    };
    double worst = 0.0;
    for (int ci = 0; ci < 7; ci++) {
        S2Screen sc;
        s2Screen(&sc, cases[ci].S, cases[ci].curved);
        // The screen faces the anchor from (yaw, elev), rolled about its own axis
        S2Q q = s2qMul(s2qMul(s2qAxis(0, 1, 0, cases[ci].yaw * M_PI / 180.0),
                              s2qAxis(1, 0, 0, cases[ci].elev * M_PI / 180.0)),
                       s2qAxis(0, 0, 1, cases[ci].roll * M_PI / 180.0));
        double fwd[3] = { 0.0, 0.0, -dRef }, p[3];
        s2qRot(q, fwd, p);
        Vec3 anchor = { cases[ci].ax, 0.0f, cases[ci].az };
        sc.sp.orientation.w = (float)q.w;
        sc.sp.orientation.x = (float)q.x;
        sc.sp.orientation.y = (float)q.y;
        sc.sp.orientation.z = (float)q.z;
        sc.sp.position.x = (float)p[0] + anchor.x;
        sc.sp.position.y = (float)p[1];
        sc.sp.position.z = (float)p[2] + anchor.z;
        OverlayDanmakuZoneLayout L;
        s2Band(&sc, cases[ci].e, &L);
        double halfH = 0.5 * (L.topElevDeg - L.botElevDeg) * M_PI / 180.0;
        double em = 0.5 * (L.topElevDeg + L.botElevDeg) * M_PI / 180.0;
        double winW = L.widthDeg * M_PI / 180.0;

        OverlayDanmakuAvoidanceCache c;
        overlayDanmakuAvoidanceCacheInit(&c);
        overlayDanmakuAvoidanceCacheSetBandFollowsHead(&c, 1);
        OverlayDanmakuAvoidance env;
        overlayComputeDanmakuAvoidanceInputsForScreenCached(
            &c, 1, &L, 0, 0.0f, anchor, sc.sp, sc.W, sc.H, sc.R, sc.curved, (float)dRef, sc.S,
            sc.V, cases[ci].elev, -cases[ci].elev, &env);
        CHECK(env.belowSubOccActive);
        double scrYaw = atan2(-p[0], -p[2]);
        double range = overlaySurroundAvoidYawHalfRangeDeg(sc.S) * M_PI / 180.0;
        double dTop = -90.0, dBot = 90.0;
        for (double pp = -range; pp <= range + 1e-9; pp += 0.25 * M_PI / 180.0) {
            double t = 0.0, b = 0.0;
            if (s2DrawnBandOnPose(scrYaw + pp, em, halfH, winW, p, q, sc.W, sc.R, sc.curved,
                                  dRef, view, &t, &b)) {
                if (t > dTop) dTop = t;
                if (b < dBot) dBot = b;
            }
        }
        double hm = s2HeadShiftMarginDeg(&L, dRef);
        double dt = env.belowSubOccTopRelDeg - hm - dTop, db = dBot - (env.belowSubOccBotRelDeg + hm);
        // Never short of it (the drawn band over the subtitles) by more than 0.04 deg, never
        // more than 0.1 deg wider
        CHECK(dt >= -0.04 && dt <= 0.1);
        CHECK(db >= -0.04 && db <= 0.1);
        if (fabs(dt) > worst) worst = fabs(dt);
        if (fabs(db) > worst) worst = fabs(db);
    }
    CHECK(worst < 0.1);
}

// S2: dragging the band down past where the subtitles fit under it (their bottom at -32 deg) and
// back: one flip each way, from under the band back to their own slot (the band crossing it, its
// comments giving way) and out, the way back a few degrees higher, a 1 deg wobble at either flip
// changes nothing, the drawn subtitles glide (never jump), also across either flip, and they
// never go into the picture nor above the screen. A flat 50 deg screen, where under the band has
// room (-8.5..-18 deg)
static void testSubtitleUnderDraggedBandHysteresisAndEase(void) {
    const float dt = 1.0f / 72.0f;
    S2Screen sc;
    s2Screen(&sc, 50.0f, 0);
    float picBot = -0.5f * sc.V;
    OverlayDanmakuAvoidanceCache c;
    overlayDanmakuAvoidanceCacheInit(&c);
    overlayDanmakuAvoidanceCacheSetBandFollowsHead(&c, 1);
    int state = 0;
    OverlaySubtitleSlotEase ease;
    overlaySubtitleSlotEaseReset(&ease);
    OverlaySubtitlePlacementLayout solved, drawn;
    // Their own slot, as with no band
    OverlaySubtitlePlacementLayout freeLay;
    {
        OverlaySubtitleSlotEase e0;
        overlaySubtitleSlotEaseReset(&e0);
        OverlayDanmakuAvoidanceCache c0;
        overlayDanmakuAvoidanceCacheInit(&c0);
        OverlayDanmakuZoneLayout L0;
        memset(&L0, 0, sizeof(L0));
        int st0 = 0;
        OverlaySubtitlePlacementLayout d0;
        s2Frame(&c0, &L0, &sc, &st0, &e0, dt, &freeLay, &d0);
        CHECK(freeLay.placedBelow == 1 && freeLay.belowDanmakuAvoidState == 0);
    }
    int prevGiveWay = -1, flips = 0;
    float leaveElev = 0.0f, backElev = 0.0f;
    float prevDrawnTop = 0.0f, prevSolvedTop = 0.0f, worstDrawnStep = 0.0f, worstSolvedStep = 0.0f;
    float worstFlipStep = 0.0f, flipJump = 0.0f, worstGlideStep = 0.0f;
    int n = 0, glideLeft = 0;
    for (int dir = 0; dir < 2; dir++) {
        for (int i = 0; i <= 1000; i++) {
            float e = dir ? (-28.0f + 0.02f * (float)i) : (-8.0f - 0.02f * (float)i);
            OverlayDanmakuZoneLayout L;
            s2Band(&sc, e, &L);
            s2Frame(&c, &L, &sc, &state, &ease, dt, &solved, &drawn);
            // Under the picture always: under the band, or their own slot
            CHECK(drawn.placedBelow == 1 && drawn.fallbackInside == 0 && drawn.fallbackAbove == 0);
            CHECK(drawn.contentTopElevDeg <= picBot - drawn.gapDeg + 1e-3f);
            if (drawn.belowDanmakuAvoidState == 1) {
                CHECK(solved.slotBotElevDeg >= OVERLAY_SUBTITLE_UNDER_BAND_MIN_BOT - 1e-3f);
            }
            int giveWay = drawn.belowDanmakuAvoidState == 2;
            if (giveWay) {
                CHECK(solved.contentTopElevDeg == freeLay.contentTopElevDeg
                      && solved.slotBotElevDeg == freeLay.slotBotElevDeg);
            }
            float ds = fabsf(drawn.contentTopElevDeg - prevDrawnTop);
            float ss = fabsf(solved.contentTopElevDeg - prevSolvedTop);
            if (prevGiveWay >= 0 && giveWay != prevGiveWay) {
                flips++;
                if (dir == 0) leaveElev = e;
                else backElev = e;
                // The flip moves where they are solved; the drawn ones glide from where they were
                if (ss > flipJump) flipJump = ss;
                if (ds > worstFlipStep) worstFlipStep = ds;
                glideLeft = (int)(OVERLAY_SUBTITLE_SLOT_EASE_S / dt) + 2;
            }
            else if (glideLeft > 0) {
                glideLeft--;
                if (ds > worstGlideStep) worstGlideStep = ds;
            }
            else if (n > 0) {
                if (ds > worstDrawnStep) worstDrawnStep = ds;
                if (ss > worstSolvedStep) worstSolvedStep = ss;
            }
            prevGiveWay = giveWay;
            prevDrawnTop = drawn.contentTopElevDeg;
            prevSolvedTop = solved.contentTopElevDeg;
            n++;
        }
    }
    CHECK(flips == 2);
    // To their own slot at a band of -16.7 deg, back under it at -13.9
    CHECK(leaveElev < -15.0f && leaveElev > -18.0f);
    CHECK(backElev - leaveElev > 2.0f);
    CHECK(worstDrawnStep <= worstSolvedStep + 1e-4f);
    CHECK(flipJump > 1.0f);
    CHECK(worstFlipStep < 0.1f * flipJump);
    // Critically damped over 0.2 s: at most omega * dt / e of the move a frame (17% at 72 Hz)
    CHECK(worstGlideStep < (6.64f / OVERLAY_SUBTITLE_SLOT_EASE_S) * dt / 2.718f * flipJump + 0.05f);
    printf("  band dragged on a flat 50 deg screen: own slot at %+.2f, back under the band at %+.2f"
           " (a %.2f deg move, the first drawn step %.3f, the largest %.3f)\n",
           leaveElev, backElev, flipJump, worstFlipStep, worstGlideStep);

    // A 1 deg wobble about either flip: no flip
    const float at[2] = { leaveElev, backElev };
    for (int k = 0; k < 2; k++) {
        overlayDanmakuAvoidanceCacheInit(&c);
        overlayDanmakuAvoidanceCacheSetBandFollowsHead(&c, 1);
        overlaySubtitleSlotEaseReset(&ease);
        // Come to it from the side it was on before the flip
        state = 0;
        for (int i = 0; i <= 400; i++) {
            float e = k ? (-28.0f + (at[1] - 0.5f - -28.0f) * (float)i / 400.0f)
                        : (-8.0f + (at[0] + 0.5f - -8.0f) * (float)i / 400.0f);
            OverlayDanmakuZoneLayout L;
            s2Band(&sc, e, &L);
            s2Frame(&c, &L, &sc, &state, &ease, dt, &solved, &drawn);
        }
        int side = drawn.belowDanmakuAvoidState == 2, wob = 0;
        for (int i = 0; i < 300; i++) {
            float e = at[k] + (k ? -0.5f : 0.5f) + 1.0f * sinf((float)i * 0.15f) - (k ? 0.0f : 0.0f);
            OverlayDanmakuZoneLayout L;
            s2Band(&sc, e, &L);
            s2Frame(&c, &L, &sc, &state, &ease, dt, &solved, &drawn);
            CHECK(drawn.placedBelow == 1 && drawn.fallbackInside == 0);
            if ((drawn.belowDanmakuAvoidState == 2) != side) {
                wob++;
                side = drawn.belowDanmakuAvoidState == 2;
            }
        }
        // It may cross once (the wobble reaches past the flip), never back
        CHECK(wob <= 1);
    }

    // A band step: the drawn subtitles glide to the new place, monotonic, settled to 1% in 0.2 s
    {
        overlayDanmakuAvoidanceCacheInit(&c);
        overlayDanmakuAvoidanceCacheSetBandFollowsHead(&c, 1);
        overlaySubtitleSlotEaseReset(&ease);
        state = 0;
        OverlayDanmakuZoneLayout L0, L1;
        s2Band(&sc, -11.0f, &L0);
        s2Band(&sc, -14.0f, &L1);
        for (int i = 0; i < 30; i++) s2Frame(&c, &L0, &sc, &state, &ease, dt, &solved, &drawn);
        float from = drawn.contentTopElevDeg;
        CHECK(from == solved.contentTopElevDeg);
        float to = 0.0f, prev = from;
        int settledAt = -1, monotonic = 1;
        float firstStep = 0.0f;
        for (int i = 1; i <= 40; i++) {
            s2Frame(&c, &L1, &sc, &state, &ease, dt, &solved, &drawn);
            to = solved.contentTopElevDeg;
            if (i == 1) firstStep = fabsf(drawn.contentTopElevDeg - from);
            if ((drawn.contentTopElevDeg - prev) * (to - from) < -1e-6f) monotonic = 0;
            if (settledAt < 0 && fabsf(drawn.contentTopElevDeg - to) <= 0.01f * fabsf(to - from)) {
                settledAt = i;
            }
            prev = drawn.contentTopElevDeg;
        }
        CHECK(fabsf(to - from) > 2.0f);
        CHECK(monotonic);
        CHECK(firstStep < 0.1f * fabsf(to - from));
        CHECK(settledAt > 3 && settledAt <= (int)(OVERLAY_SUBTITLE_SLOT_EASE_S / dt) + 1);
        CHECK(drawn.contentTopElevDeg == to);
    }

    // The screen edge is followed exactly (a resize does not run the subtitles into the picture),
    // a change of side is taken at once, and a new cue starts where it is solved
    {
        overlaySubtitleSlotEaseReset(&ease);
        OverlaySubtitlePlacementLayout lay;
        memset(&lay, 0, sizeof(lay));
        lay.placedBelow = 1;
        for (int i = 0; i < 50; i++) {
            float V = 30.0f + 0.4f * (float)i;
            lay.contentTopElevDeg = -0.5f * V - 0.6f;
            lay.contentBotElevDeg = lay.contentTopElevDeg - 3.0f;
            OverlaySubtitlePlacementLayout d = lay;
            CHECK(overlaySubtitleSlotEaseStep(&ease, V, dt, &d) == 0);
            CHECK(d.contentTopElevDeg == lay.contentTopElevDeg);
        }
        OverlaySubtitlePlacementLayout up = lay;
        up.placedBelow = 0;
        up.fallbackAbove = 1;
        up.contentBotElevDeg = 0.5f * 49.6f + 0.6f;
        up.contentTopElevDeg = up.contentBotElevDeg + 3.0f;
        OverlaySubtitlePlacementLayout d = up;
        CHECK(overlaySubtitleSlotEaseStep(&ease, 49.6f, dt, &d) == 0);
        CHECK(d.contentBotElevDeg == up.contentBotElevDeg);
        // Held away 4 deg, a reset (no cue drawn) then the solved place
        OverlaySubtitlePlacementLayout far = up;
        far.contentBotElevDeg += 4.0f;
        far.contentTopElevDeg += 4.0f;
        d = far;
        CHECK(overlaySubtitleSlotEaseStep(&ease, 49.6f, dt, &d) == 1);
        CHECK(d.contentBotElevDeg < far.contentBotElevDeg - 3.5f);
        overlaySubtitleSlotEaseReset(&ease);
        d = far;
        CHECK(overlaySubtitleSlotEaseStep(&ease, 49.6f, dt, &d) == 0);
        CHECK(d.contentBotElevDeg == far.contentBotElevDeg);
        // Garbage in: no NaN out
        d = far;
        overlaySubtitleSlotEaseStep(&ease, NAN, NAN, &d);
        CHECK(isfinite(d.contentBotElevDeg) && isfinite(d.contentTopElevDeg)
              && isfinite(d.topElevDeg) && isfinite(d.botElevDeg) && isfinite(d.slotBotElevDeg));
        CHECK(isfinite(ease.offsetDeg) && isfinite(ease.velDegS));
    }
}

// Give-way checks: a texture point of a surface as the compositor draws it (u left to right, v top
// to bottom), and the texture point a ray from e along d meets on it, on the S3 surface frames
static void gwSurfPointUv(const OverlaySurfaceGeom* g, double u, double v, double out[3]) {
    double pos[3], half = 0.0, h = 0.0;
    S2Q q;
    s3SurfFrame(g, pos, &q, &half, &h);
    // s3SurfPoint's across: the cylinder's angle is left-positive, the quad's x right-positive
    double across = g->useCylinder ? 1.0 - 2.0 * u : 2.0 * u - 1.0;
    s3SurfPoint(g, across, (0.5 - v) * h, out);
}

static int gwSurfUvOfRay(const OverlaySurfaceGeom* g, const double e[3], const double d[3],
                         double* u, double* v) {
    double ac = 0.0, y = 0.0;
    if (!s3Hit(g, e, d, &ac, &y)) return 0;
    double pos[3], half = 0.0, h = 0.0;
    S2Q q;
    s3SurfFrame(g, pos, &q, &half, &h);
    *u = g->useCylinder ? 0.5 * (1.0 - ac) : 0.5 * (ac + 1.0);
    *v = 0.5 - y / h;
    return 1;
}

// Comments scrolling right to left on a band texture zoneWidthDeg across: GW_ROWS rows of
// GW_PER_ROW, 8..20 deg long, 24..40 deg/s, some with parallax; each a new generation in its
// slot every time it comes round again
#define GW_ROWS 3
#define GW_PER_ROW 5
#define GW_COUNT (GW_ROWS * GW_PER_ROW)
static void gwComments(double t, float zoneWidthDeg, float midPhiDeg, DanmakuGpuInstance* out) {
    for (int r = 0; r < GW_ROWS; r++) {
        for (int j = 0; j < GW_PER_ROW; j++) {
            DanmakuGpuInstance* it = &out[r * GW_PER_ROW + j];
            memset(it, 0, sizeof(*it));
            double wU = (8.0 + 6.0 * (double)((r + j) % 3)) / zoneWidthDeg;
            double speedU = (24.0 + 8.0 * (double)r) / zoneWidthDeg;
            double ph = t * speedU / (1.0 + wU) + (double)j / GW_PER_ROW + 0.13 * r;
            double cyc = floor(ph);
            it->rect[0] = (float)(1.0 - (ph - cyc) * (1.0 + wU));
            it->rect[1] = 0.05f + 0.31f * (float)r;
            it->rect[2] = (float)wU;
            it->rect[3] = 0.26f;
            it->uv[2] = 1.0f;
            it->uv[3] = 1.0f;
            it->colorAlpha[0] = it->colorAlpha[1] = it->colorAlpha[2] = 1.0f;
            it->colorAlpha[3] = 0.9f;
            static const float phis[3] = { 0.0f, 0.8f, -0.6f };
            it->phiDeg = midPhiDeg + phis[j % 3];
            it->slot = r * GW_PER_ROW + j;
            it->gen = 1u + (uint32_t)cyc;
        }
    }
}

// Whether a comment as either eye draws it on the band crosses the subtitle text as drawn, seen
// from e: its quad's edges and middle row cast onto the subtitles, and the text's samples (their
// band texture points, txU / txV, from e) inside its rect
#define GW_TEXT_COLS 41
#define GW_TEXT_ROWS 5
static int gwCommentOverSubtitle(const S3World* w, const OverlaySurfaceGeom* band,
                                 const DanmakuGpuInstance* it, float zoneWidthDeg,
                                 float midPhiDeg, const double e[3], const double* txU,
                                 const double* txV, const int* txHit) {
    double spos[3], shalf = 0.0, sh = 0.0;
    S2Q sq;
    s3SurfFrame(&w->surf, spos, &sq, &shalf, &sh);
    double cTop = 0.5 * sh, cBot = 0.5 * sh - sh * w->contentFrac;
    double shiftU = (it->phiDeg - midPhiDeg) * 0.5 / zoneWidthDeg;
    for (int eye = -1; eye <= 1; eye += 2) {
        double u0 = it->rect[0] + eye * shiftU, u1 = u0 + it->rect[2];
        double v0 = it->rect[1], v1 = v0 + it->rect[3];
        for (int k = 0; k < GW_TEXT_COLS * GW_TEXT_ROWS; k++) {
            if (txHit[k] && txU[k] >= u0 && txU[k] <= u1 && txV[k] >= v0 && txV[k] <= v1) return 1;
        }
        // Drawn only on the texture
        double a = fmax(u0, 0.0), b = fmin(u1, 1.0);
        if (b <= a) continue;
        for (int i = 0; i <= 8; i++) {
            for (int j = 0; j <= 2; j++) {
                double p[3];
                gwSurfPointUv(band, a + (b - a) * i / 8.0, v0 + (v1 - v0) * j / 2.0, p);
                double d[3] = { p[0] - e[0], p[1] - e[1], p[2] - e[2] };
                double ac = 0.0, y = 0.0;
                if (s3Hit(&w->surf, e, d, &ac, &y) && y >= cBot && y <= cTop) return 1;
            }
        }
    }
    return 0;
}

// S2+3: on the DRAWN surfaces (the subtitle quad / cylinder the renderer submits, its text part,
// and the band's cylinder at its level yaw, with comments scrolling on it), for a manual band
// following the head: head yaw swept over -130..130 x pitch {0, -15, -30, -45} x roll {0, +-20}
// x the head 0.2 m either side, on a flat 70 and a curved 90 deg screen with the band at -26 /
// -34 / -40 / -50, and under a band low in the picture (avoidState 1) on a flat and a curved
// screen. The subtitles keep their slot under the picture (or sit under the band where it leaves
// room): never in the picture, never above the screen, never moved by the head. Where the band
// crosses them the comments give way: on no frame is a comment over the showing text drawn
// above OVERLAY_GIVEWAY_ALPHA of its alpha (checked by casting each comment's quad onto the
// text and the text onto the band, from the head, both eyes' parallax).
// Before: the subtitles got out of the band's way, inside the picture's lower edge (-3.1..+5.3 deg
// at flat 70 / -26); before that, above the screen.
static void testDanmakuGivesWayToSubtitlesForEveryHeadPose(void) {
    const float dt = 1.0f / 72.0f;
    // PICO 4 per eye, generously: 58 deg out, 52 up and down (for the band's own crossing count)
    const double tH = tan(58.0 * M_PI / 180.0), tV = tan(52.0 * M_PI / 180.0);
    struct { float S; int curved; float e; int want; } cases[10] = {
        { 70.0f, 0, -26.0f, 1 }, { 70.0f, 0, -34.0f, 1 }, { 70.0f, 0, -40.0f, 1 },
        { 70.0f, 0, -50.0f, 1 }, { 90.0f, 1, -26.0f, 1 }, { 90.0f, 1, -34.0f, 1 },
        { 90.0f, 1, -40.0f, 1 }, { 90.0f, 1, -50.0f, 1 },
        // avoidState 1: a band low in the picture, the text right under its reach
        { 70.0f, 0, -13.5f, 2 }, { 70.0f, 1, -17.0f, 2 }
    };
    const double pitches[4] = { 0.0, -15.0, -30.0, -45.0 };
    const double rolls[3] = { 0.0, 20.0, -20.0 };
    const double shifts[3] = { 0.0, 0.2, -0.2 };
    const float midPhi = 0.4f;
    static double txU[GW_TEXT_COLS * GW_TEXT_ROWS], txV[GW_TEXT_COLS * GW_TEXT_ROWS];
    static int txHit[GW_TEXT_COLS * GW_TEXT_ROWS];
    for (int ci = 0; ci < 10; ci++) {
        S2Screen sc;
        s2Screen(&sc, cases[ci].S, cases[ci].curved);
        OverlayDanmakuZoneLayout L;
        s2Band(&sc, cases[ci].e, &L);
        CHECK(L.effectivePos == DANMAKU_POS_SURROUND);
        S3World w;
        s3Init(&w, &sc, &L);
        for (int i = 0; i < 60; i++) s3Frame(&w, dt);
        OverlaySurfaceGeom settled = w.surf;
        OverlaySubtitlePlacementLayout lay = w.lay;
        int recomputes = w.cache.projRecomputeCount;
        // 1 their own slot under the picture, 2 under the band, 3 inside, 4 above
        int where = lay.placedBelow ? (lay.belowDanmakuAvoidState == 1 ? 2 : 1)
                                    : (lay.fallbackInside ? 3 : (lay.fallbackAbove ? 4 : 0));
        CHECK(where == cases[ci].want);
        CHECK(lay.fallbackAbove == 0 && lay.fallbackInside == 0);
        CHECK(lay.belowDanmakuAvoidState == (cases[ci].want == 1 ? 2 : 1));

        // A cue showing here before this one: where it was drawn is held between cues
        // (xr_layers.c), so this cue's first frame already has the comments over it put down
        OverlayGiveWaySubtitle rec;
        overlayGiveWaySubtitleReset(&rec);
        overlayGiveWaySubtitleRecord(&rec, &settled, OVERLAY_GIVEWAY_SUB_SLOT, w.contentFrac);
        overlayGiveWaySubtitleHold(&rec);
        OverlayDanmakuGiveWay gw;
        overlayDanmakuGiveWayReset(&gw);
        int shownFrames = 0;
        int moves = 0, crossPoses = 0, poses = 0, overFrames = 0, overComments = 0;
        int fadedFrames = 0, violations = 0;
        double worstOverAlpha = 0.0, minClear = 90.0;
        long frame = 0;
        for (int pi = 0; pi < 4; pi++) {
            for (int ri = 0; ri < 3; ri++) {
                for (int si = 0; si < 3; si++) {
                    float yaw = 0.0f;
                    int yawValid = 0;
                    double e[3] = { shifts[si], 0.0, 0.0 };
                    Vec3 eye = { (float)e[0], (float)e[1], (float)e[2] };
                    for (double psi = -130.0; psi <= 130.0 + 1e-9; psi += 2.5) {
                        S2Q head = s2qMul(s2qMul(s2qAxis(0, 1, 0, psi * M_PI / 180.0),
                                                 s2qAxis(1, 0, 0, pitches[pi] * M_PI / 180.0)),
                                          s2qAxis(0, 0, 1, rolls[ri] * M_PI / 180.0));
                        s3Frame(&w, dt);
                        if (memcmp(&w.surf, &settled, sizeof(settled)) != 0) moves++;
                        OverlaySurfaceGeom band;
                        CHECK(s3BandAt(&w, head, e, &yaw, &yawValid, &band) == 1);
                        CHECK(band.useCylinder == 1);
                        float zw = band.centralAngle * (180.0f / (float)M_PI);
                        float zh = L.topElevDeg - L.botElevDeg;
                        if (s3Overlap(&w, &band, head, e, tH, tV, &minClear) > 0.0) crossPoses++;
                        poses++;

                        // The renderer's order: the danmaku pass first, giving way to the
                        // subtitles as last drawn, then the subtitles
                        DanmakuGpuInstance inst[GW_COUNT], base[GW_COUNT];
                        gwComments((double)frame * dt, zw, midPhi, inst);
                        memcpy(base, inst, sizeof(inst));
                        frame++;
                        OverlayGiveWayKeepOut ko;
                        int koOk = overlayGiveWayKeepOutBuild(&rec, w.contentFrac, eye,
                                                              OVERLAY_GIVEWAY_MARGIN_DEG, &ko);
                        int faded = overlayDanmakuGiveWayStep(&gw, koOk ? &ko : NULL, &band, zw, zh,
                                                              midPhi, dt, inst, GW_COUNT);
                        if (faded > 0) fadedFrames++;
                        overlayGiveWaySubtitleRecord(&rec, &w.surf, OVERLAY_GIVEWAY_SUB_SLOT,
                                                     w.contentFrac);
                        // Drawn every frame, the first included: nothing waits for the comments
                        CHECK(koOk == 1);
                        shownFrames++;

                        // Every comment over the text as shown this frame
                        double spos[3], shalf = 0.0, sh = 0.0;
                        S2Q sq;
                        s3SurfFrame(&w.surf, spos, &sq, &shalf, &sh);
                        for (int r = 0; r < GW_TEXT_ROWS; r++) {
                            double y = 0.5 * sh - sh * w.contentFrac * r / (GW_TEXT_ROWS - 1);
                            for (int c = 0; c < GW_TEXT_COLS; c++) {
                                int k = r * GW_TEXT_COLS + c;
                                double q[3];
                                s3SurfPoint(&w.surf, -1.0 + 2.0 * c / (GW_TEXT_COLS - 1), y, q);
                                double d[3] = { q[0] - e[0], q[1] - e[1], q[2] - e[2] };
                                txHit[k] = gwSurfUvOfRay(&band, e, d, &txU[k], &txV[k]);
                            }
                        }
                        int anyOver = 0;
                        for (int k = 0; k < GW_COUNT; k++) {
                            if (!gwCommentOverSubtitle(&w, &band, &base[k], zw, midPhi, e, txU,
                                                       txV, txHit)) {
                                continue;
                            }
                            anyOver = 1;
                            overComments++;
                            double rel = (double)inst[k].colorAlpha[3] / base[k].colorAlpha[3];
                            if (rel > worstOverAlpha) worstOverAlpha = rel;
                            if (rel > OVERLAY_GIVEWAY_ALPHA + 1e-5) violations++;
                        }
                        if (anyOver) overFrames++;
                    }
                }
            }
        }
        CHECK(poses == 4 * 3 * 3 * 105);
        int sweepRuns = 0;
        if (cases[ci].want == 2) {
            // S1: clear of the band, the head turning back and forth at 36, 72, 90, 126 and
            // 180 deg/s, pitched or not and off the anchor or not. Every comment stays more than
            // 2 deg from the text (more than 1 from the keep-out) and none is put below 0.9 of
            // its alpha. Before, the head's turn carried on through the whole 0.15 s look-ahead
            // (along the arc it bends back on as the head turns) faded comments that never came
            // near the text: on 1.4..2.4% of frames at 72 deg/s, 3.8..10% at 90, 19..29% at 126
            // and 40..47% at 180, down to 0.15
            const double degPerFrame[5] = { 0.5, 1.0, 1.25, 1.75, 2.5 };
            for (int sp = 0; sp < 5; sp++) {
                for (int k = 0; k < 4; k++) {
                    OverlayGiveWaySubtitle srec;
                    overlayGiveWaySubtitleReset(&srec);
                    OverlayDanmakuGiveWay sgw;
                    overlayDanmakuGiveWayReset(&sgw);
                    float yaw = 0.0f;
                    int yawValid = 0;
                    double e[3] = { (k & 1) ? 0.2 : 0.0, 0.0, 0.0 };
                    Vec3 eye = { (float)e[0], 0.0f, 0.0f };
                    double psi = -130.0, dir = 1.0, clear = 90.0, minRel = 1.0;
                    int below = 0;
                    // Twice there and back
                    int nf = (int)(4.0 * 260.0 / degPerFrame[sp]) + 10;
                    for (int f = 0; f < nf; f++) {
                        psi += degPerFrame[sp] * dir;
                        if (psi > 130.0) { psi = 130.0; dir = -1.0; }
                        if (psi < -130.0) { psi = -130.0; dir = 1.0; }
                        S2Q head = s2qMul(s2qAxis(0, 1, 0, psi * M_PI / 180.0),
                                          s2qAxis(1, 0, 0, ((k & 2) ? -30.0 : 0.0) * M_PI / 180.0));
                        s3Frame(&w, dt);
                        if (memcmp(&w.surf, &settled, sizeof(settled)) != 0) moves++;
                        OverlaySurfaceGeom band;
                        CHECK(s3BandAt(&w, head, e, &yaw, &yawValid, &band) == 1);
                        // The whole band, not only what is in view
                        s3Overlap(&w, &band, head, e, 1e9, 1e9, &clear);
                        float zw = band.centralAngle * (180.0f / (float)M_PI);
                        DanmakuGpuInstance inst[GW_COUNT], base[GW_COUNT];
                        gwComments((double)frame * dt, zw, midPhi, inst);
                        memcpy(base, inst, sizeof(inst));
                        frame++;
                        OverlayGiveWayKeepOut ko;
                        int koOk = overlayGiveWayKeepOutBuild(&srec, w.contentFrac, eye,
                                                              OVERLAY_GIVEWAY_MARGIN_DEG, &ko);
                        CHECK(koOk == (f > 0));
                        overlayDanmakuGiveWayStep(&sgw, koOk ? &ko : NULL, &band, zw,
                                                  L.topElevDeg - L.botElevDeg, midPhi, dt, inst,
                                                  GW_COUNT);
                        overlayGiveWaySubtitleRecord(&srec, &w.surf, OVERLAY_GIVEWAY_SUB_SLOT,
                                                     w.contentFrac);
                        int any = 0;
                        for (int i = 0; i < GW_COUNT; i++) {
                            double rel = (double)inst[i].colorAlpha[3] / base[i].colorAlpha[3];
                            if (rel < minRel) minRel = rel;
                            if (rel < 0.9) any = 1;
                        }
                        below += any;
                    }
                    CHECK(clear > 2.0);
                    CHECK(below == 0 && minRel >= 0.9);
                    sweepRuns++;
                }
            }
            CHECK(sweepRuns == 20);
        }
        CHECK(moves == 0);
        CHECK(w.cache.projRecomputeCount == recomputes);
        CHECK(shownFrames == poses);
        CHECK(violations == 0);
        if (cases[ci].want == 1) {
            // The band crosses them in view, and comments come over them, which give way
            CHECK(crossPoses > 0 && overFrames > 0 && fadedFrames >= overFrames);
        }
        else {
            CHECK(crossPoses == 0 && overFrames == 0 && minClear > 2.5);
        }
        double top = 0.0, bot = 0.0;
        s3TextElev(&w, &top, &bot);
        // Under the picture: never in its rows (above -13 deg from its centre nor anywhere else)
        CHECK(top < -0.5 * w.vfov);
        static const char* names[5] = { "?", "own slot under the picture", "under the band",
                                        "inside the picture", "above the screen" };
        printf("  subtitles %s %.0f deg, band %+.1f: %s, text %+.1f..%+.1f deg (picture %+.1f..%+.1f);"
               " band over the text in %d of %d poses, comments over it on %d frames (%d),"
               " at most %.3f of their alpha, faded on %d frames%s\n",
               cases[ci].curved ? "curved" : "flat", cases[ci].S, cases[ci].e, names[where], bot,
               top, -0.5 * w.vfov, 0.5 * w.vfov, crossPoses, poses, overFrames, overComments,
               worstOverAlpha, fadedFrames,
               sweepRuns > 0 ? " (none turning at 36..180 deg/s)" : "");
    }
}

// The picture's vertical angle as drawn on a curved screen, pinned to numbers the Kotlin mirror
// (DanmakuDepthMath.pictureVFovDeg, DanmakuDepthMathTest) checks too: the local screen at size S
// and curve c placed at 3 m (screenPlacementForLocal), seen from d. The flat formula off the
// curved horizontal angle is 3..17% more. NIT 1: inside the picture, the subtitle box and the
// user's position are read the same way, so the position stays where it was put at the reference
// distance (before, the flat reference shrank it 3..15% on these curved screens at 3 m) and keeps
// its share of the picture through a push; flat screens as before
static void testPictureVFovTableAndInsideBox(void) {
    const struct { float S, c, d, w, r, fov, vfov; } t[7] = {
        { 50.0f, 0.3f, 3.0f, 2.720103f, 10.0f, 50.000004f, 28.612137f },
        { 70.0f, 1.0f, 3.0f, 3.665192f, 3.0f, 70.0f, 37.926643f },
        { 70.0f, 0.6f, 6.0f, 3.793727f, 5.0f, 36.324440f, 20.167101f },
        { 90.0f, 0.6f, 3.0f, 4.986416f, 5.0f, 89.999992f, 50.109962f },
        { 90.0f, 1.0f, 6.0f, 4.712389f, 3.0f, 44.999996f, 24.912447f },
        { 50.0f, 1.0f, 1.5f, 2.617994f, 3.0f, 92.254486f, 52.290428f },
        { 90.0f, 0.3f, 3.0f, 5.351848f, 10.0f, 89.999992f, 53.289112f },
    };
    const float a = 9.0f / 16.0f;
    for (int i = 0; i < 7; i++) {
        float w = 0.0f, r = 0.0f;
        screenPlacementForLocal(t[i].S, 3.0f, t[i].c, 1, &w, &r);
        CHECK_NEAR(w, t[i].w, 1e-4f);
        CHECK_NEAR(r, t[i].r, 1e-4f);
        float fov = screenFovFromPlacement(w, t[i].d, r, 1);
        CHECK_NEAR(fov, t[i].fov, 1e-3f);
        float v = overlayPictureVFovDeg(fov, a, w, r, 1, t[i].d);
        CHECK_NEAR(v, t[i].vfov, 1e-3f);
        float flat = overlayVerticalFovDeg(fov, a);
        CHECK(flat > v * 1.02f && flat < v * 1.18f);
    }

    int off = 0, extH = 0;
    overlayComputeSubtitleFallbackInsideRect(0.38f, &off, &extH);
    const float boxFrac = (float)extH / (float)SUBTITLE_TEX_W;
    const float pos = 2.0f;
    for (int i = 0; i < 7; i++) {
        float w = 0.0f, r = 0.0f;
        screenPlacementForLocal(t[i].S, 3.0f, t[i].c, 1, &w, &r);
        for (int curved = 0; curved < 2; curved++) {
            float rr = curved ? r : 0.0f;
            float fov3 = curved ? screenFovFromPlacement(w, 3.0f, r, 1) : t[i].S;
            float v3 = overlayPictureVFovDeg(fov3, a, w, rr, curved, 3.0f);
            float fov = curved ? screenFovFromPlacement(w, t[i].d, r, 1)
                               : screenFovFromFlatWidth(screenFlatWidth(t[i].S, 3.0f), t[i].d);
            float v = overlayPictureVFovDeg(fov, a, w, rr, curved, t[i].d);
            float boxH = 0.0f, eff = 0.0f;
            overlaySubtitleInsideBox(fov, v, a, w, rr, curved, t[i].d, extH, pos, &boxH, &eff);
            // The box is the share of the picture's drawn height its texture is
            CHECK_NEAR(tanf(0.5f * boxH * (float)M_PI / 180.0f)
                               / tanf(0.5f * v * (float)M_PI / 180.0f),
                       boxFrac / a, 1e-3f);
            // The old flat reference
            float oldRef = overlayVerticalFovDeg(screenPhysicalRefFovDeg(fov, t[i].d), a);
            float oldEff = oldRef > 1.0f ? pos * (v / oldRef) : pos;
            if (curved) {
                // Its share of the picture is the share it had at 3 m, there and pushed
                CHECK_NEAR(eff / v, pos / v3, 1e-4f);
                if (fabsf(t[i].d - 3.0f) < 1e-6f) {
                    CHECK_NEAR(eff, pos, 1e-4f);
                    CHECK(oldEff < 0.98f * pos);
                }
            }
            else {
                CHECK_NEAR(eff, oldEff, 1e-5f);
                CHECK_NEAR(boxH, overlayVerticalFovDeg(fov, boxFrac), 1e-5f);
            }
        }
    }
    // No usable reference: the position as given
    float boxH = 0.0f, eff = 0.0f;
    overlaySubtitleInsideBox(0.5f, 0.5f, a, 0.0f, 0.0f, 0, 3.0f, extH, pos, &boxH, &eff);
    CHECK(isfinite(boxH));
    overlaySubtitleInsideBox(70.0f, 39.0f, a, 3.6f, 0.0f, 0, 3.0f, extH, pos, NULL, NULL);
}

// The subtitle surface rotated about the origin's x axis by deg (shaking up and down)
static void gwShake(OverlaySurfaceGeom* g, double deg) {
    XrQuaternionf q = axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, (float)(deg * M_PI / 180.0));
    XrPosef* poses[2] = { &g->axisPose, &g->quadPose };
    for (int i = 0; i < 2; i++) {
        Vec3 p = quatRotate(q, (Vec3){ poses[i]->position.x, poses[i]->position.y,
                                       poses[i]->position.z });
        poses[i]->position = (XrVector3f){ p.x, p.y, p.z };
        poses[i]->orientation = quatNorm(quatMul(q, poses[i]->orientation));
    }
}

// S2: a subtitle surface shaking +-0.25..+-1.5 deg a frame, one way then the other or at random,
// under a band crossing it (flat 70 / -26, curved 90 / -34) and the head turning at 36 deg/s,
// from the anchor or 0.2 m off it. The renderer draws the subtitles every frame (before, it held
// a cue back while the comments' keep-out did not cover where it was drawn, and a surface
// shaking +-1 deg a frame was hidden on 22..26% of frames, +-1.5 on 33..40%); the comments over
// them give way every frame. One way then the other, where they were the frame before is kept
// out too, so no comment over them is ever above OVERLAY_GIVEWAY_ALPHA (carrying the last
// motion on alone, a comment on the side they came back to rose for a frame to 0.23, on up to
// 13% of frames at +-1 and 31% at +-1.5). At random, a shake past the margin and the motion
// carried on leaves a comment up for a frame or two of its fade back (measured: none to +-0.5,
// up to 0.9% of frames at +-1.5, never above 0.31)
static void testDanmakuGiveWayWithShakingSubtitles(void) {
    const float dt = 1.0f / 72.0f;
    const float midPhi = 0.4f;
    const double amps[4] = { 0.25, 0.5, 1.0, 1.5 };
    // A comment coming back up rises this much of its alpha a frame
    const double rise = (double)dt / OVERLAY_GIVEWAY_FADE_S * (1.0 - OVERLAY_GIVEWAY_ALPHA);
    static double txU[GW_TEXT_COLS * GW_TEXT_ROWS], txV[GW_TEXT_COLS * GW_TEXT_ROWS];
    static int txHit[GW_TEXT_COLS * GW_TEXT_ROWS];
    struct { float S; int curved; float e; } cases[2] = { { 70.0f, 0, -26.0f }, { 90.0f, 1, -34.0f } };
    int worstFrames[4][2];
    double worstRel[4][2];
    memset(worstFrames, 0, sizeof(worstFrames));
    memset(worstRel, 0, sizeof(worstRel));
    for (int ci = 0; ci < 2; ci++) {
        for (int ai = 0; ai < 4; ai++) {
            for (int pattern = 0; pattern < 2; pattern++) {
                for (int k = 0; k < 2; k++) {
                    S2Screen sc;
                    s2Screen(&sc, cases[ci].S, cases[ci].curved);
                    OverlayDanmakuZoneLayout L;
                    s2Band(&sc, cases[ci].e, &L);
                    S3World w;
                    s3Init(&w, &sc, &L);
                    for (int i = 0; i < 60; i++) s3Frame(&w, dt);
                    // A cue was showing here before
                    OverlayGiveWaySubtitle rec;
                    overlayGiveWaySubtitleReset(&rec);
                    overlayGiveWaySubtitleRecord(&rec, &w.surf, OVERLAY_GIVEWAY_SUB_SLOT,
                                                 w.contentFrac);
                    overlayGiveWaySubtitleHold(&rec);
                    OverlayDanmakuGiveWay gw;
                    overlayDanmakuGiveWayReset(&gw);
                    float yaw = 0.0f;
                    int yawValid = 0;
                    double e[3] = { k ? 0.2 : 0.0, 0.0, 0.0 };
                    Vec3 eye = { (float)e[0], 0.0f, 0.0f };
                    double psi = -60.0, dir = 1.0, rel = 0.0;
                    uint32_t lcg = 12345u;
                    int frames = 0, shown = 0, overs = 0, upFrames = 0;
                    for (int f = 0; f < 960; f++) {
                        psi += 0.5 * dir;
                        if (psi > 60.0) { psi = 60.0; dir = -1.0; }
                        if (psi < -60.0) { psi = -60.0; dir = 1.0; }
                        S2Q head = s2qAxis(0, 1, 0, psi * M_PI / 180.0);
                        s3Frame(&w, dt);
                        double j;
                        if (pattern == 0) {
                            j = (f & 1) ? amps[ai] : -amps[ai];
                        }
                        else {
                            lcg = lcg * 1664525u + 1013904223u;
                            j = amps[ai] * (2.0 * (double)(lcg >> 8) / 16777216.0 - 1.0);
                        }
                        gwShake(&w.surf, j);
                        OverlaySurfaceGeom band;
                        CHECK(s3BandAt(&w, head, e, &yaw, &yawValid, &band) == 1);
                        float zw = band.centralAngle * (180.0f / (float)M_PI);
                        DanmakuGpuInstance inst[GW_COUNT], base[GW_COUNT];
                        gwComments((double)f * dt, zw, midPhi, inst);
                        memcpy(base, inst, sizeof(inst));
                        OverlayGiveWayKeepOut ko;
                        int koOk = overlayGiveWayKeepOutBuild(&rec, w.contentFrac, eye,
                                                              OVERLAY_GIVEWAY_MARGIN_DEG, &ko);
                        CHECK(koOk == 1);
                        overlayDanmakuGiveWayStep(&gw, koOk ? &ko : NULL, &band, zw,
                                                  L.topElevDeg - L.botElevDeg, midPhi, dt, inst,
                                                  GW_COUNT);
                        overlayGiveWaySubtitleRecord(&rec, &w.surf, OVERLAY_GIVEWAY_SUB_SLOT,
                                                     w.contentFrac);
                        // Drawn: nothing holds a cue back
                        frames++;
                        shown++;
                        double spos[3], shalf = 0.0, sh = 0.0;
                        S2Q sq;
                        s3SurfFrame(&w.surf, spos, &sq, &shalf, &sh);
                        for (int r = 0; r < GW_TEXT_ROWS; r++) {
                            double y = 0.5 * sh - sh * w.contentFrac * r / (GW_TEXT_ROWS - 1);
                            for (int c = 0; c < GW_TEXT_COLS; c++) {
                                int t = r * GW_TEXT_COLS + c;
                                double q[3];
                                s3SurfPoint(&w.surf, -1.0 + 2.0 * c / (GW_TEXT_COLS - 1), y, q);
                                double d[3] = { q[0] - e[0], q[1] - e[1], q[2] - e[2] };
                                txHit[t] = gwSurfUvOfRay(&band, e, d, &txU[t], &txV[t]);
                            }
                        }
                        int up = 0;
                        for (int i = 0; i < GW_COUNT; i++) {
                            if (!gwCommentOverSubtitle(&w, &band, &base[i], zw, midPhi, e, txU,
                                                       txV, txHit)) {
                                continue;
                            }
                            overs++;
                            double ri = (double)inst[i].colorAlpha[3] / base[i].colorAlpha[3];
                            if (ri > rel) rel = ri;
                            if (ri > OVERLAY_GIVEWAY_ALPHA + 1e-5) up = 1;
                        }
                        upFrames += up;
                    }
                    CHECK(shown == frames);
                    // The band does cross them: comments come over them throughout
                    CHECK(overs > 2000);
                    if (pattern == 0 || amps[ai] <= 0.5) {
                        CHECK(upFrames == 0 && rel <= OVERLAY_GIVEWAY_ALPHA + 1e-5);
                    }
                    else {
                        // For a frame or two of the fade back, on under 1.5% of frames
                        CHECK(upFrames * 1000 < 15 * frames);
                        CHECK(rel <= OVERLAY_GIVEWAY_ALPHA + 2.0 * rise + 1e-4);
                    }
                    if (upFrames > worstFrames[ai][pattern]) worstFrames[ai][pattern] = upFrames;
                    if (rel > worstRel[ai][pattern]) worstRel[ai][pattern] = rel;
                }
            }
        }
    }
    printf("  give way, subtitles shaking (960 frames each, every one drawn): comments over them up"
           " on at most");
    for (int ai = 0; ai < 4; ai++) {
        printf(" +-%.2f: %d (%.3f) / %d (%.3f)%s", amps[ai], worstFrames[ai][0], worstRel[ai][0],
               worstFrames[ai][1], worstRel[ai][1], ai < 3 ? "," : "");
    }
    printf(" frames (alpha), one way then the other / at random\n");
}

// Give-way units: flat surfaces facing the eye at the origin, a subtitle quad 2 m x 0.6 m at 3 m
// (its centre 1.2 m down) and a band quad 4 m x 0.6 m at 2.5 m in front of it
static OverlaySurfaceGeom gwQuad(float x, float y, float z, float w, float h) {
    OverlaySurfaceGeom g;
    memset(&g, 0, sizeof(g));
    g.quadPose = identityPose(x, y, z);
    g.quadWidth = w;
    g.quadHeight = h;
    return g;
}

// One comment 0.06 of the band quad's texture long in its middle row (seen 23.7..27.5 deg down,
// across the subtitles' 16.7..26.6), at u
static DanmakuGpuInstance gwOne(float u, int32_t slot, uint32_t gen) {
    DanmakuGpuInstance it;
    memset(&it, 0, sizeof(it));
    it.rect[0] = u;
    it.rect[1] = 1.0f / 3.0f;
    it.rect[2] = 0.06f;
    it.rect[3] = 1.0f / 3.0f;
    it.uv[2] = it.uv[3] = 1.0f;
    it.colorAlpha[0] = it.colorAlpha[1] = it.colorAlpha[2] = 1.0f;
    it.colorAlpha[3] = 0.8f;
    it.slot = slot;
    it.gen = gen;
    return it;
}

// Exactly, from the origin: the comment's quad over the subtitles' (both fronto-parallel)
static int gwOneOver(const DanmakuGpuInstance* it) {
    double x0 = (it->rect[0] - 0.5) * 4.0 / 2.5, x1 = (it->rect[0] + it->rect[2] - 0.5) * 4.0 / 2.5;
    return x1 >= -1.0 / 3.0 && x0 <= 1.0 / 3.0;
}

static void testDanmakuGiveWayUnits(void) {
    const float dt = 1.0f / 72.0f;
    const float zw = 2.0f * atanf(2.0f / 2.5f) * 180.0f / (float)M_PI;
    const float zh = 2.0f * atanf(0.3f / 2.5f) * 180.0f / (float)M_PI;
    const Vec3 eye0 = { 0.0f, 0.0f, 0.0f };
    OverlaySurfaceGeom sub = gwQuad(0.0f, -1.2f, -3.0f, 2.0f, 0.6f);
    OverlaySurfaceGeom bandQ = gwQuad(0.0f, -1.2f, -2.5f, 4.0f, 0.6f);
    OverlayGiveWaySubtitle rec;
    overlayGiveWaySubtitleReset(&rec);
    overlayGiveWaySubtitleRecord(&rec, &sub, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f);
    OverlayGiveWayKeepOut ko;
    CHECK(overlayGiveWayKeepOutBuild(&rec, 1.0f, eye0, OVERLAY_GIVEWAY_MARGIN_DEG, &ko) == 1);
    // Their box: 18.4 deg either side, 15.9 (their top corners, in latitude about their up)
    // to 26.6 down, and the margin
    CHECK_NEAR(ko.lon1 * 180.0f / (float)M_PI, atanf(1.0f / 3.0f) * 180.0f / (float)M_PI + 1.0f, 0.01f);
    CHECK_NEAR(ko.lat1 * 180.0f / (float)M_PI,
               -atanf(0.9f / sqrtf(10.0f)) * 180.0f / (float)M_PI + 1.0f, 0.01f);
    CHECK_NEAR(ko.lat0 * 180.0f / (float)M_PI, -atanf(1.5f / 3.0f) * 180.0f / (float)M_PI - 1.0f, 0.01f);
    CHECK(overlayGiveWayKeepOutCovers(&ko, &sub, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f) == 1);

    // 1. Where a texture point is drawn: the compositor's quad and cylinder, and the flat segments
    //    the conical path draws (as the segment builder lays them), tilted or not
    {
        OverlaySurfaceGeom surfs[4];
        surfs[0] = gwQuad(0.3f, -0.4f, -2.0f, 1.6f, 0.5f);
        surfs[0].quadPose.orientation = axisAngleQuat((Vec3){ 0.3f, 0.9f, 0.1f }, 0.7f);
        surfs[0].quadPose.orientation = quatNorm(surfs[0].quadPose.orientation);
        S2Screen sc;
        s2Screen(&sc, 70.0f, 0);
        OverlayDanmakuZoneLayout L;
        s2Band(&sc, -30.0f, &L);
        Vec3 anchor = { 0.0f, 0.0f, 0.0f };
        CHECK(overlayComputeSurroundSurface(anchor, sc.sp, 3.0f, 1, &L, &surfs[1]) == 1);
        CHECK(overlayComputeSurroundSurface(anchor, sc.sp, 3.0f, 0, &L, &surfs[2]) == 1);
        CHECK(surfs[1].useCylinder == 1 && surfs[2].useConicalProjection == 1);
        OverlayDanmakuZoneConfig acfg;
        memset(&acfg, 0, sizeof(acfg));
        acfg.requestedPos = DANMAKU_POS_ABOVE;
        acfg.screenFovDeg = 70.0f;
        acfg.screenVFovDeg = overlayVerticalFovDeg(70.0f, 9.0f / 16.0f);
        acfg.screenDistM = 3.0f;
        acfg.cylinderSupported = 1;
        acfg.screenCurved = 1;
        acfg.screenRadius = screenCurvatureRadius(3.0f, 0.6f);
        acfg.fontDeg = 1.4f;
        acfg.requestedRows = 3;
        acfg.requestedOverhangDeg = 10.0f;
        acfg.requestedGapDeg = 1.5f;
        OverlayDanmakuZoneLayout alay;
        overlayResolveDanmakuZone(&acfg, &alay);
        float sw = screenCurvedArcWidth(70.0f, 3.0f, 0.6f);
        CHECK(overlayComputeDanmakuZoneSurface(identityPose(0.0f, 0.0f, -3.0f), sw, sw * 9.0f / 16.0f,
                                               acfg.screenRadius, 1, 1, 0, 3.0f, 0.0f, 2.4f, &alay,
                                               &surfs[3]) == 1);
        CHECK(surfs[3].useConicalProjection == 1 && fabsf(surfs[3].conicalTiltRad) > 0.05f);
        for (int k = 0; k < 4; k++) {
            float worst = 0.0f;
            for (int i = 0; i <= 40; i++) {
                for (int j = 0; j <= 4; j++) {
                    float u = (float)i / 40.0f, v = (float)j / 4.0f;
                    Vec3 p, q = evalSurfacePointUV(&surfs[k], u, v);
                    CHECK(overlaySurfacePointAtUv(&surfs[k], u, v, &p) == 1);
                    Vec3 d = vecSub(p, q);
                    worst = fmaxf(worst, sqrtf(vecDot(d, d)));
                }
            }
            CHECK(worst < 2e-5f);
        }
        OverlaySurfaceGeom none;
        memset(&none, 0, sizeof(none));
        Vec3 p;
        CHECK(overlaySurfacePointAtUv(&none, 0.5f, 0.5f, &p) == 0);
        CHECK(overlaySurfacePointAtUv(&surfs[0], 0.5f, 0.5f, NULL) == 0);
    }

    // 2. A comment scrolling across them at 18 deg/s: alone at full alpha while far, down over
    //    the fade before it gets to them (not put down at once), at most OVERLAY_GIVEWAY_ALPHA while
    //    over them, back the same way once past; it keeps moving, only its alpha changes
    {
        OverlayDanmakuGiveWay g;
        overlayDanmakuGiveWayReset(&g);
        int firstOver = -1, lastOver = -1, fadeFrames = 0, back = -1, bad = 0, untouched = 1;
        float prevA = 0.8f, alphaAt[400];
        int overAt[400];
        for (int f = 0; f < 400; f++) {
            DanmakuGpuInstance it = gwOne(1.0f - 0.2f * dt * (float)f, 7, 3u), base = it;
            overlayDanmakuGiveWayStep(&g, &ko, &bandQ, zw, zh, 0.0f, dt, &it, 1);
            DanmakuGpuInstance cmp = it;
            cmp.colorAlpha[3] = base.colorAlpha[3];
            if (memcmp(&cmp, &base, sizeof(cmp)) != 0) untouched = 0;
            float a = it.colorAlpha[3];
            alphaAt[f] = a;
            overAt[f] = gwOneOver(&base);
            if (overAt[f]) {
                if (firstOver < 0) firstOver = f;
                lastOver = f;
                if (a > OVERLAY_GIVEWAY_ALPHA * 0.8f + 1e-6f) bad++;
            }
            else if (firstOver < 0 && a < 0.8f && a > OVERLAY_GIVEWAY_ALPHA * 0.8f + 1e-6f) {
                fadeFrames++;
            }
            if (lastOver >= 0 && !overAt[f] && back < 0 && a == 0.8f) back = f;
            prevA = a;
        }
        (void)prevA;
        CHECK(untouched == 1);
        CHECK(firstOver > 60 && lastOver > firstOver + 30 && lastOver < 380);
        CHECK(bad == 0);
        // Down over the fade (0.15 s, 10.8 frames), and all the way before it got there
        CHECK(fadeFrames >= 9 && fadeFrames <= 12);
        CHECK(alphaAt[firstOver - 1] <= OVERLAY_GIVEWAY_ALPHA * 0.8f + 1e-6f);
        // Full alpha well before it, and monotonic down to them and up after them
        for (int f = 0; f < firstOver - 20; f++) CHECK(alphaAt[f] == 0.8f);
        for (int f = 1; f < firstOver; f++) CHECK(alphaAt[f] <= alphaAt[f - 1]);
        for (int f = lastOver + 1; f < 400; f++) CHECK(alphaAt[f] >= alphaAt[f - 1]);
        // Back past its margin (4 frames at 18 deg/s) and the fade
        CHECK(back > lastOver && back <= lastOver + 4 + 11 + 3);
        printf("  give way: a comment at 18 deg/s fades over %d frames before it reaches the"
               " subtitles (frame %d), stays down %d frames, is back %d frames after\n",
               fadeFrames, firstOver, lastOver - firstOver + 1, back - lastOver);
    }

    // 3. No cue showing: nothing changes, bitwise, even right over where they would be; a cue
    //    gone mid-fade lets the comment come back over the fade, never further down
    {
        OverlayDanmakuGiveWay g;
        overlayDanmakuGiveWayReset(&g);
        OverlayGiveWayKeepOut invalid = ko;
        invalid.valid = 0;
        int same = 1, faded = 0;
        for (int f = 0; f < 400; f++) {
            DanmakuGpuInstance it = gwOne(1.0f - 0.2f * dt * (float)f, 7, 3u), base = it;
            faded += overlayDanmakuGiveWayStep(&g, (f & 1) ? NULL : &invalid, &bandQ, zw, zh, 0.0f,
                                               dt, &it, 1);
            if (memcmp(&it, &base, sizeof(it)) != 0) same = 0;
        }
        CHECK(same == 1 && faded == 0 && g.faded == 0);

        overlayDanmakuGiveWayReset(&g);
        float u = 0.47f;
        DanmakuGpuInstance it = gwOne(u, 2, 9u);
        CHECK(gwOneOver(&it));
        overlayDanmakuGiveWayStep(&g, &ko, &bandQ, zw, zh, 0.0f, dt, &it, 1);
        CHECK(it.colorAlpha[3] <= OVERLAY_GIVEWAY_ALPHA * 0.8f + 1e-6f);
        float prev = it.colorAlpha[3];
        int backAt = -1;
        for (int f = 1; f <= 30; f++) {
            it = gwOne(u - 0.2f * dt * (float)f, 2, 9u);
            overlayDanmakuGiveWayStep(&g, NULL, &bandQ, zw, zh, 0.0f, dt, &it, 1);
            CHECK(it.colorAlpha[3] >= prev);
            prev = it.colorAlpha[3];
            if (backAt < 0 && it.colorAlpha[3] == 0.8f) backAt = f;
        }
        CHECK(backAt >= 10 && backAt <= (int)ceilf(OVERLAY_GIVEWAY_FADE_S / dt) + 1);
    }

    // 4. Over them without having come (the cue starts under it, it appears there, it is not
    //    tracked): down at once; a new comment in a faded one's slot starts at full alpha
    {
        OverlayDanmakuGiveWay g;
        overlayDanmakuGiveWayReset(&g);
        DanmakuGpuInstance it[3] = { gwOne(0.47f, 4, 1u), gwOne(0.47f, -1, 0u), gwOne(0.9f, 5, 1u) };
        CHECK(overlayDanmakuGiveWayStep(&g, &ko, &bandQ, zw, zh, 0.0f, dt, it, 3) == 2);
        CHECK(it[0].colorAlpha[3] <= OVERLAY_GIVEWAY_ALPHA * 0.8f + 1e-6f);
        CHECK(it[1].colorAlpha[3] <= OVERLAY_GIVEWAY_ALPHA * 0.8f + 1e-6f);
        CHECK(it[2].colorAlpha[3] == 0.8f);
        DanmakuGpuInstance again[2] = { gwOne(0.95f, 4, 2u), gwOne(0.95f, -1, 0u) };
        CHECK(overlayDanmakuGiveWayStep(&g, &ko, &bandQ, zw, zh, 0.0f, dt, again, 2) == 0);
        CHECK(again[0].colorAlpha[3] == 0.8f && again[1].colorAlpha[3] == 0.8f);
    }

    // 5. What of the panel the text is on: under or over the picture the top contentFrac of it,
    //    inside the picture (where the user put them) all of it, T8's cropped surface only for
    //    the text it was cropped to (another cue's, on its first frame: as tall as its crop, on
    //    the same bottom). A comment seen 25.2..26.6 deg down, over the panel's bottom and clear
    //    of its top 0.3 (16.7..19.8 deg down), gives way to all of it, not to the top
    {
        DanmakuGpuInstance low = gwOne(0.47f, 1, 1u);
        low.rect[1] = 0.5f - (-1.175f + 1.2f) / 0.6f;     // 25.2 deg down
        low.rect[3] = (-1.175f + 1.25f) / 0.6f;           // to 26.6
        struct { int kind; float recFrac, nowFrac; int build, fades; } ks[7] = {
            { OVERLAY_GIVEWAY_SUB_SLOT, 0.3f, 0.3f, 1, 0 },
            { OVERLAY_GIVEWAY_SUB_SLOT, 0.3f, 1.0f, 1, 1 },
            { OVERLAY_GIVEWAY_SUB_PANEL, 0.3f, 0.3f, 1, 1 },
            { OVERLAY_GIVEWAY_SUB_CROPPED, 0.3f, 0.3f, 1, 1 },
            { OVERLAY_GIVEWAY_SUB_CROPPED, 0.3f, 0.5f, 1, 1 },
            { OVERLAY_GIVEWAY_SUB_CROPPED, 0.5f, 0.3f, 1, 1 },
            { OVERLAY_GIVEWAY_SUB_CROPPED, 0.38f, 0.38003f, 1, 1 },
        };
        for (int k = 0; k < 7; k++) {
            OverlayGiveWaySubtitle r;
            overlayGiveWaySubtitleReset(&r);
            overlayGiveWaySubtitleRecord(&r, &sub, ks[k].kind, ks[k].recFrac);
            OverlayGiveWayKeepOut kk;
            CHECK(overlayGiveWayKeepOutBuild(&r, ks[k].nowFrac, eye0, OVERLAY_GIVEWAY_MARGIN_DEG, &kk)
                  == ks[k].build);
            OverlayDanmakuGiveWay g;
            overlayDanmakuGiveWayReset(&g);
            DanmakuGpuInstance it = low;
            overlayDanmakuGiveWayStep(&g, ks[k].build ? &kk : NULL, &bandQ, zw, zh, 0.0f, dt, &it, 1);
            CHECK((it.colorAlpha[3] < 0.8f) == ks[k].fades);
        }
        // Inside the picture where the user put them (a panel 0.6 m down in a 3 m wide picture):
        // a band crossing the picture there leaves them where they are and its comments give way
        OverlaySurfaceGeom inPic = gwQuad(0.0f, -0.6f, -3.0f, 2.0f, 0.6f);
        OverlaySurfaceGeom bandIn = gwQuad(0.0f, -0.5f, -2.5f, 4.0f, 0.6f);
        OverlayGiveWaySubtitle r;
        overlayGiveWaySubtitleReset(&r);
        overlayGiveWaySubtitleRecord(&r, &inPic, OVERLAY_GIVEWAY_SUB_PANEL, 0.38f);
        OverlayGiveWayKeepOut kk;
        CHECK(overlayGiveWayKeepOutBuild(&r, 0.38f, eye0, OVERLAY_GIVEWAY_MARGIN_DEG, &kk) == 1);
        OverlayDanmakuGiveWay g;
        overlayDanmakuGiveWayReset(&g);
        DanmakuGpuInstance it[2] = { gwOne(0.47f, 1, 1u), gwOne(0.05f, 2, 1u) };
        CHECK(overlayDanmakuGiveWayStep(&g, &kk, &bandIn, zw, zh, 0.0f, dt, it, 2) == 1);
        CHECK(it[0].colorAlpha[3] < 0.8f && it[1].colorAlpha[3] == 0.8f);

        // A cropped cue followed by another (taller, shorter, or the same height to within
        // rounding): the keep-out on the new one's first frame is the new one as it is drawn,
        // cropped to its own text on the same bottom, so it is never left without one (before, a
        // fraction not exactly the recorded one gave none, and the cue waited a frame for it)
        const float fr[5][2] = { { 0.3f, 0.5f }, { 0.5f, 0.3f }, { 0.38f, 0.38003f },
                                 { 0.2f, 0.9f }, { 0.9f, 0.2f } };
        for (int k = 0; k < 5; k++) {
            int offA = 0, extA = 0, offB = 0, extB = 0;
            overlayComputeSubtitleFallbackInsideRect(fr[k][0], &offA, &extA);
            overlayComputeSubtitleFallbackInsideRect(fr[k][1], &offB, &extB);
            CHECK(extA > 0 && extB > 0);
            float hA = 0.3f, hB = hA * (float)extB / (float)extA;
            OverlaySurfaceGeom cueA = gwQuad(0.0f, -1.5f + 0.5f * hA, -3.0f, 2.0f, hA);
            OverlaySurfaceGeom cueB = gwQuad(0.0f, -1.5f + 0.5f * hB, -3.0f, 2.0f, hB);
            OverlayGiveWaySubtitle rc;
            overlayGiveWaySubtitleReset(&rc);
            overlayGiveWaySubtitleRecord(&rc, &cueA, OVERLAY_GIVEWAY_SUB_CROPPED, fr[k][0]);
            overlayGiveWaySubtitleHold(&rc);
            OverlayGiveWayKeepOut kc;
            CHECK(overlayGiveWayKeepOutBuild(&rc, fr[k][1], eye0, OVERLAY_GIVEWAY_MARGIN_DEG, &kc)
                  == 1);
            CHECK(overlayGiveWayKeepOutCovers(&kc, &cueB, OVERLAY_GIVEWAY_SUB_CROPPED, fr[k][1])
                  == 1);
            // Not the old cue's height where the new one is shorter: a strip 2 deg over the top
            // of the new text, under the old one's, is clear of it
            if (hA - hB > 0.15f) {
                float y = -1.5f + hB + 3.0f * tanf(2.0f * (float)M_PI / 180.0f);
                OverlaySurfaceGeom strip = gwQuad(0.0f, y, -3.0f, 0.2f, 0.01f);
                CHECK(y < -1.5f + hA);
                CHECK(overlayGiveWayKeepOutCovers(&kc, &strip, OVERLAY_GIVEWAY_SUB_PANEL, 1.0f)
                      == 0);
                strip = gwQuad(0.0f, -1.5f + 0.5f * hB, -3.0f, 0.2f, 0.01f);
                CHECK(overlayGiveWayKeepOutCovers(&kc, &strip, OVERLAY_GIVEWAY_SUB_PANEL, 1.0f)
                      == 1);
            }
            // The next frame, recorded as drawn, carries no motion from the old cue's surface
            overlayGiveWaySubtitleRecord(&rc, &cueB, OVERLAY_GIVEWAY_SUB_CROPPED, fr[k][1]);
            CHECK(rc.prevValid == (fabsf(fr[k][0] - fr[k][1]) <= 1e-4f ? 1 : 0));
        }
    }

    // 6. Each eye's parallax shift is given way to: a comment just clear of them with no parallax
    //    is over them in one eye with it
    {
        // Its right end 2.7 deg short of their left edge (1.7 past the margin) with no parallax;
        // a 7 deg parallax shifts each eye's copy 3.5 deg of the texture's average (3.7 there)
        float uEdge = 0.5f + (-1.0f / 3.0f) * 2.5f / 4.0f;
        float gap = 0.0331f;
        DanmakuGpuInstance it = gwOne(uEdge - 0.06f - gap, 3, 1u), base = it;
        OverlayDanmakuGiveWay g;
        overlayDanmakuGiveWayReset(&g);
        CHECK(overlayDanmakuGiveWayStep(&g, &ko, &bandQ, zw, zh, 0.0f, dt, &it, 1) == 0);
        it = base;
        it.phiDeg = 2.0f * (OVERLAY_GIVEWAY_MARGIN_DEG + 2.5f);
        overlayDanmakuGiveWayReset(&g);
        CHECK(overlayDanmakuGiveWayStep(&g, &ko, &bandQ, zw, zh, 0.0f, dt, &it, 1) == 1);
        CHECK(it.colorAlpha[3] <= OVERLAY_GIVEWAY_ALPHA * 0.8f + 1e-6f);
    }

    // 7. Where the subtitles go next: a glide is carried on a frame (the keep-out covers where
    //    they are drawn next, and where they were the frame before), a jump is not (they are
    //    drawn where they land, over comments put down as they get there), nor a change of kind
    {
        OverlaySurfaceGeom a = sub, b = sub, c = sub;
        b.quadPose.position.y -= 0.1f;
        c.quadPose.position.y -= 0.2f;
        OverlayGiveWaySubtitle r;
        overlayGiveWaySubtitleReset(&r);
        overlayGiveWaySubtitleRecord(&r, &b, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f);
        OverlayGiveWayKeepOut kk;
        CHECK(overlayGiveWayKeepOutBuild(&r, 1.0f, eye0, OVERLAY_GIVEWAY_MARGIN_DEG, &kk) == 1);
        CHECK(overlayGiveWayKeepOutCovers(&kk, &b, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f) == 1);
        CHECK(overlayGiveWayKeepOutCovers(&kk, &c, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f) == 0);
        overlayGiveWaySubtitleReset(&r);
        overlayGiveWaySubtitleRecord(&r, &a, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f);
        overlayGiveWaySubtitleRecord(&r, &b, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f);
        CHECK(r.prevValid == 1);
        CHECK(overlayGiveWayKeepOutBuild(&r, 1.0f, eye0, OVERLAY_GIVEWAY_MARGIN_DEG, &kk) == 1);
        CHECK(overlayGiveWayKeepOutCovers(&kk, &b, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f) == 1);
        CHECK(overlayGiveWayKeepOutCovers(&kk, &c, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f) == 1);
        CHECK(overlayGiveWayKeepOutCovers(&kk, &a, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f) == 1);
        // Between cues where they were is held, not their motion: the next cue's first frame
        // keeps out where the last one was drawn, not where its glide was going
        overlayGiveWaySubtitleHold(&r);
        CHECK(r.valid == 1 && r.prevValid == 0);
        CHECK(overlayGiveWayKeepOutBuild(&r, 1.0f, eye0, OVERLAY_GIVEWAY_MARGIN_DEG, &kk) == 1);
        CHECK(overlayGiveWayKeepOutCovers(&kk, &b, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f) == 1);
        CHECK(overlayGiveWayKeepOutCovers(&kk, &c, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f) == 0);
        {
            // and a comment over that place is down on that first frame, at once, not faded
            OverlayDanmakuGiveWay g;
            overlayDanmakuGiveWayReset(&g);
            DanmakuGpuInstance it = gwOne(0.47f, 6, 1u);
            CHECK(overlayDanmakuGiveWayStep(&g, &kk, &bandQ, zw, zh, 0.0f, dt, &it, 1) == 1);
            CHECK(it.colorAlpha[3] <= OVERLAY_GIVEWAY_ALPHA * 0.8f + 1e-6f);
        }
        overlayGiveWaySubtitleRecord(&r, &b, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f);
        CHECK(r.prevValid == 1);
        // A jump of 0.5 m: where they are now, not further on
        OverlaySurfaceGeom j = sub, j2 = sub;
        j.quadPose.position.y -= 0.5f;
        j2.quadPose.position.y -= 1.0f;
        overlayGiveWaySubtitleReset(&r);
        overlayGiveWaySubtitleRecord(&r, &a, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f);
        overlayGiveWaySubtitleRecord(&r, &j, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f);
        CHECK(overlayGiveWayKeepOutBuild(&r, 1.0f, eye0, OVERLAY_GIVEWAY_MARGIN_DEG, &kk) == 1);
        CHECK(overlayGiveWayKeepOutCovers(&kk, &j, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f) == 1);
        CHECK(overlayGiveWayKeepOutCovers(&kk, &a, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f) == 0);
        CHECK(overlayGiveWayKeepOutCovers(&kk, &j2, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f) == 0);
        overlayGiveWaySubtitleRecord(&r, &j, OVERLAY_GIVEWAY_SUB_PANEL, 1.0f);
        CHECK(r.prevValid == 0);
        // Nothing recorded, or nothing to build from (held or not)
        overlayGiveWaySubtitleReset(&r);
        overlayGiveWaySubtitleHold(&r);
        overlayGiveWaySubtitleHold(NULL);
        CHECK(r.valid == 0);
        CHECK(overlayGiveWayKeepOutBuild(&r, 1.0f, eye0, OVERLAY_GIVEWAY_MARGIN_DEG, &kk) == 0);
        CHECK(kk.valid == 0);
        CHECK(overlayGiveWayKeepOutCovers(&kk, &a, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f) == 0);
        CHECK(overlayGiveWayKeepOutCovers(NULL, &a, OVERLAY_GIVEWAY_SUB_SLOT, 1.0f) == 0);
        CHECK(overlayDanmakuGiveWayStep(NULL, &ko, &bandQ, zw, zh, 0.0f, dt, NULL, 0) == 0);
    }

    // 8. Seen from a head moved off them, the box follows: from 0.4 m to the right of the
    //    origin a comment straight ahead of the origin view of them is clear by more than that
    {
        Vec3 eyeR = { 0.4f, 0.0f, 0.0f };
        OverlayGiveWayKeepOut kr;
        CHECK(overlayGiveWayKeepOutBuild(&rec, 1.0f, eyeR, OVERLAY_GIVEWAY_MARGIN_DEG, &kr) == 1);
        float lo = 0.0f, la = 0.0f;
        Vec3 subCentre = { 0.0f, -1.2f, -3.0f };
        CHECK(overlayGiveWayLonLat(&kr, subCentre, &lo, &la) == 1);
        CHECK(fabsf(lo) < 1e-4f);
        CHECK(overlayGiveWayLonLat(&kr, eyeR, &lo, &la) == 0);
    }
}

// B5 helpers: a signature of what the band texture is drawn from (comment rects and alphas, band
// width, backing hole), and auto-placement inputs with the real screen / stack clearance
static uint32_t b5Sig(const DanmakuGpuInstance* inst, int n, const OverlaySurroundBandFrame* bf,
                      const OverlaySurroundClearance* clr, float zoneVMin) {
    uint32_t h = 2166136261u;
    float hole[4];
    overlaySurroundClearanceBackingHole(bf, clr, zoneVMin, hole);
    float extra[5] = { bf->bandWidthDeg, hole[0], hole[1], hole[2], hole[3] };
    const unsigned char* p = (const unsigned char*)extra;
    for (size_t k = 0; k < sizeof(extra); k++) h = (h ^ p[k]) * 16777619u;
    for (int i = 0; i < n; i++) {
        float f[5] = { inst[i].rect[0], inst[i].rect[1], inst[i].rect[2], inst[i].rect[3],
                       inst[i].colorAlpha[3] };
        p = (const unsigned char*)f;
        for (size_t k = 0; k < sizeof(f); k++) h = (h ^ p[k]) * 16777619u;
    }
    return h;
}
typedef struct {
    Vec3 anchor;
    XrPosef screenPose;
    float screenYawDeg;
    float distM;
    OverlayDanmakuZoneLayout lay;
    OverlaySurroundClearance clr;
} B5Scene;
static void b5AutoScene(B5Scene* sc, float screenDx) {
    const float deg2rad = (float)M_PI / 180.0f;
    const float aspect = 9.0f / 16.0f;
    memset(sc, 0, sizeof(*sc));
    sc->anchor = (Vec3){ 0.05f, 1.6f, -0.02f };
    sc->screenYawDeg = 12.0f;
    sc->distM = 3.0f;
    const float sFov = 50.0f;
    const float sW = screenFlatWidth(sFov, sc->distM);
    const float sH = sW * aspect;
    sc->screenPose.orientation = axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, sc->screenYawDeg * deg2rad);
    sc->screenPose.position.x = sc->anchor.x - sc->distM * sinf(sc->screenYawDeg * deg2rad) + screenDx;
    sc->screenPose.position.y = sc->anchor.y;
    sc->screenPose.position.z = sc->anchor.z - sc->distM * cosf(sc->screenYawDeg * deg2rad);
    OverlaySurroundEdgeProfile scrProf, stackProf;
    overlayComputeScreenBottomEdgeProfile(sc->anchor, sc->screenPose, sW, sH, 0.0f, 0, &scrProf);
    overlayComputeUnderScreenStackBottomEdgeProfile(sc->anchor, sc->screenPose, sW, 0.0f, 0,
                                                    sc->distM, -24.0f, &stackProf);
    OverlayDanmakuZoneConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.requestedPos = DANMAKU_POS_SURROUND;
    cfg.screenFovDeg = sFov;
    cfg.screenVFovDeg = overlayVerticalFovDeg(sFov, aspect);
    cfg.screenDistM = sc->distM;
    cfg.cylinderSupported = 1;
    cfg.fontDeg = 1.4f;
    cfg.requestedRows = 3;
    cfg.hasScreenBotProfile = 1;
    cfg.screenBotProfile = scrProf;
    cfg.hasUnderScreenStackBotProfile = 1;
    cfg.underScreenStackBotProfile = stackProf;
    overlayResolveDanmakuZone(&cfg, &sc->lay);
    sc->clr.active = 1;
    sc->clr.screenBot = scrProf;
    sc->clr.hasStackBot = 1;
    sc->clr.stackBot = stackProf;
}
// Static comments: n items over the layout's rows, x spread over the window, tagged by index
static void b5Items(const OverlayDanmakuZoneLayout* lay, DanmakuGpuInstance* inst, int n,
                    int rows, float xShift) {
    float rowH = (1.0f - 2.0f * lay->texMarginV) / (float)rows;
    uint32_t r = 12345u;
    for (int i = 0; i < n; i++) {
        memset(&inst[i], 0, sizeof(inst[i]));
        r = r * 1103515245u + 12345u;
        float x = (float)((r >> 8) & 0xFFFF) / 65535.0f;
        r = r * 1103515245u + 12345u;
        float w = 0.02f + 0.05f * (float)((r >> 8) & 0xFFFF) / 65535.0f;
        inst[i].rect[0] = fmodf(x + xShift, 1.1f) - 0.05f;
        inst[i].rect[1] = lay->texMarginV + rowH * (float)(i % rows);
        inst[i].rect[2] = w;
        inst[i].rect[3] = rowH;
        inst[i].colorAlpha[0] = (float)i;
        inst[i].colorAlpha[3] = 1.0f;
    }
}
// Cached against exact remap of the same items: worst alpha difference, and items kept by one
// path only with an alpha above 0.02 (counted into *mismatch); rects must agree exactly
static float b5CompareCached(const OverlaySurroundBandFrame* bf, const OverlaySurroundClearance* clr,
                             OverlaySurroundRemapCache* cache, const DanmakuGpuInstance* src,
                             int n, int* mismatch, int* rectDiff) {
    static DanmakuGpuInstance a[512], b[512];
    memcpy(a, src, sizeof(DanmakuGpuInstance) * (size_t)n);
    memcpy(b, src, sizeof(DanmakuGpuInstance) * (size_t)n);
    int na = overlaySurroundRemapInstancesCached(bf, clr, cache, a, n);
    int nb = overlaySurroundRemapInstances(bf, clr, b, n);
    float worst = 0.0f;
    int ia = 0, ib = 0;
    while (ia < na || ib < nb) {
        if (ia < na && ib < nb && a[ia].colorAlpha[0] == b[ib].colorAlpha[0]) {
            float d = fabsf(a[ia].colorAlpha[3] - b[ib].colorAlpha[3]);
            if (d > worst) worst = d;
            if (a[ia].rect[0] != b[ib].rect[0] || a[ia].rect[2] != b[ib].rect[2]) (*rectDiff)++;
            ia++;
            ib++;
        }
        else if (ib < nb && (ia >= na || b[ib].colorAlpha[0] < a[ia].colorAlpha[0])) {
            if (b[ib].colorAlpha[3] > 0.02f) (*mismatch)++;
            ib++;
        }
        else {
            if (a[ia].colorAlpha[3] > 0.02f) (*mismatch)++;
            ia++;
        }
    }
    return worst;
}

// B5: the texture yaw follows the level yaw in elevation-dependent steps bounded so the rigid
// normal-to-normal residual (overlaySurroundApplyLevelResidual) keeps every comment's world
// azimuth within 0.05 deg (actually <= 0.015 deg) across the full 150 deg band. Near the horizon
// (|e| small) larger steps (up to 2 deg at e = 0) avoid redundant redraws on static content; at
// steeper elevations (e.g. -28..-70 deg) the step tightens below the 0.05 deg head-yaw deadband
// so comments never drift or ratchet horizontally. The clearance fade tables stay reusable across
// every head turn (they do not depend on band yaw).
static OverlaySurroundRemapCache g_b5Cache;
static void testSurroundTexYawStepsAndRemapCache(void) {
    const float deg2rad = (float)M_PI / 180.0f;
    const float rad2deg = 180.0f / (float)M_PI;

    // 1. Step by band elevation: tight where the band is steep (to bound world-azimuth drift
    //    < 0.015 deg), up to 2 deg at the horizon where the rigid rotation is exact
    CHECK_NEAR(overlaySurroundTexYawStepDeg(0.0f), OVERLAY_SURROUND_TEX_YAW_STEP_MAX_DEG, 1e-6f);
    float s5 = overlaySurroundTexYawStepDeg(-5.0f);
    CHECK(s5 > 0.40f && s5 < 0.65f);
    float s10 = overlaySurroundTexYawStepDeg(10.0f);
    CHECK(s10 > 0.15f && s10 < 0.25f);
    float s28 = overlaySurroundTexYawStepDeg(-28.0f);
    CHECK(s28 > 0.02f && s28 < 0.05f);
    float s50 = overlaySurroundTexYawStepDeg(-50.0f);
    CHECK(s50 > 0.005f && s50 < 0.025f);
    CHECK_NEAR(overlaySurroundTexYawStepDeg(NAN), OVERLAY_SURROUND_TEX_YAW_STEP_MIN_DEG, 1e-6f);
    for (int e = 1; e <= 90; e++) {
        float a = overlaySurroundTexYawStepDeg((float)e);
        CHECK(a <= overlaySurroundTexYawStepDeg((float)(e - 1)) + 1e-6f);
        CHECK(a == overlaySurroundTexYawStepDeg(-(float)e));
        CHECK(a >= OVERLAY_SURROUND_TEX_YAW_STEP_MIN_DEG && a <= OVERLAY_SURROUND_TEX_YAW_STEP_MAX_DEG);
    }

    // 2. Hysteresis: held within a step (also across +-pi), snapped to the level yaw beyond it
    float st = s10 * deg2rad;
    CHECK(overlaySurroundStepTexYaw(0.3f, 10.0f, 0.0f, 0) == 0.3f);
    CHECK(overlaySurroundStepTexYaw(0.3f + 0.9f * st, 10.0f, 0.3f, 1) == 0.3f);
    CHECK(overlaySurroundStepTexYaw(0.3f - 0.9f * st, 10.0f, 0.3f, 1) == 0.3f);
    CHECK(overlaySurroundStepTexYaw(0.3f + 1.1f * st, 10.0f, 0.3f, 1) == 0.3f + 1.1f * st);
    float nearPi = (float)M_PI - 0.2f * st;
    CHECK(overlaySurroundStepTexYaw(-(float)M_PI + 0.3f * st, 10.0f, nearPi, 1) == nearPi);
    CHECK(overlaySurroundStepTexYaw(NAN, 10.0f, 0.4f, 1) == 0.4f);
    CHECK(overlaySurroundStepTexYaw(NAN, 10.0f, 0.4f, 0) == 0.0f);

    // 3. Static content, a 30 deg head turn in 0.05 deg steps:
    //    near the horizon (e = -5 deg), stepping cuts texture redraws by ~10x while staying
    //    drift-free; on the steep auto band (e < -28 deg), texYaw follows every 0.05 deg step
    //    so world azimuth never drifts.
    B5Scene sc;
    b5AutoScene(&sc, 0.0f);
    CHECK(sc.lay.effectivePos == DANMAKU_POS_SURROUND && sc.lay.surroundManual == 0);
    float eC = 0.5f * (sc.lay.topElevDeg + sc.lay.botElevDeg);
    CHECK(eC < -28.0f);
    float stepC = overlaySurroundTexYawStepDeg(eC);
    static DanmakuGpuInstance src[400], work[400];
    b5Items(&sc.lay, src, 120, sc.lay.rows, 0.0f);
    {
        memset(&g_b5Cache, 0, sizeof(g_b5Cache));
        uint32_t prevBefore = 0, prevAfter = 0;
        int changesBefore = 0, changesAfter = 0;
        float tex = 0.0f;
        int texValid = 0;
        for (int k = 0; k <= 600; k++) {
            float level = (sc.screenYawDeg + 0.05f * (float)k) * deg2rad;
            OverlaySurroundBandFrame bf;
            CHECK(overlayComputeSurroundBandFrame(sc.anchor, sc.screenPose, &sc.lay, level, &bf) == 1);
            memcpy(work, src, sizeof(DanmakuGpuInstance) * 120);
            int n = overlaySurroundRemapInstances(&bf, &sc.clr, work, 120);
            uint32_t sb = b5Sig(work, n, &bf, &sc.clr, sc.lay.texMarginV);
            if (k > 0 && sb != prevBefore) changesBefore++;
            prevBefore = sb;

            tex = overlaySurroundStepTexYaw(level, eC, tex, texValid);
            texValid = 1;
            CHECK(fabsf(level - tex) <= stepC * deg2rad + 1e-6f);
            CHECK(overlayComputeSurroundBandFrame(sc.anchor, sc.screenPose, &sc.lay, tex, &bf) == 1);
            memcpy(work, src, sizeof(DanmakuGpuInstance) * 120);
            n = overlaySurroundRemapInstancesCached(&bf, &sc.clr, &g_b5Cache, work, 120);
            uint32_t sa = b5Sig(work, n, &bf, &sc.clr, sc.lay.texMarginV);
            if (k > 0 && sa != prevAfter) changesAfter++;
            prevAfter = sa;
        }
        CHECK(changesBefore >= 590);
        CHECK(changesAfter >= 590);
    }
    {
        // Near-horizon band (e = -5 deg): stepped texYaw reduces redraws to ~30/step (~59)
        OverlayDanmakuZoneLayout flatLay;
        b4Layout(&flatLay, -5.0f, 2.0f);
        float stepFlat = overlaySurroundTexYawStepDeg(-5.0f);
        float tex = 0.0f;
        int texValid = 0, texChanges = 0;
        for (int k = 0; k <= 600; k++) {
            float level = (sc.screenYawDeg + 0.05f * (float)k) * deg2rad;
            float nextTex = overlaySurroundStepTexYaw(level, -5.0f, tex, texValid);
            if (texValid && nextTex != tex) texChanges++;
            tex = nextTex;
            texValid = 1;
            CHECK(fabsf(level - tex) <= stepFlat * deg2rad + 1e-6f);
        }
        float effFlatStep = ceilf(stepFlat / 0.05f) * 0.05f;
        CHECK(texChanges >= (int)(30.0f / effFlatStep) - 2);
        CHECK(texChanges <= (int)(30.0f / effFlatStep) + 2);
    }

    // 4. The turned layer: the level band's axis exactly, content within the strict 0.02 deg bound
    {
        const float es[5] = { -50.0f, -28.0f, -10.0f, 10.0f, 40.0f };
        for (int ie = 0; ie < 5; ie++) {
            OverlayDanmakuZoneLayout lay;
            b4Layout(&lay, es[ie], 2.0f);
            float stepDeg = overlaySurroundTexYawStepDeg(es[ie]);
            for (int sgn = -1; sgn <= 1; sgn += 2) {
                float level = 0.4f;
                float tex = level - (float)sgn * 0.999f * stepDeg * deg2rad;
                OverlaySurfaceGeom sT, sL;
                OverlaySurroundBandFrame bT, bL;
                CHECK(overlayComputeSurroundSurfaceAtHeadYaw(sc.anchor, sc.screenPose, 3.0f, 1, &lay,
                                                             tex, &sT) == 1);
                CHECK(overlayComputeSurroundSurfaceAtHeadYaw(sc.anchor, sc.screenPose, 3.0f, 1, &lay,
                                                             level, &sL) == 1);
                CHECK(overlayComputeSurroundBandFrame(sc.anchor, sc.screenPose, &lay, tex, &bT) == 1);
                CHECK(overlayComputeSurroundBandFrame(sc.anchor, sc.screenPose, &lay, level, &bL) == 1);
                OverlaySurfaceGeom before = sT;
                overlaySurroundApplyLevelResidual(&sT, sc.anchor, es[ie], tex, level);
                Vec3 nT = quatRotate(sT.axisPose.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });
                Vec3 nL = quatRotate(sL.axisPose.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });
                Vec3 n0 = quatRotate(before.axisPose.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });
                Vec3 dn = vecSub(n0, nL);
                CHECK(sqrtf(vecDot(dn, dn)) > 1e-4f || fabsf(es[ie]) < 1e-3f);
                CHECK_NEAR(nT.x, nL.x, 2e-5f);
                CHECK_NEAR(nT.y, nL.y, 2e-5f);
                CHECK_NEAR(nT.z, nL.z, 2e-5f);
                CHECK_NEAR(sT.axisPose.position.x, sc.anchor.x, 1e-6f);
                CHECK_NEAR(sT.axisPose.position.y, sc.anchor.y, 1e-6f);
                CHECK_NEAR(sT.axisPose.position.z, sc.anchor.z, 1e-6f);
                Vec3 qd = { sT.quadPose.position.x - sc.anchor.x, sT.quadPose.position.y - sc.anchor.y,
                            sT.quadPose.position.z - sc.anchor.z };
                CHECK_NEAR(sqrtf(vecDot(qd, qd)), sT.radius, 1e-4f);
                CHECK(sT.radius == sL.radius && sT.centralAngle == before.centralAngle);
                double nearMax = 0.0, farMax = 0.0, azMax = 0.0;
                for (int d = -75; d <= 75; d++) {
                    float A = level * rad2deg + (float)d;
                    float thT = overlaySurroundBandAngleForAzimuth(es[ie], 0.0f, A - tex * rad2deg);
                    float thL = overlaySurroundBandAngleForAzimuth(es[ie], 0.0f, A - level * rad2deg);
                    B4V pT = b4CylPoint(&sT, (thT - bT.bandCenterDeg) * deg2rad, 0.0);
                    B4V pL = b4CylPoint(&sL, (thL - bL.bandCenterDeg) * deg2rad, 0.0);
                    B4V a = { pT.x - sc.anchor.x, pT.y - sc.anchor.y, pT.z - sc.anchor.z };
                    B4V b = { pL.x - sc.anchor.x, pL.y - sc.anchor.y, pL.z - sc.anchor.z };
                    double azT = atan2(-a.x, -a.z) * 180.0 / M_PI;
                    double dAzT = azT - A;
                    while (dAzT > 180.0) dAzT -= 360.0;
                    while (dAzT < -180.0) dAzT += 360.0;
                    if (fabs(dAzT) > azMax) azMax = fabs(dAzT);
                    double azL = atan2(-b.x, -b.z) * 180.0 / M_PI;
                    double dAz = azL - A;
                    while (dAz > 180.0) dAz -= 360.0;
                    while (dAz < -180.0) dAz += 360.0;
                    CHECK(fabs(dAz) < 0.01);
                    double c = (a.x * b.x + a.y * b.y + a.z * b.z)
                            / sqrt((a.x * a.x + a.y * a.y + a.z * a.z) * (b.x * b.x + b.y * b.y + b.z * b.z));
                    double ang = acos(c > 1.0 ? 1.0 : c) * 180.0 / M_PI;
                    if (d >= -30 && d <= 30) { if (ang > nearMax) nearMax = ang; }
                    else if (ang > farMax) farMax = ang;
                }
                CHECK(azMax <= 0.015);
                CHECK(nearMax <= 0.02);
                CHECK(farMax <= 0.02);
            }
        }
        // Nothing to turn, or nothing finite to turn by: unchanged
        OverlayDanmakuZoneLayout lay;
        b4Layout(&lay, -28.0f, 2.0f);
        OverlaySurfaceGeom s0, s1;
        CHECK(overlayComputeSurroundSurfaceAtHeadYaw(sc.anchor, sc.screenPose, 3.0f, 1, &lay, 0.2f, &s0) == 1);
        s1 = s0;
        overlaySurroundApplyLevelResidual(&s1, sc.anchor, -28.0f, 0.2f, 0.2f);
        CHECK(memcmp(&s0, &s1, sizeof(s0)) == 0);
        overlaySurroundApplyLevelResidual(&s1, sc.anchor, -28.0f, 0.2f, NAN);
        CHECK(memcmp(&s0, &s1, sizeof(s0)) == 0);
        overlaySurroundApplyLevelResidual(&s1, sc.anchor, NAN, 0.2f, 0.21f);
        CHECK(memcmp(&s0, &s1, sizeof(s0)) == 0);
        overlaySurroundApplyLevelResidual(NULL, sc.anchor, -28.0f, 0.2f, 0.21f);
    }

    // 5. Cached fade against the exact one: 400 comments, head yaws across +-60 deg, scrolled
    {
        memset(&g_b5Cache, 0, sizeof(g_b5Cache));
        float worst = 0.0f;
        int mismatch = 0, rectDiff = 0, compared = 0;
        for (int k = -60; k <= 60; k += 3) {
            float yaw = (sc.screenYawDeg + (float)k + 0.37f) * deg2rad;
            OverlaySurroundBandFrame bf;
            CHECK(overlayComputeSurroundBandFrame(sc.anchor, sc.screenPose, &sc.lay, yaw, &bf) == 1);
            for (int sh = 0; sh < 5; sh++) {
                b5Items(&sc.lay, src, 400, sc.lay.rows, 0.0137f * (float)sh);
                float w = b5CompareCached(&bf, &sc.clr, &g_b5Cache, src, 400, &mismatch, &rectDiff);
                if (w > worst) worst = w;
                compared++;
            }
        }
        CHECK(compared == 41 * 5);
        CHECK(worst <= 0.01f);
        CHECK(mismatch == 0);
        CHECK(rectDiff == 0);
        CHECK(g_b5Cache.exactCalls == 1);    // the first call (no band shape yet)
    }

    // 6. Nothing computed while nothing changes; a head turn computes almost nothing
    {
        memset(&g_b5Cache, 0, sizeof(g_b5Cache));
        b5Items(&sc.lay, src, 400, sc.lay.rows, 0.0f);
        OverlaySurroundBandFrame bf;
        CHECK(overlayComputeSurroundBandFrame(sc.anchor, sc.screenPose, &sc.lay,
                                              sc.screenYawDeg * deg2rad, &bf) == 1);
        for (int k = 0; k < 3; k++) {
            memcpy(work, src, sizeof(work));
            overlaySurroundRemapInstancesCached(&bf, &sc.clr, &g_b5Cache, work, 400);
        }
        long rows0 = g_b5Cache.rowSamplesComputed, ceil0 = g_b5Cache.ceilSamplesComputed;
        long exact0 = g_b5Cache.exactCalls;
        CHECK(rows0 > 0 && ceil0 > 0);
        for (int k = 0; k < 10; k++) {
            memcpy(work, src, sizeof(work));
            overlaySurroundRemapInstancesCached(&bf, &sc.clr, &g_b5Cache, work, 400);
        }
        CHECK(g_b5Cache.rowSamplesComputed == rows0);
        CHECK(g_b5Cache.ceilSamplesComputed == ceil0);
        // 30 deg head turn, texture yaw in steps: only band angles / azimuths newly in reach
        float tex = sc.screenYawDeg * deg2rad;
        long exactEvals = 0;
        for (int k = 0; k <= 600; k++) {
            float level = (sc.screenYawDeg + 0.05f * (float)k) * deg2rad;
            tex = overlaySurroundStepTexYaw(level, eC, tex, 1);
            CHECK(overlayComputeSurroundBandFrame(sc.anchor, sc.screenPose, &sc.lay, tex, &bf) == 1);
            memcpy(work, src, sizeof(work));
            overlaySurroundRemapInstancesCached(&bf, &sc.clr, &g_b5Cache, work, 400);
            exactEvals += 400 * 6;   // what the exact path evaluates at most per frame
        }
        long newRows = g_b5Cache.rowSamplesComputed - rows0;
        long newCeil = g_b5Cache.ceilSamplesComputed - ceil0;
        CHECK(g_b5Cache.exactCalls == exact0);
        CHECK(newRows <= 4L * 36L * 2L);          // ~30 new 1 deg samples per row
        CHECK(newCeil <= 2L * 330L);              // ~30 deg of new 0.1 deg ceiling samples
        CHECK((newRows + newCeil) * 100L < exactEvals);
        // The screen moves: that frame reads the ceiling directly (still matching the exact fade),
        // the next refills the table; a new band shape takes the exact path
        B5Scene moved;
        b5AutoScene(&moved, 0.01f);
        CHECK(overlayComputeSurroundBandFrame(moved.anchor, moved.screenPose, &sc.lay, tex, &bf) == 1);
        long ceilBefore = g_b5Cache.ceilSamplesComputed;
        int mismatch = 0, rectDiff = 0;
        float w = b5CompareCached(&bf, &moved.clr, &g_b5Cache, src, 400, &mismatch, &rectDiff);
        CHECK(g_b5Cache.ceilSamplesComputed == ceilBefore);
        CHECK(g_b5Cache.clrStable == 0);
        w = fmaxf(w, b5CompareCached(&bf, &moved.clr, &g_b5Cache, src, 400, &mismatch, &rectDiff));
        CHECK(g_b5Cache.clrStable == 1);
        CHECK(g_b5Cache.ceilSamplesComputed > ceilBefore);
        CHECK(w <= 0.01f && mismatch == 0 && rectDiff == 0);
        OverlayDanmakuZoneLayout taller = sc.lay;
        taller.topElevDeg += 1.0f;
        taller.heightDeg += 1.0f;
        CHECK(overlayComputeSurroundBandFrame(moved.anchor, moved.screenPose, &taller, tex, &bf) == 1);
        memcpy(work, src, sizeof(work));
        static DanmakuGpuInstance ref[400];
        memcpy(ref, src, sizeof(ref));
        long exactBefore = g_b5Cache.exactCalls;
        int na = overlaySurroundRemapInstancesCached(&bf, &moved.clr, &g_b5Cache, work, 400);
        int nb = overlaySurroundRemapInstances(&bf, &moved.clr, ref, 400);
        CHECK(g_b5Cache.exactCalls == exactBefore + 1);
        CHECK(na == nb && memcmp(work, ref, sizeof(DanmakuGpuInstance) * (size_t)na) == 0);
    }

    // 7. More row tops in one frame than the tables hold, a band whose lower rows pass under the
    //    nadir, no cache and no clearance: all as the exact path
    {
        memset(&g_b5Cache, 0, sizeof(g_b5Cache));
        OverlaySurroundBandFrame bf;
        CHECK(overlayComputeSurroundBandFrame(sc.anchor, sc.screenPose, &sc.lay,
                                              (sc.screenYawDeg + 5.0f) * deg2rad, &bf) == 1);
        int rowsMany = OVERLAY_SURROUND_ENV_ROWS + 8;
        int mismatch = 0, rectDiff = 0;
        float worst = 0.0f;
        for (int k = 0; k < 3; k++) {
            b5Items(&sc.lay, src, 400, rowsMany, 0.01f * (float)k);
            for (int i = 0; i < 400; i++) src[i].rect[3] = 0.03f;
            worst = fmaxf(worst, b5CompareCached(&bf, &sc.clr, &g_b5Cache, src, 400, &mismatch, &rectDiff));
        }
        CHECK(worst <= 0.01f && mismatch == 0 && rectDiff == 0);

        OverlaySurroundBandFrame deep = bf;
        deep.centerElevDeg = -70.0f;
        deep.halfSpanDeg = 30.0f;
        OverlaySurroundClearance high = sc.clr;
        for (int i = 0; i < high.screenBot.count; i++) high.screenBot.worldElevDeg[i] = -60.0f;
        for (int i = 0; i < high.stackBot.count; i++) high.stackBot.worldElevDeg[i] = -66.0f;
        mismatch = rectDiff = 0;
        worst = 0.0f;
        for (int k = 0; k < 3; k++) {
            b5Items(&sc.lay, src, 400, 6, 0.01f * (float)k);
            worst = fmaxf(worst, b5CompareCached(&deep, &high, &g_b5Cache, src, 400, &mismatch, &rectDiff));
        }
        CHECK(worst <= 0.01f && mismatch == 0 && rectDiff == 0);

        b5Items(&sc.lay, src, 400, sc.lay.rows, 0.0f);
        static DanmakuGpuInstance ref[400];
        memcpy(work, src, sizeof(work));
        memcpy(ref, src, sizeof(ref));
        int na = overlaySurroundRemapInstancesCached(&bf, &sc.clr, NULL, work, 400);
        int nb = overlaySurroundRemapInstances(&bf, &sc.clr, ref, 400);
        CHECK(na == nb && memcmp(work, ref, sizeof(DanmakuGpuInstance) * (size_t)na) == 0);
        memcpy(work, src, sizeof(work));
        memcpy(ref, src, sizeof(ref));
        na = overlaySurroundRemapInstancesCached(&bf, NULL, &g_b5Cache, work, 400);
        nb = overlaySurroundRemapInstances(&bf, NULL, ref, 400);
        CHECK(na == nb && memcmp(work, ref, sizeof(DanmakuGpuInstance) * (size_t)na) == 0);
        CHECK(overlaySurroundRemapInstancesCached(&bf, &sc.clr, &g_b5Cache, work, 0) == 0);
        CHECK(overlaySurroundRemapInstancesCached(&bf, &sc.clr, &g_b5Cache, NULL, 4) == 0);
    }
}

// Near screen review: an automatic surround band keeps its 0.8 m minimum radius, so in front of a
// screen nearer than 1.2 m it cannot stay OVERLAY_SURROUND_SCREEN_MARGIN_M in front of the picture
// (behind it below 0.8 m). Automatic SURROUND resolves there to the ABOVE strip, flagged and not
// draggable; a band the user placed keeps its radius.
static void nearSurroundCfg(OverlayDanmakuZoneConfig* c, float distM) {
    memset(c, 0, sizeof(*c));
    c->requestedPos = DANMAKU_POS_SURROUND;
    c->screenFovDeg = 50.0f;
    c->screenVFovDeg = 28.125f;
    c->screenDistM = distM;
    c->cylinderSupported = 1;
    c->fontDeg = 1.4f;
    c->requestedOverhangDeg = OVERLAY_STRIP_DEFAULT_OVERHANG_DEG;
    c->requestedGapDeg = OVERLAY_STRIP_DEFAULT_GAP_DEG;
    c->requestedRows = 2;
}

static void testSurroundBandDroppedInFrontOfNearScreen(void) {
    CHECK_NEAR(OVERLAY_SURROUND_NEAR_SCREEN_M, 1.2f, 1e-6f);
    CHECK(DANMAKU_CLAMP_SURROUND_NEAR != 0);
    CHECK((DANMAKU_CLAMP_SURROUND_NEAR & (DANMAKU_CLAMP_DIST | DANMAKU_CLAMP_INSIDE
            | DANMAKU_CLAMP_TOP_LIMIT | DANMAKU_CLAMP_BOT_LIMIT | DANMAKU_CLAMP_FALLBACK_ABOVE
            | DANMAKU_CLAMP_NO_CYL | DANMAKU_CLAMP_ROOM_WIDTH | DANMAKU_CLAMP_FALLBACK_BELOW)) == 0);

    // Before the fix every distance kept the band: at 0.5 m it was 0.3 m behind the screen and
    // from 0.8 to 1.2 m it was 0 to 0.4 m in front of it. Sweep 0.50 .. 3.00 m in 1 cm steps.
    int bandBreaksMargin = 0, strips = 0, bands = 0, flagMismatch = 0, notIdentical = 0;
    float worstBandMarginM = 1e9f;
    for (int i = 0; i <= 250; i++) {
        float d = 0.5f + 0.01f * (float)i;
        OverlayDanmakuZoneConfig c;
        nearSurroundCfg(&c, d);
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&c, &lay);
        int near = d < 1.2f - 1e-4f;
        if (overlaySurroundAutoTooNear(d) != near) flagMismatch++;
        if (lay.effectivePos == DANMAKU_POS_SURROUND) {
            bands++;
            float margin = d - lay.surroundRadiusM;
            if (margin < worstBandMarginM) worstBandMarginM = margin;
            if (margin < OVERLAY_SURROUND_SCREEN_MARGIN_M - 1e-5f) bandBreaksMargin++;
            if ((lay.clampMask & DANMAKU_CLAMP_SURROUND_NEAR) != 0) flagMismatch++;
            if (near) flagMismatch++;
        }
        else {
            strips++;
            if (!near || (lay.clampMask & DANMAKU_CLAMP_SURROUND_NEAR) == 0) flagMismatch++;
            // The stand-in is exactly the ABOVE strip for the same screen, plus the flag
            OverlayDanmakuZoneConfig a = c;
            a.requestedPos = DANMAKU_POS_ABOVE;
            OverlayDanmakuZoneLayout above;
            overlayResolveDanmakuZone(&a, &above);
            above.clampMask |= DANMAKU_CLAMP_SURROUND_NEAR;
            if (memcmp(&above, &lay, sizeof(lay)) != 0) notIdentical++;
        }
    }
    printf("near-screen band: %d band distances (worst margin %.3f m), %d strip distances\n",
           bands, worstBandMarginM, strips);
    CHECK(bandBreaksMargin == 0);
    CHECK(flagMismatch == 0);
    CHECK(notIdentical == 0);
    CHECK(strips == 70);   // 0.50 .. 1.19 m
    CHECK(bands == 181);   // 1.20 .. 3.00 m
    CHECK_NEAR(worstBandMarginM, OVERLAY_SURROUND_SCREEN_MARGIN_M, 1e-5f);

    // The boundary: exactly 1.2 m keeps the band at 0.8 m (the full margin), 1.19 m drops it
    OverlayDanmakuZoneConfig c;
    OverlayDanmakuZoneLayout lay;
    nearSurroundCfg(&c, 1.2f);
    overlayResolveDanmakuZone(&c, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_SURROUND);
    CHECK_NEAR(lay.surroundRadiusM, OVERLAY_SURROUND_RADIUS_MIN_M, 1e-6f);
    nearSurroundCfg(&c, 1.19f);
    overlayResolveDanmakuZone(&c, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_ABOVE);
    CHECK((lay.clampMask & DANMAKU_CLAMP_SURROUND_NEAR) != 0);
    CHECK(lay.surroundManual == 0 && lay.surroundRadiusM == 0.0f);

    // An unset or broken distance reads as 3 m, like overlaySurroundRadiusM
    float odd[3] = { 0.0f, -1.0f, NAN };
    for (int i = 0; i < 3; i++) {
        CHECK(overlaySurroundAutoTooNear(odd[i]) == 0);
        nearSurroundCfg(&c, odd[i]);
        overlayResolveDanmakuZone(&c, &lay);
        CHECK(lay.effectivePos == DANMAKU_POS_SURROUND);
        CHECK_NEAR(lay.surroundRadiusM, OVERLAY_SURROUND_RADIUS_MAX_M, 1e-6f);
    }

    // A band the user placed keeps its own radius in front of a near screen
    nearSurroundCfg(&c, 0.6f);
    c.surroundManual = 1;
    c.surroundElevDeg = -30.0f;
    c.surroundRadiusM = 2.5f;
    overlayResolveDanmakuZone(&c, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_SURROUND);
    CHECK(lay.surroundManual == 1);
    CHECK_NEAR(lay.surroundRadiusM, 2.5f, 1e-6f);
    CHECK((lay.clampMask & DANMAKU_CLAMP_SURROUND_NEAR) == 0);

    // The side latch path drops the same way, and the band comes back once the screen is pushed out
    DanmakuStripSideState side;
    overlayStripSideInit(&side);
    nearSurroundCfg(&c, 0.9f);
    overlayResolveDanmakuZoneWithSideLatch(&c, &side, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_ABOVE);
    CHECK((lay.clampMask & DANMAKU_CLAMP_SURROUND_NEAR) != 0);
    nearSurroundCfg(&c, 1.5f);
    overlayResolveDanmakuZoneWithSideLatch(&c, &side, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_SURROUND);
    CHECK_NEAR(lay.surroundRadiusM, 1.1f, 1e-5f);
    CHECK((lay.clampMask & DANMAKU_CLAMP_SURROUND_NEAR) == 0);

    // A high near screen with no room above takes the usual ABOVE -> BELOW fallback, still flagged
    nearSurroundCfg(&c, 0.9f);
    c.screenCenterElevDeg = 40.0f;
    overlayResolveDanmakuZone(&c, &lay);
    CHECK(lay.effectivePos == DANMAKU_POS_BELOW);
    CHECK((lay.clampMask & DANMAKU_CLAMP_FALLBACK_BELOW) != 0);
    CHECK((lay.clampMask & DANMAKU_CLAMP_SURROUND_NEAR) != 0);

    // Depth: the strip stand-in is layered as a strip at the screen, not at the 0.8 m band radius
    OverlayDepthLayers dl;
    overlayComputeDepthLayersPctForViewer(0.0f, 1, 20.0f, 10.0f, 0.9f, 0.9f, DANMAKU_POS_ABOVE, 0, &dl);
    CHECK(dl.farDistM > 0.85f && dl.farDistM <= 0.9f + 1e-4f);

    // The stand-in strip is not draggable (its width, gap and rows would land in the ABOVE
    // settings); the same strip without the flag is
    nearSurroundCfg(&c, 0.9f);
    overlayResolveDanmakuZone(&c, &lay);
    for (int flagged = 1; flagged >= 0; flagged--) {
        DanmakuZoneDragState ds;
        danmakuZoneDragInit(&ds);
        DanmakuZoneDragInput din;
        DanmakuZoneDragOutput dout;
        memset(&din, 0, sizeof(din));
        memset(&dout, 0, sizeof(dout));
        din.eligible = 1;
        din.triggerAdjustEnabled = 1;
        din.rayHitsOffPictureZone = 1;
        din.layout = lay;
        if (!flagged) din.layout.clampMask &= ~DANMAKU_CLAMP_SURROUND_NEAR;
        din.curOverhangDeg = lay.overhangDeg;
        din.curGapDeg = lay.gapDeg;
        din.curRows = lay.rows;
        din.nowNs = 1000000000LL;
        din.dt = 0.016f;
        din.aimElevDeg = 20.0f;
        din.gripDown = 1;
        overlayStepDanmakuZoneDrag(&ds, &din, &dout);
        CHECK(dout.active == !flagged);
        CHECK(dout.claimRay == !flagged);
        din.nowNs += 200000000LL;
        din.rStickX = 1.0f;
        overlayStepDanmakuZoneDrag(&ds, &din, &dout);
        CHECK(ds.active == !flagged);
        if (flagged) {
            CHECK(dout.hover == 0 && dout.started == 0 && dout.saved == 0);
        }
    }
}

// The near-screen fallback through the renderer's own path, frame by frame: the stick's stamp
// (screenSetDistStamp / screenSetDistRead, what xr_layers.c reads into ctx->screenSetDistM), the
// latch (overlaySurroundNearStep), the resolve (overlayResolveDanmakuZoneWithSideLatch, with the
// held head distance still sizing the band), the 200 ms position fade (overlayPosFadeStepEffective)
// and what is published to Kotlin (the effective position and the latch). Before: the choice read
// the held head distance at a hard 1.2 m, so at the detent 1 mm of lean gave the strip where
// Kotlin (reading the palette's 1.2 m) gave the band, 1.3 m leaning in 0.3 m and 1.1 m leaning
// back 0.3 m swapped them, a screen nudged 1.199/1.201 flickered (fade down to 0.31) and every
// published swap wiped the comments on screen.
typedef struct {
    ScreenSetDist stamp;
    ScreenViewDist held;
    int near, seeded;
    DanmakuStripSideState side;
    DanmakuPosFadeState fade;
    int lastPub;
    int pubChanges;
    int heldFrames;
    float minAlpha;
    int disagree;   // published latch differs from the near flag on the published layout
    OverlayDanmakuZoneLayout heldLay;
    int heldNear, hasHeld;
} NearRun;

static void nearRunInit(NearRun* r) {
    memset(r, 0, sizeof(*r));
    overlayStripSideInit(&r->side);
    overlayPosFadeInit(&r->fade);
    r->lastPub = -1;
    r->minAlpha = 1.0f;
}

// One frame: the screen at distance distM straight ahead of the origin, put there by the stick
// when stick != 0 (stamped with stickDistM, the distance from the head at adjust start), the
// head at head. Returns the published effective position.
static int nearRunFrame(NearRun* r, float distM, int stick, float stickDistM, Vec3 head, int manual) {
    XrPosef pose;
    memset(&pose, 0, sizeof(pose));
    pose.orientation.w = 1.0f;
    pose.position.z = -distM;
    if (stick) {
        screenSetDistStamp(&r->stamp, pose, stickDistM);
    }
    float placed = screenSetDistRead(&r->stamp, pose);
    float heldDist = screenViewDistStep(&r->held, pose, head);
    overlaySurroundNearStep(&r->near, &r->seeded, placed);
    OverlayDanmakuZoneConfig c;
    nearSurroundCfg(&c, heldDist);
    c.surroundManual = manual;
    c.surroundElevDeg = -26.0f;
    c.surroundRadiusM = 0.9f;
    c.hasScreenNear = 1;
    c.screenNear = r->near;
    OverlayDanmakuZoneLayout lay;
    overlayResolveDanmakuZoneWithSideLatch(&c, &r->side, &lay);
    int hold = overlayPosFadeStepEffective(&r->fade, lay.effectivePos, 1, 0, 1, 1.0f / 72.0f);
    // As xr_danmaku.c publishes: the held layout and the state it was resolved with while the
    // fade holds, else the live ones
    if (!hold) {
        r->heldLay = lay;
        r->heldNear = r->near;
        r->hasHeld = 1;
    }
    const OverlayDanmakuZoneLayout* pubLay = (hold && r->hasHeld) ? &r->heldLay : &lay;
    int pubNear = (hold && r->hasHeld) ? r->heldNear : r->near;
    int pub = pubLay->effectivePos;
    if (hold) r->heldFrames++;
    if (r->fade.alpha < r->minAlpha) r->minAlpha = r->fade.alpha;
    if (r->lastPub >= 0 && pub != r->lastPub) r->pubChanges++;
    r->lastPub = pub;
    if (!manual) {
        // What Kotlin reads back agrees with the zone it is handed, every frame
        int flagged = (pubLay->clampMask & DANMAKU_CLAMP_SURROUND_NEAR) != 0;
        if (flagged != (pubNear != 0)) r->disagree++;
        if ((pub == DANMAKU_POS_SURROUND) == (pubNear != 0)) r->disagree++;
    }
    return pub;
}

static void testSurroundNearFallbackReadsWherePutAndIsLatched(void) {
    const Vec3 o = { 0.0f, 0.0f, 0.0f };
    CHECK_NEAR(OVERLAY_SURROUND_NEAR_ENTER_M, 1.10f, 1e-6f);
    CHECK(OVERLAY_SURROUND_NEAR_ENTER_M < OVERLAY_SURROUND_NEAR_SCREEN_M);

    // The latch alone: unseeded it starts on the band's side; in below 1.10 m, out at 1.2 m
    {
        int n = 0, sd = 0;
        CHECK(overlaySurroundNearStep(&n, &sd, 1.1998f) == 0);
        CHECK(sd == 1);
        CHECK(overlaySurroundNearStep(&n, &sd, 1.1001f) == 0);
        CHECK(overlaySurroundNearStep(&n, &sd, 1.10f) == 0);
        CHECK(overlaySurroundNearStep(&n, &sd, 1.0999f) == 1);
        CHECK(overlaySurroundNearStep(&n, &sd, 1.15f) == 1);
        CHECK(overlaySurroundNearStep(&n, &sd, 1.1998f) == 1);
        CHECK(overlaySurroundNearStep(&n, &sd, 1.1999f) == 0);
        CHECK(overlaySurroundNearStep(&n, &sd, 1.1998f) == 0);
        CHECK(overlaySurroundNearStep(&n, &sd, 0.9f) == 1);
        CHECK(overlaySurroundNearStep(&n, &sd, 1.2f) == 0);
        // Unset or non-finite reads as 3 m (as the radius does): the band
        CHECK(overlaySurroundNearStep(&n, &sd, 0.0f) == 0);
        CHECK(overlaySurroundNearStep(&n, &sd, 0.9f) == 1);
        CHECK(overlaySurroundNearStep(&n, &sd, NAN) == 0);
        CHECK(overlaySurroundNearStep(NULL, NULL, 0.9f) == 1);
        // Every float from 1.09 to 1.21 m, out of the strip and back in
        int bad = 0;
        for (float d = 1.09f; d < 1.21f; d = nextafterf(d, 2.0f)) {
            int a = 1, as = 1, b = 0, bs = 1;
            int fromStrip = overlaySurroundNearStep(&a, &as, d);
            int fromBand = overlaySurroundNearStep(&b, &bs, d);
            if (fromStrip != (d < 1.2f - 1e-4f)) bad++;
            if (fromBand != (d < 1.10f)) bad++;
        }
        CHECK(bad == 0);
        // Without the latch the resolve keeps the stateless 1.2 m reading
        OverlayDanmakuZoneConfig c;
        OverlayDanmakuZoneLayout lay;
        nearSurroundCfg(&c, 1.15f);
        overlayResolveDanmakuZone(&c, &lay);
        CHECK(lay.effectivePos == DANMAKU_POS_ABOVE);
        c.hasScreenNear = 1;
        c.screenNear = 0;
        overlayResolveDanmakuZone(&c, &lay);
        CHECK(lay.effectivePos == DANMAKU_POS_SURROUND);
        CHECK((lay.clampMask & DANMAKU_CLAMP_SURROUND_NEAR) == 0);
        nearSurroundCfg(&c, 2.0f);
        c.hasScreenNear = 1;
        c.screenNear = 1;
        overlayResolveDanmakuZone(&c, &lay);
        CHECK(lay.effectivePos == DANMAKU_POS_ABOVE);
        CHECK((lay.clampMask & DANMAKU_CLAMP_SURROUND_NEAR) != 0);
    }

    // On the 1.2 m detent the stick put it at, with the head off the origin when the stick
    // started (the origin's distance is then 1.2 m plus the offset) and leaning after: the band
    {
        float offs[] = { -0.3f, -0.05f, -0.01f, -0.001f, 0.0f, 0.001f, 0.01f, 0.3f };
        int notBand = 0;
        for (int i = 0; i < 8; i++) {
            for (int fromStrip = 0; fromStrip <= 1; fromStrip++) {
                NearRun r;
                nearRunInit(&r);
                Vec3 head = { 0.0f, 0.0f, offs[i] };
                if (fromStrip) {
                    for (int f = 0; f < 60; f++) nearRunFrame(&r, 0.95f, 1, 0.95f, o, 0);
                    CHECK(r.near == 1);
                }
                // The screen goes to 1.2 m from the head at adjust start
                float originDist = 1.2f - offs[i];
                nearRunFrame(&r, originDist, 1, 1.2f, head, 0);
                int pub = DANMAKU_POS_ABOVE;
                for (int f = 0; f < 120; f++) {
                    // Leaning about afterwards
                    Vec3 h = { 0.02f * sinf((float)f * 0.2f), 0.0f, offs[i] - 0.3f * (float)(f % 40) / 40.0f };
                    pub = nearRunFrame(&r, originDist, 0, 0.0f, h, 0);
                }
                if (pub != DANMAKU_POS_SURROUND || r.near != 0) notBand++;
                CHECK(r.disagree == 0);
            }
        }
        CHECK(notBand == 0);
        // 1.1999 by the stick from the strip: the band; 1.1998: still the strip
        NearRun r;
        nearRunInit(&r);
        for (int f = 0; f < 30; f++) nearRunFrame(&r, 1.0f, 1, 1.0f, o, 0);
        for (int f = 0; f < 30; f++) nearRunFrame(&r, 1.1998f, 1, 1.1998f, o, 0);
        CHECK(r.near == 1);
        CHECK(r.lastPub == DANMAKU_POS_ABOVE);
        for (int f = 0; f < 30; f++) nearRunFrame(&r, 1.1999f, 1, 1.1999f, o, 0);
        CHECK(r.near == 0);
        CHECK(r.lastPub == DANMAKU_POS_SURROUND);
        // and from the band, 1.1998 stays the band
        for (int f = 0; f < 30; f++) nearRunFrame(&r, 1.1998f, 1, 1.1998f, o, 0);
        CHECK(r.near == 0);
        CHECK(r.lastPub == DANMAKU_POS_SURROUND);
    }

    // Scenarios at 72 Hz (the probe's), counting what Kotlin would see change
    struct { const char* name; int n; int kind; int manual; int maxChanges; int endPos; } sc[] = {
        { "1.199/1.201 every frame", 720, 0, 0, 0, DANMAKU_POS_SURROUND },
        { "1.199/1.201 every 10 f", 720, 1, 0, 0, DANMAKU_POS_SURROUND },
        { "1.199/1.201 every 30 f", 720, 2, 0, 0, DANMAKU_POS_SURROUND },
        { "stick 1.4 -> 0.9", 72, 3, 0, 1, DANMAKU_POS_ABOVE },
        { "stick 1.4 -> 0.9 -> 1.4", 144, 4, 0, 2, DANMAKU_POS_SURROUND },
        { "1.2, sway +-5 cm", 720, 5, 0, 0, DANMAKU_POS_SURROUND },
        { "1.3, lean 0.3 m in", 216, 6, 0, 0, DANMAKU_POS_SURROUND },
        { "1.1 from 1.0, lean 0.3 m back", 216, 7, 0, 0, DANMAKU_POS_ABOVE },
        { "1.15 nudged 1 mm every 5 f", 720, 8, 0, 0, DANMAKU_POS_ABOVE },
        { "manual, 1.4 -> 0.9 -> 1.4", 144, 4, 1, 0, DANMAKU_POS_SURROUND },
    };
    for (unsigned i = 0; i < sizeof(sc) / sizeof(sc[0]); i++) {
        NearRun r;
        nearRunInit(&r);
        int changeFrame[4] = { -1, -1, -1, -1 };
        int latchFrame[4] = { -1, -1, -1, -1 };
        float latchDist[4] = { 0 };
        int prevPub = -1, prevNear = 0;
        for (int f = 0; f < sc[i].n; f++) {
            float t = (float)f / 72.0f;
            float d = 1.2f;
            int stick = 0;
            Vec3 head = o;
            switch (sc[i].kind) {
            case 0: d = (f & 1) ? 1.199f : 1.201f; stick = 1; break;
            case 1: d = ((f / 10) & 1) ? 1.199f : 1.201f; stick = 1; break;
            case 2: d = ((f / 30) & 1) ? 1.199f : 1.201f; stick = 1; break;
            case 3: d = 1.4f - 0.5f * t; stick = 1; break;
            case 4: d = f < 72 ? 1.4f - 0.5f * t : 0.9f + 0.5f * (t - 1.0f); stick = 1; break;
            case 5: d = 1.2f; head.z = -0.05f * sinf(2.0f * 3.14159f * 0.3f * t); break;
            case 6: d = 1.3f; head.z = t < 1 ? 0.0f : (t < 2 ? -0.3f * (t - 1.0f) : -0.3f); break;
            case 7: d = f < 10 ? 1.0f : 1.1f; stick = f <= 10;
                    head.z = t < 1 ? 0.0f : (t < 2 ? 0.3f * (t - 1.0f) : 0.3f); break;
            case 8: d = 1.15f + 0.001f * (float)((f / 5) & 1); head.z = -0.2f;
                    if (f == 0) { d = 1.0f; stick = 1; } break;
            }
            int pub = nearRunFrame(&r, d, stick, d, head, sc[i].manual);
            if (prevPub >= 0 && pub != prevPub) {
                for (int k = 0; k < 4; k++) {
                    if (changeFrame[k] < 0) { changeFrame[k] = f; break; }
                }
            }
            if (f > 0 && r.near != prevNear) {
                for (int k = 0; k < 4; k++) {
                    if (latchFrame[k] < 0) { latchFrame[k] = f; latchDist[k] = d; break; }
                }
            }
            prevPub = pub;
            prevNear = r.near;
        }
        printf("  near fallback %-30s published changes %d (frames %d %d; latch at %.3f %.3f m), held %d, min alpha %.3f\n",
               sc[i].name, r.pubChanges, changeFrame[0], changeFrame[1], latchDist[0], latchDist[1],
               r.heldFrames, r.minAlpha);
        CHECK(r.pubChanges <= sc[i].maxChanges);
        CHECK(r.disagree == 0);
        CHECK(r.lastPub == sc[i].endPos);
        if (sc[i].maxChanges == 0) {
            CHECK(r.heldFrames == 0);
            CHECK(r.minAlpha > 0.999f);
        }
        if (sc[i].kind == 3 && !sc[i].manual) {
            // In once the stick has taken it below 1.10 m, published after the one 200 ms fade
            CHECK(r.pubChanges == 1);
            CHECK(latchFrame[0] > 0 && latchFrame[1] < 0);
            CHECK(latchDist[0] < 1.10f && latchDist[0] > 1.10f - 0.01f);
            CHECK(changeFrame[0] >= latchFrame[0] && changeFrame[0] <= latchFrame[0] + 16);
        }
        if (sc[i].kind == 4 && !sc[i].manual) {
            CHECK(r.pubChanges == 2);
            CHECK(latchDist[0] < 1.10f && latchDist[0] > 1.10f - 0.01f);
            CHECK(latchDist[1] >= 1.2f - 1e-4f && latchDist[1] < 1.2f + 0.01f);
            CHECK(changeFrame[1] >= latchFrame[1] && changeFrame[1] <= latchFrame[1] + 16);
        }
    }
}

// The near-screen latch across a restart. Saved with the placement (overlaySurroundNearSave, as
// writeInputPose writes it the frame the pose is saved, before that frame's latch step) and put
// back with it (overlaySurroundNearRestore, as nativeSetScreenPose does); a drag let go stamps
// the distance from the head (screenGrabMoveFinish), what the stick's readout starts from.
// Before: every restart began unseeded on the band's side reading the origin's distance, so a
// screen left as the strip at 1.15 m came back as the band, Kotlin (reading its 1.15 m against
// 1.2 m) started as the strip either way and swapped at native's first layout, a stick's 1.15 m
// from a head 0.1 m in came back read at the origin's 1.25 m, and a drag read the origin's.
static XrPosef nearPoseAt(float distM) {
    XrPosef pose;
    memset(&pose, 0, sizeof(pose));
    pose.orientation.w = 1.0f;
    pose.position.z = -distM;
    return pose;
}

// What the renderer saves the frame the stick puts the screen at originDist (readout stickDist):
// the stamp first, the save, then that frame's latch step
static void nearStickAndSave(NearRun* r, float originDist, float stickDist, float* saved) {
    XrPosef pose = nearPoseAt(originDist);
    screenSetDistStamp(&r->stamp, pose, stickDist);
    overlaySurroundNearSave(r->near, r->seeded, screenSetDistRead(&r->stamp, pose), saved);
    const Vec3 o = { 0.0f, 0.0f, 0.0f };
    for (int f = 0; f < 60; f++) nearRunFrame(r, originDist, f == 0, stickDist, o, 0);
}

// A restart with the screen at originDist and what was saved (NULL: nothing, as before): the
// published position on the first frame, after 3 s of leaning about, and the changes between
static int nearRestart(NearRun* r, const float* saved, float originDist, int* outLast) {
    nearRunInit(r);
    overlaySurroundNearRestore(saved, nearPoseAt(originDist), &r->stamp, &r->near, &r->seeded);
    int first = -1;
    for (int f = 0; f < 216; f++) {
        Vec3 h = { 0.02f * sinf((float)f * 0.2f), 0.0f, 0.3f * sinf((float)f * 0.05f) };
        int pub = nearRunFrame(r, originDist, 0, 0.0f, h, 0);
        if (f == 0) first = pub;
    }
    if (outLast != NULL) *outLast = r->lastPub;
    return first;
}

static void testSurroundNearLatchSurvivesARestart(void) {
    // The helpers alone: the save is the state the next step lands in, and idempotent on restore
    {
        float sv[NEAR_VALUES];
        overlaySurroundNearSave(0, 1, 1.05f, sv);
        CHECK(sv[0] == 1.0f && sv[1] == 1.05f);
        overlaySurroundNearSave(1, 1, 1.15f, sv);
        CHECK(sv[0] == 1.0f && sv[1] == 1.15f);
        overlaySurroundNearSave(0, 1, 1.15f, sv);
        CHECK(sv[0] == 0.0f);
        overlaySurroundNearSave(1, 1, 1.2f, sv);
        CHECK(sv[0] == 0.0f);
        overlaySurroundNearSave(1, 0, 1.15f, sv);   // unseeded: the band's side
        CHECK(sv[0] == 0.0f);
        overlaySurroundNearSave(0, 0, 1.05f, NULL);
        int bad = 0;
        for (float d = 1.05f; d < 1.25f; d += 0.0007f) {
            for (int st = 0; st <= 1; st++) {
                overlaySurroundNearSave(st, 1, d, sv);
                NearRun r;
                nearRunInit(&r);
                CHECK(overlaySurroundNearRestore(sv, nearPoseAt(d + 0.1f), &r.stamp, &r.near, &r.seeded) == 1);
                int saved = (int)sv[0];
                if (r.near != saved || !r.seeded) bad++;
                if (overlaySurroundNearStep(&r.near, &r.seeded, screenSetDistRead(&r.stamp, nearPoseAt(d + 0.1f))) != saved) bad++;
            }
        }
        CHECK(bad == 0);
        // Nothing usable leaves the latch unseeded and the stamp unset
        float badSaves[][2] = { { 1.0f, 0.0f }, { 1.0f, -1.0f }, { NAN, 1.1f }, { 1.0f, INFINITY } };
        for (int i = 0; i < 4; i++) {
            NearRun r;
            nearRunInit(&r);
            CHECK(overlaySurroundNearRestore(badSaves[i], nearPoseAt(1.15f), &r.stamp, &r.near, &r.seeded) == 0);
            CHECK(r.seeded == 0 && r.stamp.valid == 0);
        }
        NearRun r;
        nearRunInit(&r);
        CHECK(overlaySurroundNearRestore(NULL, nearPoseAt(1.15f), &r.stamp, &r.near, &r.seeded) == 0);
        CHECK(r.seeded == 0 && r.stamp.valid == 0);
    }

    // { name, origin distance and readout before, then at; head 0.1 m in where they differ }
    struct { const char* name; float fromD, fromStick, atD, atStick; int want; } sc[] = {
        { "strip at 1.15 (from 1.05)", 1.05f, 1.05f, 1.15f, 1.15f, DANMAKU_POS_ABOVE },
        { "band at 1.15 (from 1.30)", 1.30f, 1.30f, 1.15f, 1.15f, DANMAKU_POS_SURROUND },
        { "strip at 1.05", 1.30f, 1.30f, 1.05f, 1.05f, DANMAKU_POS_ABOVE },
        { "band at 1.30", 1.05f, 1.05f, 1.30f, 1.30f, DANMAKU_POS_SURROUND },
        { "stick 1.15 from 0.1 m in (from 1.05)", 1.15f, 1.05f, 1.25f, 1.15f, DANMAKU_POS_ABOVE },
        { "stick 1.19 from 0.1 m in (from 1.05)", 1.15f, 1.05f, 1.29f, 1.19f, DANMAKU_POS_ABOVE },
    };
    int beforeWrong = 0, afterWrong = 0, beforeSwaps = 0, afterSwaps = 0;
    int beforeKotlin = 0, afterKotlin = 0;
    for (unsigned i = 0; i < sizeof(sc) / sizeof(sc[0]); i++) {
        NearRun r;
        nearRunInit(&r);
        float sv[NEAR_VALUES];
        nearStickAndSave(&r, sc[i].fromD, sc[i].fromStick, sv);
        nearStickAndSave(&r, sc[i].atD, sc[i].atStick, sv);
        CHECK(r.lastPub == sc[i].want);
        CHECK((int)sv[0] == r.near);
        CHECK_NEAR(sv[1], sc[i].atStick, 1e-6f);
        // Five restarts, each from what the one before saved
        int modes[5];
        for (int k = 0; k < 5; k++) {
            NearRun rr;
            int last;
            int first = nearRestart(&rr, sv, sc[i].atD, &last);
            modes[k] = first;
            if (first != sc[i].want || last != sc[i].want) afterWrong++;
            afterSwaps += rr.pubChanges;
            CHECK(rr.disagree == 0);
            // Kotlin starts from the saved state (DanmakuDepthMath.surroundNearStart)
            int kotlinNear = sv[0] >= 0.5f;
            if (kotlinNear != (first == DANMAKU_POS_ABOVE)) afterKotlin++;
            overlaySurroundNearSave(rr.near, rr.seeded,
                                    screenSetDistRead(&rr.stamp, nearPoseAt(sc[i].atD)), sv);
        }
        for (int k = 1; k < 5; k++) CHECK(modes[k] == modes[0]);
        // Before: nothing saved
        NearRun rb;
        int lastB;
        int firstB = nearRestart(&rb, NULL, sc[i].atD, &lastB);
        if (firstB != sc[i].want) beforeWrong++;
        beforeSwaps += rb.pubChanges;
        // Kotlin read its own distance (the readout) against 1.2 m
        if (overlaySurroundAutoTooNear(sc[i].atStick) != (firstB == DANMAKU_POS_ABOVE)) beforeKotlin++;
        printf("  near restart %-38s want %s: before %s, after %s x5 (saved %.0f at %.2f m)\n",
               sc[i].name, sc[i].want == DANMAKU_POS_ABOVE ? "strip" : "band",
               firstB == DANMAKU_POS_ABOVE ? "strip" : "band",
               modes[0] == DANMAKU_POS_ABOVE ? "strip" : "band", sv[0], sv[1]);
    }
    printf("  near restart: wrong mode before %d after %d, swaps before %d after %d, "
           "Kotlin's start against native's before %d after %d\n",
           beforeWrong, afterWrong, beforeSwaps, afterSwaps, beforeKotlin, afterKotlin);
    CHECK(beforeWrong > 0);
    CHECK(afterWrong == 0);
    CHECK(afterSwaps == 0);
    CHECK(afterKotlin == 0);

    // A placement saved before the state was: as before, unseeded (Kotlin starts the same way,
    // surroundNearStart: the strip only nearer than 1.10 m)
    {
        float ds[] = { 1.0f, 1.0999f, 1.10f, 1.15f, 1.1999f, 1.3f };
        for (int i = 0; i < 6; i++) {
            NearRun r;
            int last;
            int first = nearRestart(&r, NULL, ds[i], &last);
            int wantNear = ds[i] < OVERLAY_SURROUND_NEAR_ENTER_M;
            CHECK(first == (wantNear ? DANMAKU_POS_ABOVE : DANMAKU_POS_SURROUND));
            CHECK(r.pubChanges == 0);
        }
    }

    // A drag let go from a head 0.15 m in, 1.07 m from it (1.22 m from the origin), the strip
    // before: the latch reads the head's 1.07 m, what the stick's readout shows from there, and
    // keeps the strip; read at the origin's 1.22 m (before) it went to the band
    {
        for (int stamped = 0; stamped <= 1; stamped++) {
            NearRun r;
            nearRunInit(&r);
            float sv[NEAR_VALUES];
            nearStickAndSave(&r, 1.0f, 1.0f, sv);
            CHECK(r.near == 1);
            XrPosef pose = nearPoseAt(1.22f);
            Vec3 head = { 0.0f, 0.0f, -0.15f };
            float placed = 0.0f;
            screenGrabMoveFinish(pose, head, &placed, stamped ? &r.stamp : NULL);
            CHECK_NEAR(placed, 1.22f, 1e-5f);
            overlaySurroundNearSave(r.near, r.seeded, screenSetDistRead(&r.stamp, pose), sv);
            for (int f = 0; f < 216; f++) {
                Vec3 h = { 0.0f, 0.0f, -0.15f + 0.3f * sinf((float)f * 0.05f) };
                nearRunFrame(&r, 1.22f, 0, 0.0f, h, 0);
            }
            printf("  near drag let go 1.07 m from the head (1.22 m from the origin), %s: %s\n",
                   stamped ? "after" : "before", r.lastPub == DANMAKU_POS_ABOVE ? "strip" : "band");
            CHECK(r.lastPub == (stamped ? DANMAKU_POS_ABOVE : DANMAKU_POS_SURROUND));
            CHECK((int)sv[0] == r.near);
            if (stamped) {
                CHECK_NEAR(sv[1], 1.07f, 1e-5f);
                NearRun rr;
                int last;
                CHECK(nearRestart(&rr, sv, 1.22f, &last) == DANMAKU_POS_ABOVE);
                CHECK(last == DANMAKU_POS_ABOVE && rr.pubChanges == 0);
            }
        }
    }
}

// Mirrors xr_layers.c nativeEndFrame's exact flat local-playback layer assembly order
// so testFlatModeDockLayerBudget exercises every real slot (room/dimmer, ground ref,
// glow, stereo video, danmaku + shadow, subtitle, popup/stats overlay, TransportBar,
// corner handle, cog chrome, palette, dock, models/pointer, stick badge, toast).
typedef struct {
    int roomOrDimmer;
    int groundRef;          // groundGrid + groundContact (+2)
    int glow;
    int videoEyes;          // 1 or 2
    int danmakuShadow;
    int danmakuEyes;        // 0, 1, or 2
    int subtitle;
    int popupOverlay;       // addOverlayLayer (stats / popup card)
    int transportBar;       // addTransportLayer (screen-attached TransportBar)
    int cornerHandle;       // addHandleLayer (resize corner bracket)
    int cogChrome;          // cogPanel + cogButton + cogClock + cogHover (+4)
    int palette;            // addPaletteLayer
    int paletteDock;        // addDockLayer (only when palette != 0)
    int modelsCarryPointer; // 1: OVERLAY_SLOT_MODELS_POINTER; 0: OVERLAY_SLOT_MODELS + beam + dot
    int stickBadge;         // addStickBadgeLayer
    int toast;              // addToastLayer
} FlatFrameDesc;

static int buildFlatFrameSlots(const FlatFrameDesc* d, int* slots, int maxSlots,
                               int* outDmStart, int* outDmCount, int* outSubIdx,
                               int* outBarIdx, int* outPopupIdx, int* outPalIdx,
                               int* outDockIdx, int* outToastIdx, int* outGroundGlowIdx,
                               int* outGroundGridIdx, int* outCogHoverIdx,
                               int* outCogBtnIdx, int* outModelsIdx) {
    int n = 0;
    *outDmStart = -1; *outDmCount = 0; *outSubIdx = -1;
    *outBarIdx = -1; *outPopupIdx = -1; *outPalIdx = -1; *outDockIdx = -1;
    *outToastIdx = -1; *outGroundGlowIdx = -1; *outGroundGridIdx = -1;
    *outCogHoverIdx = -1; *outCogBtnIdx = -1; *outModelsIdx = -1;

    if (d->roomOrDimmer && n < maxSlots) slots[n++] = OVERLAY_SLOT_OTHER;
    if (d->groundRef) {
        if (n < maxSlots) { *outGroundGridIdx = n; slots[n++] = OVERLAY_SLOT_GROUND_GRID; }
        if (n < maxSlots) { *outGroundGlowIdx = n; slots[n++] = OVERLAY_SLOT_GROUND_GLOW; }
    }
    if (d->glow && n < maxSlots) slots[n++] = OVERLAY_SLOT_OTHER;
    for (int e = 0; e < d->videoEyes && n < maxSlots; e++) slots[n++] = OVERLAY_SLOT_OTHER;
    if (d->danmakuShadow && n < maxSlots) slots[n++] = OVERLAY_SLOT_DANMAKU_SHADOW;
    if (d->danmakuEyes > 0) {
        *outDmStart = n;
        for (int e = 0; e < d->danmakuEyes && n < maxSlots; e++) {
            slots[n++] = OVERLAY_SLOT_DANMAKU;
            (*outDmCount)++;
        }
    }
    if (d->subtitle && n < maxSlots) { *outSubIdx = n; slots[n++] = OVERLAY_SLOT_SUBTITLE; }
    if (d->popupOverlay && n < maxSlots) { *outPopupIdx = n; slots[n++] = OVERLAY_SLOT_OTHER; }
    if (d->transportBar && n < maxSlots) { *outBarIdx = n; slots[n++] = OVERLAY_SLOT_OTHER; }
    if (d->cornerHandle && n < maxSlots) slots[n++] = OVERLAY_SLOT_OTHER;
    if (d->cogChrome) {
        if (n < maxSlots) slots[n++] = OVERLAY_SLOT_OTHER; // cogPanel
        if (n < maxSlots) { *outCogBtnIdx = n; slots[n++] = OVERLAY_SLOT_COG_BUTTON; }
        if (n < maxSlots) slots[n++] = OVERLAY_SLOT_COG_CLOCK;
        if (n < maxSlots) { *outCogHoverIdx = n; slots[n++] = OVERLAY_SLOT_COG_HOVER; }
    }
    if (d->palette && n < maxSlots) {
        *outPalIdx = n;
        slots[n++] = OVERLAY_SLOT_OTHER;
        if (d->paletteDock && n < maxSlots) {
            *outDockIdx = n;
            slots[n++] = OVERLAY_SLOT_OTHER;
        }
    }
    if (d->modelsCarryPointer) {
        if (n < maxSlots) { *outModelsIdx = n; slots[n++] = OVERLAY_SLOT_MODELS_POINTER; }
    } else {
        if (n < maxSlots) { *outModelsIdx = n; slots[n++] = OVERLAY_SLOT_MODELS; }
    }
    if (d->stickBadge && n < maxSlots) slots[n++] = OVERLAY_SLOT_STICK_BADGE;
    if (!d->modelsCarryPointer) {
        if (n < maxSlots) slots[n++] = OVERLAY_SLOT_OTHER; // pointer beam quad
        if (n < maxSlots) slots[n++] = OVERLAY_SLOT_OTHER; // pointer dot quad
    }
    if (d->toast && n < maxSlots) { *outToastIdx = n; slots[n++] = OVERLAY_SLOT_TOAST; }
    return n;
}

// Flat local playback with the transport dock enabled on the palette alongside the
// screen-attached TransportBar, popup/stats overlay, danmaku, subtitles, and optional
// ground-ref / corner handle / cog chrome: verifies the real flat-frame layer assembly
// stays within the 16-layer hardware ceiling and NEVER drops danmaku or subtitles when
// palette + dock + bar + danmaku + subtitles are all up.
static void testFlatModeDockLayerBudget(void) {
    // 1. OverlayLayerFlags accounting (steady flat worst-case with quad-fallback pointer)
    OverlayLayerFlags steady = { 0 };
    steady.roomOrDimmer = 1;
    steady.glow = 1;
    steady.videoEyes = 2;
    steady.danmakuEyes = 2;
    steady.subtitle = 1;
    steady.transportBar = 1;
    steady.popupCard = 1;
    steady.palette = 1;
    steady.paletteDock = 1;
    steady.pointerRay = 1;      // +2 fallback quads
    steady.controllerModel = 1; // +1
    CHECK(overlayCountLocalLayers(&steady) == 14);
    CHECK(overlayCountLocalLayers(&steady) <= OVERLAY_HARD_MAX_LAYERS);

    steady.danmakuShadow = 1;
    CHECK(overlayCountLocalLayers(&steady) == 15);
    CHECK(overlayCountLocalLayers(&steady) <= OVERLAY_HARD_MAX_LAYERS);

    // Dock never adds a layer when palette is closed
    steady.palette = 0;
    CHECK(overlayCountLocalLayers(&steady) == 13);

    // 2. Real flat-frame assembly through xr_layers.c slot kinds & overlayApplyLayerBudget:
    //    Case A: Steady flat playback (room + glow + 2 video + dmShadow + 2 danmaku + subtitle +
    //            popup/overlay + TransportBar + corner handle + palette + dock + models/ptr + toast)
    //    Case B: Post-adjust linger (Case A + groundGrid + groundContact during 600 ms fade)
    //    Case C: Screen-adjust active (TransportBar hidden, groundGrid + groundContact + stickBadge)
    //    Case D: Worst-case with cog chrome (Case B + cogPanel + cogButton + cogClock + cogHover)
    //    Every case is verified for BOTH modelsCarryPointer=1 (PICO 4 normal) and =0 (quad fallback).
    const FlatFrameDesc cases[8] = {
        // Case A (integrated pointer = 15 layers; quad fallback = 17 layers)
        { 1, 0, 1, 2, 1, 2, 1, 1, 1, 1, 0, 1, 1, 1, 0, 1 },
        { 1, 0, 1, 2, 1, 2, 1, 1, 1, 1, 0, 1, 1, 0, 0, 1 },
        // Case B: post-adjust linger with TransportBar + popup + groundGrid + groundContact (17 / 19)
        { 1, 1, 1, 2, 1, 2, 1, 1, 1, 1, 0, 1, 1, 1, 0, 1 },
        { 1, 1, 1, 2, 1, 2, 1, 1, 1, 1, 0, 1, 1, 0, 0, 1 },
        // Case C: active screen adjust with stickBadge + groundRef + popup + palette + dock (16 / 18)
        { 1, 1, 1, 2, 1, 2, 1, 1, 0, 0, 0, 1, 1, 1, 1, 1 },
        { 1, 1, 1, 2, 1, 2, 1, 1, 0, 0, 0, 1, 1, 0, 1, 1 },
        // Case D: cog chrome + TransportBar + popup + groundRef + palette + dock + toast (20 / 22)
        { 1, 1, 1, 2, 1, 2, 1, 1, 1, 0, 1, 1, 1, 1, 0, 1 },
        { 1, 1, 1, 2, 1, 2, 1, 1, 1, 0, 1, 1, 1, 0, 0, 1 },
    };
    const int expectedRaw[8] = { 15, 17, 17, 19, 16, 18, 20, 22 };

    for (int ci = 0; ci < 8; ci++) {
        int slots[24];
        int dmStart, dmCount, subIdx, barIdx, popupIdx, palIdx, dockIdx;
        int toastIdx, gGlowIdx, gGridIdx, cogHoverIdx, cogBtnIdx, modelsIdx;
        int n = buildFlatFrameSlots(&cases[ci], slots, 24,
                                    &dmStart, &dmCount, &subIdx, &barIdx, &popupIdx,
                                    &palIdx, &dockIdx, &toastIdx, &gGlowIdx, &gGridIdx,
                                    &cogHoverIdx, &cogBtnIdx, &modelsIdx);
        CHECK(n == expectedRaw[ci]);
        int keep[24];
        int kept = overlayApplyLayerBudget(slots, n, OVERLAY_HARD_MAX_LAYERS, keep);
        CHECK(kept <= OVERLAY_HARD_MAX_LAYERS);
        CHECK(kept == (n <= OVERLAY_HARD_MAX_LAYERS ? n : OVERLAY_HARD_MAX_LAYERS));

        // Core invariant (M5): danmaku (both eyes) and subtitles are NEVER dropped!
        CHECK(dmCount == 2);
        CHECK(keep[dmStart] == 1 && keep[dmStart + 1] == 1);
        CHECK(keep[subIdx] == 1);
        // Palette, dock, TransportBar (when present), and popup card are NEVER dropped!
        CHECK(keep[palIdx] == 1 && keep[dockIdx] == 1);
        if (barIdx >= 0) CHECK(keep[barIdx] == 1);
        if (popupIdx >= 0) CHECK(keep[popupIdx] == 1);
        // Models carrying the pointer are NEVER dropped; in quad fallback, beam & dot are kept
        if (cases[ci].modelsCarryPointer) {
            CHECK(keep[modelsIdx] == 1);
        } else {
            CHECK(keep[toastIdx - 2] == 1 && keep[toastIdx - 1] == 1);
        }
        // When over 16 layers, toast drops first; then ground glow, ground grid, models/cog hover
        if (n > OVERLAY_HARD_MAX_LAYERS) {
            CHECK(keep[toastIdx] == 0);
        }
        if (ci == 3) {
            // 19 -> 16: toast, ground glow, ground grid dropped; danmaku & subtitle untouched
            CHECK(keep[gGlowIdx] == 0 && keep[gGridIdx] == 0);
        }
        if (ci == 6) {
            // 20 -> 16 (modelsCarryPointer=1): toast, ground glow, ground grid, cog hover dropped
            CHECK(keep[gGlowIdx] == 0 && keep[gGridIdx] == 0 && keep[cogHoverIdx] == 0);
            CHECK(keep[cogBtnIdx] == 1 && keep[modelsIdx] == 1);
        }
        if (ci == 7) {
            // 22 -> 16 (quad fallback): toast, ground glow, ground grid, models, cog hover, cog btn dropped
            CHECK(keep[gGlowIdx] == 0 && keep[gGridIdx] == 0 && keep[modelsIdx] == 0
                  && keep[cogHoverIdx] == 0 && keep[cogBtnIdx] == 0);
        }
    }
}

static OverlayFlatFrameInput makeDreamaHostBaseFrame(void) {
    OverlayFlatFrameInput in;
    memset(&in, 0, sizeof(in));
    in.sessionKind = SESSION_KIND_DREAMA_HOST;
    in.everRendered = 1;
    in.shouldRender = 1;
    in.roomOn = 1;
    in.roomRendered = 1;
    in.roomViewsValid = 1;
    in.glowOn = 1;
    in.glowRendered = 1;
    in.swapchainHasFrame = 1;
    in.videoEyes = 2;
    in.overlayHasContent = 1;
    in.overlayVisible = 1;
    in.overlaySwapchainReady = 1;
    in.handleArtReady = 1;
    in.paletteVisible = 1;
    in.paletteArtReady = 1;
    in.paletteAlpha = 1.0f;
    in.paletteSwapchainReady = 1;
    in.dockArtReady = 1;
    in.dockSwapchainReady = 1;
    in.modelsShowing = 1;
    in.modelRendered = 1;
    in.modelImagePointer = 1;
    in.pointerBeam = 1;
    in.pointerDot = 1;
    in.toastArtReady = 1;
    in.toastDrawnKind = 1; // regular notice toast
    in.noticeShowing = 1;
    in.noticeMatch = 1;
    in.toastFadeLevel = 1.0f;
    in.maxLayerCount = 32; // Quest reports 32 -> clamped to OVERLAY_HARD_MAX_LAYERS (16)
    return in;
}

// Dreama Host streaming frame layer budget & drop policy exercised through the
// real production xr_layers.c admission predicates and overlayAssembleFlatFrame()
// assembly path (shared directly with xr_layers.c — no hand-written slot table).
static void testDreamaHostLayerBudgetAndDropPolicy(void) {
    const uint32_t M_ROOM       = 1u << OVERLAY_LAYER_ROOM;
    const uint32_t M_DIMMER     = 1u << OVERLAY_LAYER_DIMMER;
    const uint32_t M_GGRID      = 1u << OVERLAY_LAYER_GROUND_GRID;
    const uint32_t M_GGLOW      = 1u << OVERLAY_LAYER_GROUND_GLOW;
    const uint32_t M_GLOW       = 1u << OVERLAY_LAYER_GLOW;
    const uint32_t M_VIDEO_L    = 1u << OVERLAY_LAYER_VIDEO_L;
    const uint32_t M_VIDEO_R    = 1u << OVERLAY_LAYER_VIDEO_R;
    const uint32_t M_DM_SHAD    = 1u << OVERLAY_LAYER_DANMAKU_SHADOW;
    const uint32_t M_DM_0       = 1u << OVERLAY_LAYER_DANMAKU_0;
    const uint32_t M_DM_1       = 1u << OVERLAY_LAYER_DANMAKU_1;
    const uint32_t M_SUB        = 1u << OVERLAY_LAYER_SUBTITLE;
    const uint32_t M_STATS      = 1u << OVERLAY_LAYER_STATS;
    const uint32_t M_TRANSPORT  = 1u << OVERLAY_LAYER_TRANSPORT;
    const uint32_t M_HANDLE     = 1u << OVERLAY_LAYER_HANDLE;
    const uint32_t M_BAR_BTN    = 1u << OVERLAY_LAYER_BAR_BUTTON;
    const uint32_t M_COG_BTN    = 1u << OVERLAY_LAYER_COG_BUTTON;
    const uint32_t M_COG_PANEL  = 1u << OVERLAY_LAYER_COG_PANEL;
    const uint32_t M_HINT       = 1u << OVERLAY_LAYER_HAND_HINT;
    const uint32_t M_HINT_MARK  = 1u << OVERLAY_LAYER_HAND_HINT_MARK;
    const uint32_t M_PALETTE    = 1u << OVERLAY_LAYER_PALETTE;
    const uint32_t M_DOCK       = 1u << OVERLAY_LAYER_DOCK;
    const uint32_t M_MODELS     = 1u << OVERLAY_LAYER_MODELS;
    const uint32_t M_BADGE      = 1u << OVERLAY_LAYER_STICK_BADGE;
    const uint32_t M_BEAM       = 1u << OVERLAY_LAYER_POINTER_BEAM;
    const uint32_t M_DOT        = 1u << OVERLAY_LAYER_POINTER_DOT;
    const uint32_t M_TOAST      = 1u << OVERLAY_LAYER_TOAST;

    // 1. Cinema room + palette + session strip + models carrying ray + stats overlay + toast.
    //    Also set hostile file-only and legacy-bar flags to prove real session gating strips them.
    {
        OverlayFlatFrameInput in = makeDreamaHostBaseFrame();
        in.danmakuReady = 1;
        in.danmakuShadow = 1;
        in.danmakuEyes = 2;
        in.subtitleVisible = 1;
        in.subtitleReady = 1;
        in.transportWanted = 1;
        in.barArea = 1;
        in.transportHasContent = 1;
        in.transportSwapchainReady = 1;
        in.legacyBarOtherButtons = 7;
        in.legacyCogButton = 1;
        in.cogOpen = 1;
        in.cogClock = 1;
        in.cogHover = 1;

        OverlayFlatFrameResult r;
        int kept = overlayAssembleFlatFrame(&in, &r);
        CHECK(r.rawCount == 9);
        CHECK(kept == 9);
        CHECK(kept <= OVERLAY_HARD_MAX_LAYERS);
        CHECK(r.modelsUp == 1 && r.modelsCarryPointer == 1);
        // Essential Dreama Host layers present and kept
        uint32_t expected = M_ROOM | M_GLOW | M_VIDEO_L | M_VIDEO_R
                          | M_STATS | M_PALETTE | M_DOCK | M_MODELS | M_TOAST;
        CHECK(r.rawLayerMask == expected);
        CHECK(r.keptLayerMask == expected);
        // File-only & legacy Moonlight chrome must be completely absent
        CHECK((r.rawLayerMask & (M_DM_SHAD | M_DM_0 | M_DM_1 | M_SUB | M_TRANSPORT
                                 | M_HANDLE | M_BAR_BTN | M_COG_BTN | M_COG_PANEL)) == 0u);
        // Integrated pointer suppresses separate beam/dot fallback quads
        CHECK((r.rawLayerMask & (M_BEAM | M_DOT)) == 0u);

        // Hovering a screen corner (outside barArea) adds the corner resize bracket (10 <= 16)
        in.barArea = 0;
        in.hoverCorner = 1;
        in.cornerSidePositive = 1;
        kept = overlayAssembleFlatFrame(&in, &r);
        CHECK(r.rawCount == 10 && kept == 10 && kept <= OVERLAY_HARD_MAX_LAYERS);
        CHECK((r.keptLayerMask & M_HANDLE) != 0u);
    }

    // 2. Cinema room + quad pointer fallback (modelImagePointer = 0): bare models + beam + dot = 11 <= 16
    {
        OverlayFlatFrameInput in = makeDreamaHostBaseFrame();
        in.modelImagePointer = 0;
        OverlayFlatFrameResult r;
        int kept = overlayAssembleFlatFrame(&in, &r);
        CHECK(r.rawCount == 11 && kept == 11 && kept <= OVERLAY_HARD_MAX_LAYERS);
        CHECK(r.modelsUp == 1 && r.modelsCarryPointer == 0);
        CHECK((r.keptLayerMask & (M_MODELS | M_BEAM | M_DOT | M_PALETTE | M_DOCK
                                  | M_STATS | M_TOAST))
              == (M_MODELS | M_BEAM | M_DOT | M_PALETTE | M_DOCK | M_STATS | M_TOAST));
    }

    // 3. Void / dark space + grip screen adjust (groundGrid + groundGlow + stickBadge + readout toast)
    //    for both integrated pointer (11 layers) and quad pointer fallback (13 layers).
    {
        OverlayFlatFrameInput in = makeDreamaHostBaseFrame();
        in.roomOn = 0;
        in.screenAdjustActive = 1;
        in.hoverCorner = 1;
        in.cornerSidePositive = 1;
        in.groundRefVisible = 1;
        in.groundShowGrid = 1;
        in.groundShowLineAndGlow = 1;
        in.groundArtReady = 1;
        in.groundSwapchainReady = 1;
        in.stickBadgeVisible = 1;
        in.stickBadgeArtReady = 1;
        in.stickBadgeAlpha = 1.0f;
        in.stickBadgeSwapchainReady = 1;
        in.toastDrawnKind = TOAST_SCREEN_READOUT;
        in.noticeShowing = 0;

        // 3a. Integrated pointer: 11 layers, corner handle suppressed during screenAdjustActive
        OverlayFlatFrameResult r;
        int kept = overlayAssembleFlatFrame(&in, &r);
        CHECK(r.rawCount == 11 && kept == 11 && kept <= OVERLAY_HARD_MAX_LAYERS);
        CHECK((r.rawLayerMask & (M_ROOM | M_DIMMER | M_HANDLE)) == 0u);
        CHECK((r.keptLayerMask & (M_GGRID | M_GGLOW | M_GLOW | M_VIDEO_L | M_VIDEO_R
                                  | M_STATS | M_PALETTE | M_DOCK | M_MODELS | M_BADGE | M_TOAST))
              == r.keptLayerMask);

        // Integrated models-with-pointer is NEVER dropped even under a tight cap (cap 7: 11 -> 7)
        in.maxLayerCount = 7;
        kept = overlayAssembleFlatFrame(&in, &r);
        CHECK(kept == 7);
        CHECK((r.keptLayerMask & (M_TOAST | M_GGLOW | M_GGRID | M_STATS)) == 0u);
        CHECK((r.keptLayerMask & (M_MODELS | M_PALETTE | M_DOCK | M_VIDEO_L | M_VIDEO_R))
              == (M_MODELS | M_PALETTE | M_DOCK | M_VIDEO_L | M_VIDEO_R));

        // 3b. Quad pointer fallback (13 layers) + exact production drop ladder under tighter caps
        in.modelImagePointer = 0;
        in.maxLayerCount = OVERLAY_HARD_MAX_LAYERS;
        kept = overlayAssembleFlatFrame(&in, &r);
        CHECK(r.rawCount == 13 && kept == 13 && kept <= OVERLAY_HARD_MAX_LAYERS);

        // Cap 12: drops toast only
        in.maxLayerCount = 12;
        CHECK(overlayAssembleFlatFrame(&in, &r) == 12);
        CHECK((r.keptLayerMask & M_TOAST) == 0u);
        CHECK((r.keptLayerMask & (M_GGLOW | M_GGRID | M_MODELS | M_STATS | M_BADGE))
              == (M_GGLOW | M_GGRID | M_MODELS | M_STATS | M_BADGE));

        // Cap 10: drops toast, groundGlow, groundGrid
        in.maxLayerCount = 10;
        CHECK(overlayAssembleFlatFrame(&in, &r) == 10);
        CHECK((r.keptLayerMask & (M_TOAST | M_GGLOW | M_GGRID)) == 0u);
        CHECK((r.keptLayerMask & (M_MODELS | M_STATS | M_BADGE))
              == (M_MODELS | M_STATS | M_BADGE));

        // Cap 9: also drops bare controller models (beam & dot quads remain!)
        in.maxLayerCount = 9;
        CHECK(overlayAssembleFlatFrame(&in, &r) == 9);
        CHECK((r.keptLayerMask & M_MODELS) == 0u);
        CHECK((r.keptLayerMask & (M_BEAM | M_DOT | M_STATS | M_BADGE))
              == (M_BEAM | M_DOT | M_STATS | M_BADGE));

        // Cap 8: also drops stats overlay (palette, strip, video, pointer, stickBadge remain!)
        in.maxLayerCount = 8;
        CHECK(overlayAssembleFlatFrame(&in, &r) == 8);
        CHECK((r.keptLayerMask & M_STATS) == 0u);
        CHECK((r.keptLayerMask & (M_VIDEO_L | M_VIDEO_R | M_PALETTE | M_DOCK
                                  | M_BEAM | M_DOT | M_BADGE))
              == (M_VIDEO_L | M_VIDEO_R | M_PALETTE | M_DOCK | M_BEAM | M_DOT | M_BADGE));

        // Cap 7: also drops stick badge; essential desktop, palette, strip & pointer stay intact
        in.maxLayerCount = 7;
        CHECK(overlayAssembleFlatFrame(&in, &r) == 7);
        CHECK((r.keptLayerMask & M_BADGE) == 0u);
        CHECK((r.keptLayerMask & (M_GLOW | M_VIDEO_L | M_VIDEO_R | M_PALETTE | M_DOCK
                                  | M_BEAM | M_DOT))
              == (M_GLOW | M_VIDEO_L | M_VIDEO_R | M_PALETTE | M_DOCK | M_BEAM | M_DOT));

        // 3c. Absolute worst-case Dreama Host frame: add hand-lock hint modal (+2 layers) = 15 <= 16
        in.maxLayerCount = OVERLAY_HARD_MAX_LAYERS;
        in.handHintVisible = 1;
        in.handHintHover = 1;
        kept = overlayAssembleFlatFrame(&in, &r);
        CHECK(r.rawCount == 15 && kept == 15 && kept <= OVERLAY_HARD_MAX_LAYERS);
        CHECK((r.keptLayerMask & (M_HINT | M_HINT_MARK | M_PALETTE | M_DOCK
                                  | M_STATS | M_TOAST | M_BEAM | M_DOT))
              == (M_HINT | M_HINT_MARK | M_PALETTE | M_DOCK | M_STATS | M_TOAST | M_BEAM | M_DOT));
    }

    // 4. Passthrough + dimmer + grip adjust: real xr_layers.c addModelLayer skips models in
    //    passthrough, automatically falling back to beam + dot quads -> 13 layers <= 16.
    {
        OverlayFlatFrameInput in = makeDreamaHostBaseFrame();
        in.roomOn = 0;
        in.passthrough = 1;
        in.passthroughDim = 1;
        in.dimmerArtReady = 1;
        in.dimmerSwapchainReady = 1;
        in.screenAdjustActive = 1;
        in.groundRefVisible = 1;
        in.groundShowGrid = 1;
        in.groundShowLineAndGlow = 1;
        in.groundArtReady = 1;
        in.groundSwapchainReady = 1;
        in.stickBadgeVisible = 1;
        in.stickBadgeArtReady = 1;
        in.stickBadgeAlpha = 1.0f;
        in.stickBadgeSwapchainReady = 1;
        in.toastDrawnKind = TOAST_SCREEN_READOUT;
        in.noticeShowing = 0;

        OverlayFlatFrameResult r;
        int kept = overlayAssembleFlatFrame(&in, &r);
        CHECK(r.modelsUp == 0 && r.modelsCarryPointer == 0);
        CHECK(r.rawCount == 13 && kept == 13 && kept <= OVERLAY_HARD_MAX_LAYERS);
        CHECK((r.keptLayerMask & (M_ROOM | M_MODELS)) == 0u);
        CHECK((r.keptLayerMask & (M_DIMMER | M_GGRID | M_GGLOW | M_VIDEO_L | M_VIDEO_R
                                  | M_STATS | M_PALETTE | M_DOCK | M_BADGE | M_BEAM | M_DOT | M_TOAST))
              == (M_DIMMER | M_GGRID | M_GGLOW | M_VIDEO_L | M_VIDEO_R
                  | M_STATS | M_PALETTE | M_DOCK | M_BADGE | M_BEAM | M_DOT | M_TOAST));
    }

    // 5. Cross-session sanity check through the same real assembly function:
    //    - MOONLIGHT suppresses palette/strip/groundRef/stickBadge/dimmer and keeps legacy bar + transport
    //    - LOCAL_FILE admits palette/dock/danmaku/subtitle/transport and stays <= 16
    {
        OverlayFlatFrameInput in = makeDreamaHostBaseFrame();
        in.sessionKind = SESSION_KIND_MOONLIGHT;
        in.roomOn = 0;
        in.passthrough = 0;
        in.passthroughDim = 1;
        in.dimmerArtReady = 1;
        in.dimmerSwapchainReady = 1;
        in.groundRefVisible = 1;
        in.groundShowGrid = 1;
        in.groundShowLineAndGlow = 1;
        in.groundArtReady = 1;
        in.groundSwapchainReady = 1;
        in.stickBadgeVisible = 1;
        in.stickBadgeArtReady = 1;
        in.stickBadgeAlpha = 1.0f;
        in.stickBadgeSwapchainReady = 1;
        in.barArea = 1;
        in.transportHasContent = 1;
        in.transportSwapchainReady = 1;
        in.legacyBarOtherButtons = 6;
        in.legacyCogButton = 1;
        in.danmakuReady = 1;
        in.danmakuEyes = 2;
        in.subtitleVisible = 1;
        in.subtitleReady = 1;

        OverlayFlatFrameResult r;
        int kept = overlayAssembleFlatFrame(&in, &r);
        CHECK(kept <= OVERLAY_HARD_MAX_LAYERS);
        CHECK((r.rawLayerMask & (M_PALETTE | M_DOCK | M_DIMMER | M_GGRID | M_GGLOW
                                 | M_BADGE | M_DM_0 | M_DM_1 | M_SUB)) == 0u);
        CHECK((r.keptLayerMask & (M_TRANSPORT | M_HANDLE | M_BAR_BTN | M_COG_BTN | M_MODELS))
              == (M_TRANSPORT | M_HANDLE | M_BAR_BTN | M_COG_BTN | M_MODELS));

        in.sessionKind = SESSION_KIND_LOCAL_FILE;
        in.transportWanted = 1;
        in.barArea = 0;
        kept = overlayAssembleFlatFrame(&in, &r);
        CHECK(kept <= OVERLAY_HARD_MAX_LAYERS);
        CHECK((r.keptLayerMask & (M_PALETTE | M_DOCK | M_TRANSPORT | M_DM_0 | M_DM_1
                                  | M_SUB | M_MODELS))
              == (M_PALETTE | M_DOCK | M_TRANSPORT | M_DM_0 | M_DM_1 | M_SUB | M_MODELS));
        CHECK((r.rawLayerMask & (M_BAR_BTN | M_COG_BTN)) == 0u);
    }
}

static float dmDriftWrap180(float d) {
    while (d > 180.0f) d -= 360.0f;
    while (d <= -180.0f) d += 360.0f;
    return d;
}

static Vec3 dmDriftEvalCylinderTexel(const OverlaySurfaceGeom* s, float u, float v) {
    float localYaw = (0.5f - u) * s->centralAngle;
    float cylH = (s->radius * s->centralAngle) / s->aspectRatio;
    float yLocal = (0.5f - v) * cylH;
    Vec3 pLocal = { -s->radius * sinf(localYaw), yLocal, -s->radius * cosf(localYaw) };
    Vec3 off = quatRotate(s->axisPose.orientation, pLocal);
    return (Vec3){
        s->axisPose.position.x + off.x,
        s->axisPose.position.y + off.y,
        s->axisPose.position.z + off.z
    };
}

typedef struct {
    OverlaySurroundSegment segs[OVERLAY_SURROUND_MAX_SEGMENTS];
    float verts[OVERLAY_SURROUND_MAX_SEGMENTS * 4 * 6];
    int segCount;
    int drawTexW;
    int drawTexH;
    int projSrcW;
    int projSrcH;
    XrPosef eyePose;
    OverlayDanmakuProjView pv;
    float vp[16];
} DmDriftProjFrame;

static int dmDriftBuildProjFrame(const OverlaySurfaceGeom* s,
                                 int drawTexW, int drawTexH, int projSrcW, int projSrcH,
                                 XrPosef eyePose, XrFovf eyeFullFov,
                                 DmDriftProjFrame* out) {
    memset(out, 0, sizeof(*out));
    out->segCount = overlayBuildSurroundFlatSegments(s, out->segs, OVERLAY_SURROUND_MAX_SEGMENTS);
    if (out->segCount <= 0) return 0;
    int built = overlayBuildSurroundProjVertices(out->segs, out->segCount, drawTexW, drawTexH,
                                                 projSrcW, projSrcH, out->verts,
                                                 (int)(sizeof(out->verts) / sizeof(out->verts[0])));
    if (built != out->segCount) return 0;
    out->drawTexW = drawTexW;
    out->drawTexH = drawTexH;
    out->projSrcW = projSrcW;
    out->projSrcH = projSrcH;
    out->eyePose = eyePose;
    overlayComputeDanmakuProjView(s, eyePose, eyeFullFov, 2160, 2160, 4096, 4096, 4096,
                                  OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG, &out->pv);
    if (out->pv.visible) {
        float proj[16], view[16];
        projectionFromFov(proj, out->pv.fov, 0.05f, 100.0f);
        viewFromPose(view, eyePose);
        matMul(out->vp, proj, view);
    }
    return 1;
}

// Evaluates texture coordinate (u, v) on the pre-built flat-segment vertices produced by
// overlayBuildSurroundFlatSegments + overlayBuildSurroundProjVertices, projects through
// overlayComputeDanmakuProjView + projectionFromFov + viewFromPose, and unprojects back
// into world space (simulating the OpenXR projection layer compositor).
static int dmDriftEvalProjTexel(const DmDriftProjFrame* pf, float u, float v,
                                Vec3* outWorldPos, Vec3* outUnprojDir) {
    if (pf->segCount <= 0) return 0;
    int idx = (int)floorf(u * (float)pf->segCount);
    if (idx < 0) idx = 0;
    if (idx >= pf->segCount) idx = pf->segCount - 1;
    const OverlaySurroundSegment* seg = &pf->segs[idx];
    const float* vBase = pf->verts + idx * 4 * 6;
    float su = (seg->u1 > seg->u0) ? ((u - seg->u0) / (seg->u1 - seg->u0)) : 0.5f;
    float tv = 1.0f - v; // v=0 top -> tv=1, v=1 bottom -> tv=0

    // Interpolate xyz and uvq from the exact vertex buffer (0=TL, 1=TR, 2=BL, 3=BR)
    float interp[6];
    for (int k = 0; k < 6; k++) {
        float top = vBase[0 * 6 + k] * (1.0f - su) + vBase[1 * 6 + k] * su;
        float bot = vBase[2 * 6 + k] * (1.0f - su) + vBase[3 * 6 + k] * su;
        interp[k] = bot * (1.0f - tv) + top * tv;
    }
    float uScale = pf->projSrcW > 0 ? ((float)pf->drawTexW / (float)pf->projSrcW) : 1.0f;
    float vScale = pf->projSrcH > 0 ? ((float)pf->drawTexH / (float)pf->projSrcH) : 1.0f;
    float gotS = interp[3] / (interp[5] > 1e-6f ? interp[5] : 1.0f);
    float gotT = interp[4] / (interp[5] > 1e-6f ? interp[5] : 1.0f);
    if (fabsf(gotS - u * uScale) > 1e-4f || fabsf(gotT - tv * vScale) > 1e-4f) {
        return -1;
    }
    Vec3 pWorld = { interp[0], interp[1], interp[2] };
    if (outWorldPos != NULL) *outWorldPos = pWorld;
    if (!pf->pv.visible) return 1;

    const float* vp = pf->vp;
    float cx = vp[0] * pWorld.x + vp[4] * pWorld.y + vp[8] * pWorld.z + vp[12];
    float cy = vp[1] * pWorld.x + vp[5] * pWorld.y + vp[9] * pWorld.z + vp[13];
    float cw = vp[3] * pWorld.x + vp[7] * pWorld.y + vp[11] * pWorld.z + vp[15];
    if (cw <= 1e-5f) return 1;
    float ndcX = cx / cw;
    float ndcY = cy / cw;
    if (fabsf(ndcX) > 1.0f || fabsf(ndcY) > 1.0f) return 1;

    float l = tanf(pf->pv.fov.angleLeft), r = tanf(pf->pv.fov.angleRight);
    float d = tanf(pf->pv.fov.angleDown), uF = tanf(pf->pv.fov.angleUp);
    Vec3 rayEye = { 0.5f * (ndcX + 1.0f) * (r - l) + l,
                    0.5f * (ndcY + 1.0f) * (uF - d) + d,
                    -1.0f };
    if (outUnprojDir != NULL) *outUnprojDir = quatRotate(pf->eyePose.orientation, rayEye);
    return 2;
}

static void testSurroundWorldAzimuthStabilityAcrossHeadTurn(void) {
    const float deg2rad = (float)M_PI / 180.0f;
    const float rad2deg = 180.0f / (float)M_PI;
    const Vec3 anchor = { 0.0f, 0.0f, 0.0f };
    const XrPosef screenPose = { { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, -3.0f } };
    const XrFovf fullFov = { -52.0f * deg2rad, 52.0f * deg2rad, 52.0f * deg2rad, -52.0f * deg2rad };

    // 1. Real path sweep psi in -60..+60 deg (0.1 deg steps) through:
    //    overlaySurroundStepLevelYaw -> overlaySurroundStepTexYaw ->
    //    overlayComputeSurroundSurfaceAtHeadYaw -> overlaySurroundApplyLevelResidual ->
    //    overlayComputeSurroundBandFrame -> overlaySurroundRemapInstances ->
    //    native cylinder AND projection (overlayBuildSurroundFlatSegments +
    //    overlayBuildSurroundProjVertices + overlayComputeDanmakuProjView).
    const float testElevs[8] = { -28.0f, -40.0f, -50.0f, -70.0f, -10.0f, -5.0f, 0.0f, 35.0f };
    const int testManual[8] = { 0, 1, 1, 1, 1, 1, 1, 1 };
    const float testAlphas[5] = { -60.0f, -30.0f, 0.0f, 30.0f, 60.0f };
    for (int ie = 0; ie < 8; ie++) {
        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_SURROUND;
        cfg.screenFovDeg = 50.0f;
        cfg.screenVFovDeg = 29.0f;
        cfg.screenCenterElevDeg = 0.0f;
        cfg.screenDistM = 3.0f;
        cfg.cylinderSupported = 1;
        cfg.fontDeg = (ie == 3) ? 2.0f : 1.4f;
        cfg.requestedRows = (ie == 3) ? 5 : 4;
        cfg.surroundManual = testManual[ie];
        cfg.surroundElevDeg = testElevs[ie];
        cfg.surroundRadiusM = 1.8f;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        CHECK(lay.effectivePos == DANMAKU_POS_SURROUND);
        float eC = 0.5f * (lay.topElevDeg + lay.botElevDeg);
        float vs[3] = { lay.texMarginV + 0.04f, 0.5f, 1.0f - lay.texMarginV - 0.04f };

        float prevLevel = 0.0f, prevTex = 0.0f;
        int levelValid = 0, texValid = 0;
        float maxCylAzErr = 0.0f, maxProjAzErr = 0.0f, maxMidElErr = 0.0f;
        float maxLevelTiltErr = 0.0f;
        int projSamples = 0;
        float eyePitchDeg = (eC < -45.0f) ? -35.0f : 0.0f;

        for (int step = -600; step <= 600; step++) {
            float psiDeg = 0.1f * (float)step;
            XrQuaternionf qYaw = axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, psiDeg * deg2rad);
            XrQuaternionf qPitch = axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, eyePitchDeg * deg2rad);
            XrQuaternionf headOri = quatNorm(quatMul(qYaw, qPitch));

            int lv = 0;
            float levelYaw = overlaySurroundStepLevelYaw(headOri, anchor, anchor, &lay, 3.0f,
                                                         prevLevel, levelValid, &lv);
            CHECK(lv == 1);
            prevLevel = levelYaw;
            levelValid = lv;

            float texYaw = overlaySurroundStepTexYaw(levelYaw, eC, prevTex, texValid);
            prevTex = texYaw;
            texValid = 1;

            OverlaySurfaceGeom sCyl, sProj;
            CHECK(overlayComputeSurroundSurfaceAtHeadYaw(anchor, screenPose, 3.0f, 1, &lay,
                                                         texYaw, &sCyl) == 1);
            overlaySurroundApplyLevelResidual(&sCyl, anchor, eC, texYaw, levelYaw);
            CHECK(overlayComputeSurroundSurfaceAtHeadYaw(anchor, screenPose, 3.0f, 0, &lay,
                                                         texYaw, &sProj) == 1);
            overlaySurroundApplyLevelResidual(&sProj, anchor, eC, texYaw, levelYaw);

            // Band axis stays levelled at levelYaw (tangent at gaze is horizontal)
            Vec3 nCyl = quatRotate(sCyl.axisPose.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });
            Vec3 gazeHoriz = { -sinf(levelYaw), 0.0f, -cosf(levelYaw) };
            Vec3 tangent = {
                nCyl.y * gazeHoriz.z - nCyl.z * gazeHoriz.y,
                nCyl.z * gazeHoriz.x - nCyl.x * gazeHoriz.z,
                nCyl.x * gazeHoriz.y - nCyl.y * gazeHoriz.x
            };
            float tLen = sqrtf(tangent.x * tangent.x + tangent.y * tangent.y + tangent.z * tangent.z);
            float ty = tLen > 1e-5f ? (tangent.y / tLen) : 0.0f;
            if (ty < -1.0f) ty = -1.0f;
            if (ty > 1.0f) ty = 1.0f;
            float tiltDeg = fabsf(asinf(ty)) * rad2deg;
            if (tiltDeg > maxLevelTiltErr) maxLevelTiltErr = tiltDeg;

            OverlaySurroundBandFrame bf;
            CHECK(overlayComputeSurroundBandFrame(anchor, screenPose, &lay, texYaw, &bf) == 1);

            XrPosef eyePose = { headOri, { 0.0f, 0.0f, 0.0f } };
            DmDriftProjFrame pf;
            CHECK(dmDriftBuildProjFrame(&sProj, lay.texW, lay.texH, 4096, 1024,
                                        eyePose, fullFov, &pf) == 1);
            for (int ia = 0; ia < 5; ia++) {
                float alpha = testAlphas[ia];
                for (int iv = 0; iv < 3; iv++) {
                    DanmakuGpuInstance inst;
                    memset(&inst, 0, sizeof(inst));
                    float w = 0.08f, h = 0.06f;
                    inst.rect[0] = 0.5f - alpha / lay.widthDeg - 0.5f * w;
                    inst.rect[1] = vs[iv] - 0.5f * h;
                    inst.rect[2] = w;
                    inst.rect[3] = h;
                    inst.colorAlpha[3] = 1.0f;
                    if (overlaySurroundRemapInstances(&bf, NULL, &inst, 1) != 1) {
                        continue;
                    }
                    float uC = inst.rect[0] + 0.5f * inst.rect[2];
                    float vC = inst.rect[1] + 0.5f * inst.rect[3];

                    Vec3 ptCyl = dmDriftEvalCylinderTexel(&sCyl, uC, vC);
                    float azCyl = atan2f(-ptCyl.x, -ptCyl.z) * rad2deg;
                    float errCyl = fabsf(dmDriftWrap180(azCyl - alpha));
                    if (errCyl > maxCylAzErr) maxCylAzErr = errCyl;

                    if (iv == 1) {
                        float elCyl = atan2f(ptCyl.y, sqrtf(ptCyl.x * ptCyl.x + ptCyl.z * ptCyl.z)) * rad2deg;
                        float expectEl = atanf(tanf(eC * deg2rad) * cosf((alpha - levelYaw * rad2deg) * deg2rad)) * rad2deg;
                        float elErr = fabsf(elCyl - expectEl);
                        if (elErr > maxMidElErr) maxMidElErr = elErr;
                    }

                    Vec3 ptProj = { 0, 0, 0 }, unprojDir = { 0, 0, 0 };
                    int pr = dmDriftEvalProjTexel(&pf, uC, vC, &ptProj, &unprojDir);
                    CHECK(pr > 0); // -1 means UV mismatch in overlayBuildSurroundProjVertices
                    float azSeg = atan2f(-ptProj.x, -ptProj.z) * rad2deg;
                    float errSeg = fabsf(dmDriftWrap180(azSeg - alpha));
                    if (errSeg > maxProjAzErr) maxProjAzErr = errSeg;
                    if (pr == 2) {
                        float azUnp = atan2f(-unprojDir.x, -unprojDir.z) * rad2deg;
                        float errUnp = fabsf(dmDriftWrap180(azUnp - alpha));
                        if (errUnp > maxProjAzErr) maxProjAzErr = errUnp;
                        projSamples++;
                    }
                }
            }
        }
        printf("  [surround-drift] e=%+5.1f: cylAz=%.4f projAz=%.4f midEl=%.4f tilt=%.4f deg (projSamples=%d)\n",
               eC, maxCylAzErr, maxProjAzErr, maxMidElErr, maxLevelTiltErr, projSamples);
        CHECK(projSamples > 0);
        CHECK(maxLevelTiltErr < 0.01f);
        CHECK(maxCylAzErr <= 0.05f);
        CHECK(maxProjAzErr <= 0.05f);
        CHECK(maxMidElErr <= 0.05f);
    }

    // 2. Content-hash cache reuse (overlayDanmakuContentHash) across psi in -60..+60 deg:
    //    verifies stale-texture reuse on a new axisPose stays within 0.05 deg for SURROUND
    //    (both 3072 normal bucket and 2048 smaller bucket), while non-surround hash stays unchanged.
    {
        const float hashElevs[2] = { -28.0f, -50.0f };
        const int hashTexWs[2] = { DANMAKU_TEX_W, 2048 };
        for (int ie = 0; ie < 2; ie++) {
            OverlayDanmakuZoneConfig cfg;
            memset(&cfg, 0, sizeof(cfg));
            cfg.requestedPos = DANMAKU_POS_SURROUND;
            cfg.screenFovDeg = 50.0f;
            cfg.screenVFovDeg = 29.0f;
            cfg.screenDistM = 3.0f;
            cfg.cylinderSupported = 1;
            cfg.fontDeg = 1.4f;
            cfg.requestedRows = 4;
            cfg.surroundManual = (ie == 1);
            cfg.surroundElevDeg = hashElevs[ie];
            cfg.surroundRadiusM = 1.8f;
            OverlayDanmakuZoneLayout lay;
            overlayResolveDanmakuZone(&cfg, &lay);
            float eC = 0.5f * (lay.topElevDeg + lay.botElevDeg);
            for (int iw = 0; iw < 2; iw++) {
                int texW = hashTexWs[iw];
                float maxHashAzErr = 0.0f;
                for (int ia = 0; ia < 5; ia++) {
                    float alpha = testAlphas[ia];
                    float prevLevel = 0.0f, prevTex = 0.0f;
                    int levelValid = 0, texValid = 0;
                    uint64_t cachedHash = 0;
                    int cacheValid = 0;
                    float cachedU = 0.5f, cachedV = 0.5f;
                    for (int step = -600; step <= 600; step++) {
                        float psiDeg = 0.1f * (float)step;
                        XrQuaternionf headOri = axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, psiDeg * deg2rad);
                        int lv = 0;
                        float levelYaw = overlaySurroundStepLevelYaw(headOri, anchor, anchor, &lay, 3.0f,
                                                                     prevLevel, levelValid, &lv);
                        prevLevel = levelYaw;
                        levelValid = lv;
                        float texYaw = overlaySurroundStepTexYaw(levelYaw, eC, prevTex, texValid);
                        prevTex = texYaw;
                        texValid = 1;

                        OverlaySurfaceGeom sCyl;
                        overlayComputeSurroundSurfaceAtHeadYaw(anchor, screenPose, 3.0f, 1, &lay, texYaw, &sCyl);
                        overlaySurroundApplyLevelResidual(&sCyl, anchor, eC, texYaw, levelYaw);
                        OverlaySurroundBandFrame bf;
                        overlayComputeSurroundBandFrame(anchor, screenPose, &lay, texYaw, &bf);

                        DanmakuGpuInstance inst;
                        memset(&inst, 0, sizeof(inst));
                        float w = 0.08f, h = 0.06f;
                        inst.rect[0] = 0.5f - alpha / lay.widthDeg - 0.5f * w;
                        inst.rect[1] = lay.texMarginV + 0.04f;
                        inst.rect[2] = w;
                        inst.rect[3] = h;
                        inst.colorAlpha[3] = 1.0f;
                        if (overlaySurroundRemapInstances(&bf, NULL, &inst, 1) != 1) {
                            cacheValid = 0;
                            continue;
                        }
                        OverlayDanmakuZoneLayout rb = lay;
                        rb.widthDeg = bf.bandWidthDeg;
                        OverlayDanmakuContentHashIn hin;
                        memset(&hin, 0, sizeof(hin));
                        hin.renderLayout = &rb;
                        hin.gpuInst = &inst;
                        hin.visible = 1;
                        hin.texW = texW;
                        hin.texH = lay.texH;
                        hin.eyeCount = 1;
                        hin.posFadeAlpha = 1.0f;
                        hin.effOpacity = 0.8f;
                        uint64_t hVal = overlayDanmakuContentHash(&hin);
                        if (!cacheValid || hVal != cachedHash) {
                            cachedHash = hVal;
                            cacheValid = 1;
                            cachedU = inst.rect[0] + 0.5f * inst.rect[2];
                            cachedV = inst.rect[1] + 0.5f * inst.rect[3];
                        }
                        Vec3 pt = dmDriftEvalCylinderTexel(&sCyl, cachedU, cachedV);
                        float az = atan2f(-pt.x, -pt.z) * rad2deg;
                        float err = fabsf(dmDriftWrap180(az - alpha));
                        if (err > maxHashAzErr) maxHashAzErr = err;
                    }
                }
                printf("  [surround-hash] e=%+5.1f texW=%d: maxCachedAzErr=%.4f deg\n",
                       eC, texW, maxHashAzErr);
                CHECK(maxHashAzErr <= 0.05f);
            }
        }
    }

    // 3. Scrolling comment world angular speed stays constant during a 60 deg/s head turn at 90 Hz
    {
        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_SURROUND;
        cfg.screenFovDeg = 50.0f;
        cfg.screenVFovDeg = 29.0f;
        cfg.screenDistM = 3.0f;
        cfg.cylinderSupported = 1;
        cfg.fontDeg = 1.4f;
        cfg.requestedRows = 4;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        float eC = 0.5f * (lay.topElevDeg + lay.botElevDeg);
        float prevLevel = 0.0f, prevTex = 0.0f;
        int levelValid = 0, texValid = 0;
        const float dt = 1.0f / 90.0f;
        const float scrollSpeedDegS = 10.0f;
        float prevAz = 0.0f;
        int hasPrev = 0;
        float maxPosErr = 0.0f, maxSpeedErr = 0.0f;
        for (int f = 0; f < 180; f++) {
            float t = (float)f * dt;
            float psiDeg = -60.0f + 60.0f * t;
            float alpha = -50.0f + scrollSpeedDegS * t;
            XrQuaternionf headOri = axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, psiDeg * deg2rad);
            int lv = 0;
            float levelYaw = overlaySurroundStepLevelYaw(headOri, anchor, anchor, &lay, 3.0f,
                                                         prevLevel, levelValid, &lv);
            prevLevel = levelYaw;
            levelValid = lv;
            float texYaw = overlaySurroundStepTexYaw(levelYaw, eC, prevTex, texValid);
            prevTex = texYaw;
            texValid = 1;

            OverlaySurfaceGeom sCyl;
            overlayComputeSurroundSurfaceAtHeadYaw(anchor, screenPose, 3.0f, 1, &lay, texYaw, &sCyl);
            overlaySurroundApplyLevelResidual(&sCyl, anchor, eC, texYaw, levelYaw);
            OverlaySurroundBandFrame bf;
            overlayComputeSurroundBandFrame(anchor, screenPose, &lay, texYaw, &bf);

            DanmakuGpuInstance inst;
            memset(&inst, 0, sizeof(inst));
            float w = 0.08f, h = 0.06f;
            inst.rect[0] = 0.5f - alpha / lay.widthDeg - 0.5f * w;
            inst.rect[1] = 0.5f - 0.5f * h;
            inst.rect[2] = w;
            inst.rect[3] = h;
            inst.colorAlpha[3] = 1.0f;
            CHECK(overlaySurroundRemapInstances(&bf, NULL, &inst, 1) == 1);
            Vec3 pt = dmDriftEvalCylinderTexel(&sCyl, inst.rect[0] + 0.5f * inst.rect[2], 0.5f);
            float az = atan2f(-pt.x, -pt.z) * rad2deg;
            float posErr = fabsf(dmDriftWrap180(az - alpha));
            if (posErr > maxPosErr) maxPosErr = posErr;
            if (hasPrev) {
                float vel = dmDriftWrap180(az - prevAz) / dt;
                float sErr = fabsf(vel - scrollSpeedDegS);
                if (sErr > maxSpeedErr) maxSpeedErr = sErr;
            }
            prevAz = az;
            hasPrev = 1;
        }
        printf("  [surround-scroll] 60 deg/s head turn @90Hz: maxPosErr=%.4f deg, maxVelErr=%.4f deg/s\n",
               maxPosErr, maxSpeedErr);
        CHECK(maxPosErr <= 0.05f);
        CHECK(maxSpeedErr <= 0.5f);
    }

    // 4. Projection swapchain narrowed-FOV & pose cache (overlayDanmakuProjSwapUnchanged):
    //    never reuses an old-psi image with a mismatched pose or narrowed FOV.
    {
        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_SURROUND;
        cfg.screenFovDeg = 50.0f;
        cfg.screenVFovDeg = 29.0f;
        cfg.screenDistM = 3.0f;
        cfg.cylinderSupported = 0;
        cfg.fontDeg = 1.4f;
        cfg.requestedRows = 4;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        OverlaySurfaceGeom s0, s1;
        overlayComputeSurroundSurfaceAtHeadYaw(anchor, screenPose, 3.0f, 0, &lay, 0.0f, &s0);
        overlayComputeSurroundSurfaceAtHeadYaw(anchor, screenPose, 3.0f, 0, &lay, 0.2f * deg2rad, &s1);

        XrPosef eye0 = { axisAngleQuat((Vec3){ 0, 1, 0 }, 0.0f), { 0, 0, 0 } };
        XrPosef eye1 = { axisAngleQuat((Vec3){ 0, 1, 0 }, 0.2f * deg2rad), { 0, 0, 0 } };
        OverlayDanmakuProjView pv0, pv1;
        overlayComputeDanmakuProjView(&s0, eye0, fullFov, 2160, 2160, 4096, 4096, 4096,
                                      OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG, &pv0);
        overlayComputeDanmakuProjView(&s1, eye1, fullFov, 2160, 2160, 4096, 4096, 4096,
                                      OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG, &pv1);

        OverlayDanmakuProjSwapCheck chk;
        memset(&chk, 0, sizeof(chk));
        chk.cacheValid = 1;
        chk.allocW = chk.cacheAllocW = 2048;
        chk.allocH = chk.cacheAllocH = 512;
        chk.surface = &s0;
        chk.cacheSurface = &s0;
        for (int e = 0; e < 2; e++) {
            chk.eyePoses[e] = chk.cacheEyePoses[e] = eye0;
            chk.eyeFullFovs[e] = chk.cacheEyeFullFovs[e] = fullFov;
            chk.cacheNarrowFovs[e] = pv0.fov;
            chk.pv[e] = pv0;
            chk.cachePvVis[e] = pv0.visible;
            chk.cachePvW[e] = pv0.width;
            chk.cachePvH[e] = pv0.height;
        }
        CHECK(overlayDanmakuProjSwapUnchanged(&chk) == 1);

        // Changing surface for a new psi invalidates cache
        chk.surface = &s1;
        CHECK(overlayDanmakuProjSwapUnchanged(&chk) == 0);
        chk.surface = &s0;

        // Changing eye pose invalidates cache
        chk.eyePoses[0] = eye1;
        CHECK(overlayDanmakuProjSwapUnchanged(&chk) == 0);
        chk.eyePoses[0] = eye0;

        // Changing narrowed pv.fov (even with identical fullFov & viewport px) invalidates cache
        chk.pv[0].fov.angleLeft += 0.005f;
        chk.pv[0].fov.angleRight += 0.005f;
        CHECK(overlayDanmakuProjSwapUnchanged(&chk) == 0);
    }

    // 5. Head translation <= 0.5 m keeps anchor fixed and anchor-space world azimuth within 0.05 deg;
    //    > 0.5 m re-anchors cleanly onto headPos; lane compression is independent of head yaw psi.
    {
        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_SURROUND;
        cfg.screenFovDeg = 50.0f;
        cfg.screenVFovDeg = 29.0f;
        cfg.screenDistM = 3.0f;
        cfg.cylinderSupported = 1;
        cfg.fontDeg = 1.4f;
        cfg.requestedRows = 4;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        float eC = 0.5f * (lay.topElevDeg + lay.botElevDeg);
        float k0 = overlaySurroundLaneCompression(lay.topElevDeg, lay.botElevDeg);
        CHECK(k0 > 0.80f && k0 < 0.92f);

        OverlaySurroundAnchor st = { 1, { 0.0f, 0.0f, 0.0f } };
        overlayUpdateSurroundAnchor(&st, (Vec3){ 0.49f, 0.0f, 0.0f }, 1, 0);
        CHECK_NEAR(st.pos.x, 0.0f, 1e-6f);
        // Sweep psi with head 0.25 m off anchor: anchor-space world azimuth stays within 0.05 deg
        float prevLevel = 0.0f, prevTex = 0.0f;
        int levelValid = 0, texValid = 0;
        float maxOffErr = 0.0f;
        Vec3 offHead = { 0.25f, 0.0f, 0.0f };
        for (int step = -60; step <= 60; step++) {
            XrQuaternionf headOri = axisAngleQuat((Vec3){ 0, 1, 0 }, (float)step * deg2rad);
            int lv = 0;
            float levelYaw = overlaySurroundStepLevelYaw(headOri, offHead, st.pos, &lay, 3.0f,
                                                         prevLevel, levelValid, &lv);
            prevLevel = levelYaw;
            levelValid = lv;
            float texYaw = overlaySurroundStepTexYaw(levelYaw, eC, prevTex, texValid);
            prevTex = texYaw;
            texValid = 1;
            OverlaySurfaceGeom sCyl;
            overlayComputeSurroundSurfaceAtHeadYaw(st.pos, screenPose, 3.0f, 1, &lay, texYaw, &sCyl);
            overlaySurroundApplyLevelResidual(&sCyl, st.pos, eC, texYaw, levelYaw);
            OverlaySurroundBandFrame bf;
            overlayComputeSurroundBandFrame(st.pos, screenPose, &lay, texYaw, &bf);
            DanmakuGpuInstance inst;
            memset(&inst, 0, sizeof(inst));
            float w = 0.08f, h = 0.06f;
            inst.rect[0] = 0.5f - 30.0f / lay.widthDeg - 0.5f * w;
            inst.rect[1] = 0.5f - 0.5f * h;
            inst.rect[2] = w;
            inst.rect[3] = h;
            inst.colorAlpha[3] = 1.0f;
            CHECK(overlaySurroundRemapInstances(&bf, NULL, &inst, 1) == 1);
            Vec3 pt = dmDriftEvalCylinderTexel(&sCyl, inst.rect[0] + 0.5f * inst.rect[2], 0.5f);
            Vec3 rel = vecSub(pt, st.pos);
            float az = atan2f(-rel.x, -rel.z) * rad2deg;
            float err = fabsf(dmDriftWrap180(az - 30.0f));
            if (err > maxOffErr) maxOffErr = err;
        }
        CHECK(maxOffErr <= 0.05f);

        // Crossing > 0.5 m re-anchors to headPos and shifts contentYaw to keep facing the screen
        overlayUpdateSurroundAnchor(&st, (Vec3){ 0.51f, 0.0f, 0.0f }, 1, 0);
        CHECK_NEAR(st.pos.x, 0.51f, 1e-6f);
        float newContentYawDeg = overlaySurroundContentYawRad(st.pos, screenPose, &lay) * rad2deg;
        CHECK_NEAR(newContentYawDeg, atan2f(0.51f, 3.0f) * rad2deg, 0.01f);
    }

    // 6. Rolled/pitched head + manual azimuth offset + cached clearance remap + row-count stability
    {
        OverlayDanmakuZoneConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.requestedPos = DANMAKU_POS_SURROUND;
        cfg.screenFovDeg = 50.0f;
        cfg.screenVFovDeg = 29.0f;
        cfg.screenDistM = 3.0f;
        cfg.cylinderSupported = 1;
        cfg.fontDeg = 1.4f;
        cfg.requestedRows = 4;
        cfg.surroundManual = 1;
        cfg.surroundAzOffsetDeg = 35.0f;
        cfg.surroundElevDeg = -28.0f;
        cfg.surroundRadiusM = 1.8f;
        OverlayDanmakuZoneLayout lay;
        overlayResolveDanmakuZone(&cfg, &lay);
        CHECK(lay.rows == 4);
        float eC = 0.5f * (lay.topElevDeg + lay.botElevDeg);
        float prevLevel = 0.0f, prevTex = 0.0f;
        int levelValid = 0, texValid = 0;
        float maxRolledErr = 0.0f;
        OverlaySurroundClearance clr;
        memset(&clr, 0, sizeof(clr));
        clr.active = 1;
        overlayComputeScreenBottomEdgeProfile(anchor, screenPose, 2.8f, 1.58f, 0.0f, 0, &clr.screenBot);
        static OverlaySurroundRemapCache rc;
        memset(&rc, 0, sizeof(rc));
        for (int step = -60; step <= 60; step++) {
            XrQuaternionf qY = axisAngleQuat((Vec3){ 0, 1, 0 }, (float)step * deg2rad);
            XrQuaternionf qP = axisAngleQuat((Vec3){ 1, 0, 0 }, -20.0f * deg2rad);
            XrQuaternionf qR = axisAngleQuat((Vec3){ 0, 0, 1 }, 15.0f * deg2rad);
            XrQuaternionf headOri = quatNorm(quatMul(quatMul(qY, qP), qR));
            int lv = 0;
            float levelYaw = overlaySurroundStepLevelYaw(headOri, anchor, anchor, &lay, 3.0f,
                                                         prevLevel, levelValid, &lv);
            prevLevel = levelYaw;
            levelValid = lv;
            float texYaw = overlaySurroundStepTexYaw(levelYaw, eC, prevTex, texValid);
            prevTex = texYaw;
            texValid = 1;
            OverlaySurfaceGeom sCyl;
            overlayComputeSurroundSurfaceAtHeadYaw(anchor, screenPose, 3.0f, 1, &lay, texYaw, &sCyl);
            overlaySurroundApplyLevelResidual(&sCyl, anchor, eC, texYaw, levelYaw);
            OverlaySurroundBandFrame bf;
            overlayComputeSurroundBandFrame(anchor, screenPose, &lay, texYaw, &bf);

            // Fixed comment at content centre -> world azimuth == +35 deg
            DanmakuGpuInstance inst;
            memset(&inst, 0, sizeof(inst));
            float w = 0.08f, h = 0.06f;
            inst.rect[0] = 0.5f - 0.5f * w;
            inst.rect[1] = 0.5f - 0.5f * h;
            inst.rect[2] = w;
            inst.rect[3] = h;
            inst.colorAlpha[3] = 1.0f;
            if (overlaySurroundRemapInstancesCached(&bf, &clr, &rc, &inst, 1) == 1) {
                Vec3 pt = dmDriftEvalCylinderTexel(&sCyl, inst.rect[0] + 0.5f * inst.rect[2], 0.5f);
                float az = atan2f(-pt.x, -pt.z) * rad2deg;
                float err = fabsf(dmDriftWrap180(az - 35.0f));
                if (err > maxRolledErr) maxRolledErr = err;
            }
        }
        CHECK(maxRolledErr <= 0.05f);
    }

    // 7. Non-surround strips (ABOVE / BELOW / CROSS / INSIDE) keep unchanged integer-texel hashing
    {
        const int nonSurPos[4] = {
            DANMAKU_POS_ABOVE, DANMAKU_POS_BELOW, DANMAKU_POS_CROSS, DANMAKU_POS_INSIDE
        };
        for (int ip = 0; ip < 4; ip++) {
            OverlayDanmakuZoneLayout lay;
            memset(&lay, 0, sizeof(lay));
            lay.effectivePos = nonSurPos[ip];
            lay.widthDeg = 60.0f;
            lay.heightDeg = 10.0f;
            lay.texW = 2048;
            lay.texH = 384;
            DanmakuGpuInstance instA, instB;
            memset(&instA, 0, sizeof(instA));
            instA.rect[0] = 500.0f / 2048.0f;
            instA.rect[1] = 0.25f;
            instA.rect[2] = 100.0f / 2048.0f;
            instA.rect[3] = 0.20f;
            instA.colorAlpha[3] = 1.0f;
            instB = instA;
            // +0.20 texel stays in the same integer texel bucket for non-surround
            instB.rect[0] = 500.20f / 2048.0f;
            OverlayDanmakuContentHashIn hinA, hinB;
            memset(&hinA, 0, sizeof(hinA));
            hinA.renderLayout = &lay;
            hinA.gpuInst = &instA;
            hinA.visible = 1;
            hinA.texW = 2048;
            hinA.texH = 384;
            hinA.eyeCount = 1;
            hinA.posFadeAlpha = 1.0f;
            hinA.effOpacity = 0.8f;
            hinB = hinA;
            hinB.gpuInst = &instB;
            CHECK(overlayDanmakuContentHash(&hinA) == overlayDanmakuContentHash(&hinB));
        }
    }
}

static void testDreamaHostMultiScreenLayerBudget(void) {
    // Case A: 3-screen Dreama Host (room + 2 primary stereo video + 2 extra screens +
    // extra outline + palette + models + beam + dot = 10 layers) -> all 10 kept.
    int slots10[10] = {
        OVERLAY_SLOT_OTHER,         // room
        OVERLAY_SLOT_OTHER,         // primary L
        OVERLAY_SLOT_OTHER,         // primary R
        OVERLAY_SLOT_EXTRA_SCREEN,  // screen 2
        OVERLAY_SLOT_EXTRA_SCREEN,  // screen 3
        OVERLAY_SLOT_EXTRA_OUTLINE, // hover outline
        OVERLAY_SLOT_OTHER,         // palette
        OVERLAY_SLOT_MODELS,        // controller models
        OVERLAY_SLOT_OTHER,         // beam
        OVERLAY_SLOT_OTHER          // dot
    };
    int keep[OVERLAY_FRAME_MAX_LAYERS];
    int kept = overlayApplyLayerBudget(slots10, 10, 32, keep);
    CHECK(kept == 10);
    for (int i = 0; i < 10; i++) CHECK(keep[i] == 1);

    // Case B: 16-screen Dreama Host (room + 2 primary stereo + 15 extra screens ordered closest
    // to farthest + extra outline + palette + models + beam + dot + toast = 24 layers).
    // M4: EXTRA_OUTLINE and EXTRA_SCREEN drop BEFORE TOAST and MODELS so the toast, controller
    // models, primary, palette, beam, and dot ALL survive at the 16-layer OpenXR cap, while the
    // farthest out-of-FOV extra screens are trimmed by gaze priority.
    int slots24[24];
    int n = 0;
    slots24[n++] = OVERLAY_SLOT_OTHER; // 0: room
    slots24[n++] = OVERLAY_SLOT_OTHER; // 1: primary L
    slots24[n++] = OVERLAY_SLOT_OTHER; // 2: primary R
    int extraStart = n;
    for (int i = 0; i < 15; i++) {
        slots24[n++] = OVERLAY_SLOT_EXTRA_SCREEN; // 3..17 (closest first, farthest last)
    }
    int outlineIdx = n;
    slots24[n++] = OVERLAY_SLOT_EXTRA_OUTLINE; // 18
    int paletteIdx = n;
    slots24[n++] = OVERLAY_SLOT_OTHER;         // 19: palette
    int modelsIdx = n;
    slots24[n++] = OVERLAY_SLOT_MODELS;        // 20: controller models
    int beamIdx = n;
    slots24[n++] = OVERLAY_SLOT_OTHER;         // 21: ray beam
    int dotIdx = n;
    slots24[n++] = OVERLAY_SLOT_OTHER;         // 22: ray dot
    int toastIdx = n;
    slots24[n++] = OVERLAY_SLOT_TOAST;         // 23: toast
    CHECK(n == 24);

    kept = overlayApplyLayerBudget(slots24, n, 32, keep);
    CHECK(kept == OVERLAY_HARD_MAX_LAYERS);
    // Core layers (room, primary L/R, palette, beam, dot) never drop
    CHECK(keep[0] == 1 && keep[1] == 1 && keep[2] == 1);
    CHECK(keep[paletteIdx] == 1 && keep[beamIdx] == 1 && keep[dotIdx] == 1);
    // Toast and controller models MUST survive when extra screens crowd the budget (M4)
    CHECK(keep[toastIdx] == 1);
    CHECK(keep[modelsIdx] == 1);
    // Extra outline drops first, then farthest 7 extra screens (6 core + toast + models + 8 extra = 16)
    CHECK(keep[outlineIdx] == 0);
    int extraKept = 0;
    for (int i = 0; i < 15; i++) {
        if (keep[extraStart + i]) {
            extraKept++;
        }
    }
    CHECK(extraKept == 8);
    for (int i = 0; i < 8; i++) CHECK(keep[extraStart + i] == 1);
    for (int i = 8; i < 15; i++) CHECK(keep[extraStart + i] == 0);
}

int main(void) {
    testImmersiveDimDropsAfterToast();
    testKeepSphereAlone();
    testRayKeptAtEveryDropLevel();
    testBandLevelAtGazeAndThroughPole();
    testSurroundBandDroppedInFrontOfNearScreen();
    testSurroundNearFallbackReadsWherePutAndIsLatched();
    testSurroundNearLatchSurvivesARestart();
    testSurroundTexYawStepsAndRemapCache();
    testManualBandAvoidanceHoldsOverEveryHeadYaw();
    testManualBandEnvelopeOnTiltedAndOffAxisScreens();
    testSubtitleUnderDraggedBandHysteresisAndEase();
    testDanmakuGiveWayUnits();
    testDanmakuGivesWayToSubtitlesForEveryHeadPose();
    testDanmakuGiveWayWithShakingSubtitles();
    testPictureVFovTableAndInsideBox();
    testDisparityDistanceTableAndCeilings();
    testContentDepthSmoothingAndHistogram98();
    testSharedCurvedAndChordOverlaySurfaces();
    testSection65LayerBudgetAllStates();
    testSlotGenerationTableGating();
    testAnchorMonotonicSnapshotClock();
    testRealProductionLayerBudgetAndDropLadder();
    testDanmakuPipelineUploadBeforeSnapshotAndGenGating();
    testAnchorClockUnderPublishLatencyS1();
    testSubtitleDropLadderHigherPriorityThanDanmaku();
    testSubtitleDepthTrackerMedianForwardOnlyAndCeilings();
    testSubtitleDepthSeqGatingAndForwardEaseS3();
    testSubtitlePlacementAndPinnedPaletteAvoidance();
    testSubtitleFloorStabilisedAgainstHeadBobS4();
    testG5aPercentageDepthModelAndThreeStepClamp();
    testG5aDanmakuZoneLayoutNarrowingAndFallbacks();
    testG5aZoneSurfaceBackingDirectDragAndShadowLadder();
    testA2ZoneElevationLimitsAndF3BidirectionalFallback();
    testA4DirectDragDoesNotOverwriteSavedOverhangBeyondCap();
    testA5FallbackAboveDisablesGapAndRowsDragAxes();
    testG5aReviewRound1ShouldFixB2ToB7();
    testM1PlacedVsViewerDistanceComfortFloor();
    testS1BucketHysteresisPaletteDragSuppressionAndFallback();
    testT5BucketRetryBackoffDragGuardAndMaxTries();
    testT4CrossDetentsSPlus8SPlus20MaxOnlyStripIncludesSPlus40();
    testS6ControlBarYieldTangentSpaceExactGap();
    testS7ResizeFallbackFadeAndScreenRadiusZeroCylinderCheck();
    testT3PositionFadeHeldLayoutControlBarHitTestAndReadout();
    testPartAA5NonOverlapOrderAndA6TiltedScreenPlaneLimits();
    testPartBSurroundDanmakuGeometryAnchorSegmentsAndHitPassThrough();
    testPartCC4StripPhysicalSizeAndSubtitlePositionOnDistancePush();
    testReviewRound2R2R6R7R9();
    testSubtitlesBelowScreenStackingFallbackAndCenterBugRegression();
    testReviewRound3T1T2T3T4T7T8();
    testDanmakuFacesViewerWithScreenAndTiltedSubtitles();
    testDanmakuProjectionSharpnessAndFallback();
    testDanmakuZoneStateAndProjSizing();
    testSurroundSphereDragAndAvoidance();
    testSurroundDragReviewFixes();
    testSurroundGreatCircleBandGeometryPlacementHitAndDrag();
    testGreatCircleReviewRound1Fixes();
    testSurroundBandLevelledAtHeadYaw();
    testNearScreenOverlaysSitOnTheScreenPlane();
    testFlatModeDockLayerBudget();
    testDreamaHostLayerBudgetAndDropPolicy();
    testDreamaHostMultiScreenLayerBudget();
    testSurroundWorldAzimuthStabilityAcrossHeadTurn();
    return checksDone("xr_overlay");
}
