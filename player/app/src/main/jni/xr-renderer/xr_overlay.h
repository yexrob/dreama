// Shared overlay surface geometry, stereoscopic layered-float depth placement,
// cross-screen danmaku zone layout & direct manipulation, 64-bin depth histogram
// 98th-percentile readout, and §6.5 layer budget math.
// Shared directly by G4/G5a (danmaku) and G3 (static subtitles) with zero GL,
// Android, or OpenXR runtime dependencies.

#ifndef XR_OVERLAY_H
#define XR_OVERLAY_H

#include <stdint.h>
#include "xr_math.h"
#include "xr_shared.h"
#include "xr_screen_ctrl.h"

// ============================================================================
// Tunable spatial, stereoscopic float, zone & direct-drag constants (待头显验证)
// ============================================================================

// Standard IPD used for disparity <-> distance conversion (§6.10, §6.13)
#define OVERLAY_IPD_M                     0.063f
// Hard stereoscopic comfort ceilings (§6.13): near layer <= 1.5 deg & >= 1.50 m
#define OVERLAY_MAX_NEAR_PHI_DEG          1.5f
#define OVERLAY_MIN_EYE_DIST_M            1.50f
// Assumed foreground content disparity for native SBS/OU (no depth map, §6.10/§6.13)
#define OVERLAY_NATIVE_3D_CONTENT_PHI_DEG 0.25f
// Automatic float clearance in front of 98th-percentile foreground content:
// Danmaku: +0.15 deg (§6.13); Subtitles: decoupled +0.10 deg (§6.11, §6.13)
#define OVERLAY_AUTO_MARGIN_PHI_DEG       0.15f
#define SUBTITLE_AUTO_MARGIN_PHI_DEG      0.10f
#define OVERLAY_FLOAT_STEP_DEG            0.05f
// G5a percentage-based float & 3-band spread model (§6.13)
#define OVERLAY_FLOAT_PCT_DEFAULT         35.0f
#define OVERLAY_FLOAT_PCT_MAX             50.0f
#define OVERLAY_FLOAT_PCT_STEP            5.0f
#define OVERLAY_INSIDE_MAX_FLOAT_PCT      10.0f
#define OVERLAY_INSIDE_MAX_SPREAD_PCT     5.0f
#define OVERLAY_SPREAD_OFF_PCT            0.0f
#define OVERLAY_SPREAD_SHALLOW_PCT        5.0f
#define OVERLAY_SPREAD_MEDIUM_PCT         10.0f
#define OVERLAY_SPREAD_DEEP_PCT           15.0f
// Temporal smoothing on content depth: instant forward, <= 0.05 deg/s retreat (§6.10)
#define OVERLAY_DEPTH_RETREAT_DEG_PER_S   0.05f
// Smooth depth & position transition duration (§5.6, §6.10, §6.13)
#define OVERLAY_DEPTH_ANIM_S              0.200f
#define OVERLAY_POS_FADE_S                0.200f
// Horizontal edge feather angular width: 4.0 deg cross-screen/strip, 1.5 deg inside, 12.0 deg surround (§6.13)
#define OVERLAY_EDGE_FEATHER_DEG          1.5f
#define OVERLAY_CROSS_FEATHER_DEG         4.0f
#define OVERLAY_SURROUND_FEATHER_DEG      12.0f
// Surround great-circle band geometry (S1/R6): 150 deg great-circle arc around viewer, real depth only
#define OVERLAY_SURROUND_RADIUS_MAX_M     1.8f
#define OVERLAY_SURROUND_RADIUS_MIN_M     0.8f
#define OVERLAY_SURROUND_DRAG_MIN_RADIUS_M 0.8f
#define OVERLAY_SURROUND_DRAG_MAX_RADIUS_M 6.0f
#define OVERLAY_SURROUND_DRAG_MIN_ELEV_DEG (-70.0f)
#define OVERLAY_SURROUND_DRAG_MAX_ELEV_DEG 70.0f
#define OVERLAY_SURROUND_ZENITH_HOLD_DEG  80.0f
#define OVERLAY_SURROUND_HOVER_HAPTIC_COOLDOWN_NS 600000000LL
#define OVERLAY_SURROUND_SCREEN_MARGIN_M  0.4f
// Below this screen distance an automatic band (radius >= RADIUS_MIN) cannot stay SCREEN_MARGIN in
// front of the picture, so automatic SURROUND resolves to the ABOVE strip (DANMAKU_CLAMP_SURROUND_NEAR)
#define OVERLAY_SURROUND_NEAR_SCREEN_M    (OVERLAY_SURROUND_RADIUS_MIN_M + OVERLAY_SURROUND_SCREEN_MARGIN_M)
// The fallback is latched (overlaySurroundNearStep): a band in front of the screen gives way to
// the strip only once the screen is put nearer than this, and comes back once it is put at
// NEAR_SCREEN_M or further, so the 1.2 m detent is firmly the band and a screen nudged around
// it never flickers between the two. Between the two a band keeps at least 0.3 m in front.
#define OVERLAY_SURROUND_NEAR_ENTER_M     1.10f
#define OVERLAY_SURROUND_SPAN_DEG         150.0f
#define OVERLAY_SURROUND_DEFAULT_CENTER_DEG (-28.0f)
#define OVERLAY_SURROUND_MIN_CENTER_DEG   (-50.0f)
#define OVERLAY_SURROUND_SCREEN_CLEARANCE_DEG 4.0f
#define OVERLAY_SURROUND_STACK_CLEARANCE_DEG  2.0f
// Auto placement clears the screen/stack for the band levelled at any head yaw within this many
// degrees of each profile point, so the clearance fade starts only past ~10 deg of head turn instead
// of at the first degree (the band top touches the clearance exactly at the gaze). The margin gives
// way (down to 0) before the requested rows do, so row counts at the -50 deg floor are unchanged.
#define OVERLAY_SURROUND_AUTO_GAZE_MARGIN_DEG 10.0f
#define OVERLAY_SURROUND_REANCHOR_DIST_M  0.5f
#define OVERLAY_SURROUND_FLAT_SEG_MAX_DEG 1.875f
#define OVERLAY_SURROUND_MAX_SEGMENTS     96
#define OVERLAY_SURROUND_EDGE_SAMPLES     9
// Hinged ABOVE/BELOW strip facing tilt cap (deg relative to screen) & rigid-cylinder hinge deviation limit (m)
#define OVERLAY_STRIP_MAX_HINGE_TILT_DEG  35.0f
#define OVERLAY_STRIP_CYL_HINGE_DEV_MAX_M 0.002f
// Narrowed per-eye projection FOV margin (deg), texture size bounds, area cap & shrink hysteresis
#define OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG  0.75f
#define OVERLAY_DANMAKU_PROJ_MAX_DIM         4096
#define OVERLAY_DANMAKU_PROJ_MIN_DIM         64
#define OVERLAY_DANMAKU_PROJ_MAX_PIXELS      2500000
#define OVERLAY_DANMAKU_PROJ_SHRINK_DELAY_NS 10000000000LL
#define OVERLAY_DANMAKU_PROJ_SRC_MAX_MIP_LVL 3
// Off-picture soft dark backing (#0E0F12, 2 deg soft edges, max 40%, 300 ms ease, §6.13)
#define OVERLAY_BACKING_MAX_ALPHA         0.40f
#define OVERLAY_BACKING_FEATHER_DEG       2.0f
#define OVERLAY_DIMMER_REF_ALPHA          0.58f
#define OVERLAY_BACKING_EASE_S            0.300f
// Cross-screen & above/below danmaku zone angular limits & defaults (§6.13, A5/A6)
#define OVERLAY_ZONE_MAX_WIDTH_DEG        100.0f
#define OVERLAY_ZONE_NO_CYL_MAX_WIDTH_DEG 60.0f
#define OVERLAY_ZONE_CYL_THRESHOLD_DEG    10.0f
#define OVERLAY_ABOVE_MAX_TOP_DEG         55.0f
#define OVERLAY_BELOW_MIN_BOT_DEG         (-50.0f)
#define OVERLAY_CROSS_MAX_TOP_DEG         18.0f
#define OVERLAY_SUBTITLE_SAFE_DEG         6.5f
#define OVERLAY_CROSS_MIN_OVERHANG_DEG    4.0f
#define OVERLAY_CROSS_MAX_OVERHANG_DEG    25.0f
#define OVERLAY_CROSS_DEFAULT_OVERHANG_DEG 10.0f
#define OVERLAY_STRIP_MIN_OVERHANG_DEG    4.0f
#define OVERLAY_STRIP_DEFAULT_OVERHANG_DEG 10.0f
#define OVERLAY_STRIP_MIN_GAP_DEG         1.0f
#define OVERLAY_ABOVE_MIN_GAP_DEG         OVERLAY_STRIP_MIN_GAP_DEG
#define OVERLAY_BELOW_MIN_GAP_DEG         OVERLAY_STRIP_MIN_GAP_DEG
#define OVERLAY_STRIP_MAX_GAP_DEG         6.0f
#define OVERLAY_STRIP_DEFAULT_GAP_DEG     1.0f
#define OVERLAY_STRIP_MIN_ROWS            1
#define OVERLAY_STRIP_MAX_ROWS            5
#define OVERLAY_STRIP_DEFAULT_ROWS        3
#define OVERLAY_TRACK_PITCH_RATIO         1.3f
#define OVERLAY_STRIP_PAD_DEG             0.5f
// Vertical texture headroom (+1 deg top, +1 deg bottom = +2 deg total) so 1.08x near-layer
// glyphs in the top row and descenders in the bottom row are never clipped (§6.13)
#define OVERLAY_ZONE_TEX_MARGIN_DEG       2.0f
// Per-layer visual & parallax speed cues (§6.13)
#define OVERLAY_FONT_SCALE_FAR            0.92f
#define OVERLAY_FONT_SCALE_MID            1.00f
#define OVERLAY_FONT_SCALE_NEAR           1.08f
#define OVERLAY_SPEED_SCALE_FAR           0.90f
#define OVERLAY_SPEED_SCALE_MID           1.00f
#define OVERLAY_SPEED_SCALE_NEAR          1.10f
#define OVERLAY_MAX_NEAR_SPEED_DEG_S      12.0f
// Control bar & toast downward yield when danmaku zone is BELOW (§6.13)
#define OVERLAY_BAR_YIELD_GAP_DEG         1.3f
#define OVERLAY_BAR_YIELD_MIN_BOT_DEG     (-30.0f)
#define OVERLAY_BAR_YIELD_WITH_SUB_MIN_BOT_DEG (-48.0f)
#define OVERLAY_TOAST_YIELD_GAP_DEG       2.7f
#define OVERLAY_TOAST_CLEARANCE_GAP_DEG   1.3f
#define OVERLAY_TOAST_SIDE_HYST_DEG       2.0f
#define OVERLAY_TOAST_YIELD_MIN_CENTER_DEG (-26.0f)
#define OVERLAY_STRIP_SIDE_HYST_DEG       2.0f
#define OVERLAY_STRIP_RESERVE_REDECIDE_DEG 0.5f
// Below-screen subtitle placement constants (default SUBTITLE_POS_BELOW)
#define OVERLAY_SUBTITLE_BELOW_GAP_DEG    0.6f
#define OVERLAY_SUBTITLE_BELOW_MIN_BOT    (-50.0f)
#define OVERLAY_SUBTITLE_ABOVE_MAX_TOP    55.0f
#define OVERLAY_SUBTITLE_BELOW_OCC_HYST_DEG 1.0f
// A manual band over the slot under the picture: the subtitles stay (1) in that slot when the
// band's footprint clears it, (2) go under the band while their bottom stays at or above
// OVERLAY_SUBTITLE_UNDER_BAND_MIN_BOT world elevation (no deeper to read them), and otherwise
// (3) keep that slot under the band (belowDanmakuAvoidState 2), where the comments crossing the
// subtitles fade instead (overlayDanmakuGiveWayStep). Danmaku never puts them inside the picture
// or above the screen: those are the T8 fallbacks for a slot out of reach (-50 deg) only, and a
// subtitle position the user chose stays where it is.
#define OVERLAY_SUBTITLE_UNDER_BAND_MIN_BOT (-32.0f)
// Back from the band's slot to under the band only with this much room to spare beneath the
// limit, so a band or screen dragged near the point where the subtitles no longer fit under it
// does not flip them between the two
#define OVERLAY_SUBTITLE_BELOW_FALLBACK_HYST_DEG 3.0f
// Direct danmaku-zone manipulation hitbox, rates & hand-tracking thresholds (§6.13)
#define OVERLAY_DMZONE_HIT_PAD_DEG        1.0f
#define OVERLAY_DMZONE_HIT_HYST_DEG       0.5f
#define OVERLAY_DMZONE_WIDTH_SPEED_DEG_S  20.0f
#define OVERLAY_DMZONE_DETENT_HOLD_NS     300000000LL
#define OVERLAY_DMZONE_HAND_HOLD_NS       350000000LL
#define OVERLAY_DMZONE_HAND_DEADZONE_M    0.015f
#define OVERLAY_DMZONE_HAND_GAP_DEG_PER_M 50.0f
#define OVERLAY_DMZONE_HAND_WIDTH_DEG_PER_M 200.0f
// Optional screen-plane drop shadow behind danmaku (default OFF, §6.13)
#define OVERLAY_SHADOW_OFFSET_DEG         0.4f
#define OVERLAY_SHADOW_BLUR_DEG           0.6f
#define OVERLAY_SHADOW_ALPHA              0.25f
// Small proud offset in front of video surface to avoid z-fighting (8 mm)
#define OVERLAY_PROUD_M                   0.008f
// Histogram bin count for depth map 98th percentile (§7)
#define OVERLAY_HIST_BINS                 64

// Resulting stereoscopic disparities, percentages & physical distances for the 3 depth bands.
typedef struct {
    float farPhiDeg;
    float midPhiDeg;
    float nearPhiDeg;
    float farDistM;
    float midDistM;
    float nearDistM;
    float appliedDeltaDeg;
    float maxPhiDeg;
    // G5a percentage-based model outputs (§6.13)
    float farPct;
    float midPct;
    float nearPct;
    float appliedSpreadPct;
    float maxFloatPct;
    int clampedByDist;
    int clampedByInside;
} OverlayDepthLayers;

// Computed OpenXR layer placement for a screen-anchored or viewer-centred overlay surface.
typedef struct {
    int useCylinder;     // 1 -> submit XrCompositionLayerCylinderKHR, 0 -> Quad or conical projection
    // Cylinder / frustum axis fields (used when useCylinder == 1 or useConicalProjection == 1)
    XrPosef axisPose;
    float radius;
    float centralAngle;
    float aspectRatio;   // width / height of the active overlay region
    // Quad / centre-pose fields (quad when !useCylinder && !useConicalProjection; band centre pose when conical)
    XrPosef quadPose;
    float quadWidth;
    float quadHeight;
    // Projection-layer metadata (used when useConicalProjection == 1:
    // hinged curved ABOVE/BELOW strips, and cylinderless SURROUND with conicalTiltRad == 0)
    int useConicalProjection;
    float conicalTiltRad;      // pitch about each segment's local +X axis (rad; 0 for great-circle SURROUND)
    float conicalBaseRadius;   // circle radius at hinge / great-circle midline t=0 (m)
    float conicalHingeOffsetY; // y offset of hinge / midline circle in axisPose local frame (m)
    float conicalHingeOffsetS; // signed distance from hinge circle to segment centre along segment +Y (m)
    float conicalBandHeight;   // physical height along the band / cone generator (m)
    float conicalChordTolM;    // >0 caps chord-to-arc deviation (m) for adaptive segment density
} OverlaySurfaceGeom;

// Sampled world-space edge profile (azimuth offset from screen direction, world elevation in deg)
// for full-width great-circle SURROUND clearance against wide, curved, tilted, or rolled screens.
typedef struct {
    int count;
    float azOffsetDeg[OVERLAY_SURROUND_EDGE_SAMPLES];
    float worldElevDeg[OVERLAY_SURROUND_EDGE_SAMPLES];
} OverlaySurroundEdgeProfile;

// Inputs to the G5a danmaku zone geometry & narrowing solver (§6.13).
typedef struct {
    int requestedPos;           // DANMAKU_POS_CROSS / ABOVE / BELOW / INSIDE
    float screenFovDeg;         // S: screen horizontal angular width (30..90 deg)
    float screenVFovDeg;        // V: screen vertical angular height (2*atan(tan(S/2)*h/w))
    float screenCenterElevDeg;  // screen center world elevation from viewer origin (deg)
    int hasScreenPitch;         // 1 when screenPitchDeg is supplied; 0 assumes screen faces viewer (-elev)
    float screenPitchDeg;       // screen plane pitch in degrees (0 = vertical, -elev = facing viewer)
    int hasScreenBotWorldElev;  // 1 when screenBotWorldElevDeg is supplied (used by SURROUND)
    float screenBotWorldElevDeg;// screen bottom edge world elevation from viewer anchor (deg)
    float screenDistM;          // D: screen placement distance (2..8 m)
    int cylinderSupported;      // 1 if XR_KHR_composition_layer_cylinder available
    int screenCurved;           // 1 if video screen itself is curved (affects flat-quad picU mapping)
    float screenRadius;         // screen cylinder radius in metres (> 0 when actually curved; <= 0 => flat quad)
    int roomOn;                 // 1 if inside a 3D baked cinema room (caps ABOVE/BELOW strip ends only)
    float roomMaxWidthDeg;      // wall angular width cap for ABOVE/BELOW when roomOn (<= 0 -> default 60 deg)
    int area;                   // 0 = FULL, 1 = HALF, 2 = QUARTER (used by CROSS & INSIDE)
    float fontDeg;              // 1.2 / 1.4 / 1.7 deg
    float requestedOverhangDeg; // e per side (4..25 for CROSS/ABOVE/BELOW, 0 for INSIDE)
    float requestedGapDeg;      // g (-3..+6 for ABOVE, +0.5..+6 for BELOW)
    int requestedRows;          // R (1..5 for ABOVE/BELOW)
    float belowTopOffsetDeg;    // extra downward reserve below picBot for below-screen subtitles (deg >= 0)
    int hasUnderScreenStackBotWorldElev;   // 1 when underScreenStackBotWorldElevDeg is supplied (T3 SURROUND)
    float underScreenStackBotWorldElevDeg; // world elevation of bottom of under-screen stack (subtitles + bar)
    int surroundManual;                    // 0 = automatic placement below screen/stack; 1 = manual on sphere
    float surroundAzOffsetDeg;             // manual azimuth offset relative to screen direction (deg)
    float surroundElevDeg;                 // manual band centre elevation on sphere (-70..+70 deg)
    float surroundRadiusM;                 // manual sphere radius around surround anchor (0.8..6.0 m)
    int hasScreenBotProfile;               // 1 when 3D screen bottom edge profile is supplied
    OverlaySurroundEdgeProfile screenBotProfile;
    int hasUnderScreenStackBotProfile;     // 1 when 3D under-screen stack bottom edge profile is supplied
    OverlaySurroundEdgeProfile underScreenStackBotProfile;
    // 1 when screenNear is supplied (overlaySurroundNearStep's latch, from where the screen was
    // put); otherwise the automatic band's near-screen fallback reads screenDistM statelessly
    int hasScreenNear;
    int screenNear;
} OverlayDanmakuZoneConfig;

// Resolved danmaku zone bounds, effective position after narrowing/fallback, dynamic viewport,
// picture-overlap bounds (for backing cutout & depth histogram), and clamp reasons (§6.13).
typedef struct {
    int effectivePos;           // effective DANMAKU_POS_* after fallback (BELOW->ABOVE, CROSS->INSIDE)
    int clampMask;              // DANMAKU_CLAMP_* bitmask
    float widthDeg;             // W: effective horizontal angular width of danmaku zone
    float overhangDeg;          // e = (W - S) / 2
    float minWidthDeg;          // minimum allowed width for current effectivePos
    float maxWidthDeg;          // maximum allowed width for current effectivePos
    float topElevDeg;           // top elevation of logical zone relative to screen centre (deg)
    float botElevDeg;           // bottom elevation of logical zone relative to screen centre (deg)
    float heightDeg;            // logical zone height: topElevDeg - botElevDeg
    float gapDeg;               // effective gap for ABOVE/BELOW
    int rows;                   // effective R (for ABOVE/BELOW) or track count (for CROSS/INSIDE)
    int trackCount;             // usable scroll track count
    // Picture overlap band in picture top-down [0..1] fraction for xr_depth.c histogram (0,0 = no overlap)
    float picOverlapTopFrac;
    float picOverlapBotFrac;
    // Picture rectangle in danmaku-zone texture UV [0..1] (picU0 > picU1 = no overlap)
    float picU0, picV0, picU1, picV1;
    // Top & bottom normalized margin inside texture V reserved for +2 deg glyph headroom
    float texMarginV;
    // Surface mode & dynamic render viewport inside allocated eye swapchain
    int isViewerCylinder;       // 1 when W > S + 10 deg && cylinderSupported
    float featherDeg;           // 4.0 deg (CROSS/ABOVE/BELOW) or 1.5 deg (INSIDE)
    int texW;                   // dynamic viewport width in [256..DANMAKU_TEX_W]
    int texH;                   // dynamic viewport height in [64..DANMAKU_TEX_H] (includes +2 deg margin)
    // Resolved surround sphere placement (automatic or manual)
    int surroundManual;         // 1 when user manually placed SURROUND band on sphere
    float surroundAzOffsetDeg;  // azimuth offset relative to screen direction (deg)
    float surroundRadiusM;      // sphere radius around surround anchor (m)
} OverlayDanmakuZoneLayout;

// Flags describing every active local-playback composition layer for §6.5 budget checks.
typedef struct {
    int roomOrDimmer;    // 0 or 1 (mutually exclusive)
    int glow;            // 0 or 1
    int videoEyes;       // 1 (mono) or 2 (stereo)
    int danmakuShadow;   // 0 or 1 (optional screen-plane drop shadow, default OFF)
    int danmakuEyes;     // 0 (none/off), 1 (flat/single-plane), or 2 (layered stereo at d_mid)
    int subtitle;        // 0 or 1 (G3 slot)
    int transportBar;    // 0 or 1
    int popupCard;       // 0 or 1
    int palette;         // 0 or 1
    int toastOrReadout;  // 0 or 1 (mutually exclusive with transportBar per §6.5/§6.7)
    int pointerRay;      // 0 or 1 (2 layers: beam + cursor dot)
    int controllerModel; // 0 or 1 (0 in hand tracking)
    int paletteDock;     // 0 or 1 (transport dock strip above palette, only when palette != 0)
} OverlayLayerFlags;

// ---- Disparity, percentage float & comfort ceiling math (§6.10, §6.13) ----

float overlayDisparityToDistM(float phiDeg, float screenDistM);
float overlayMaxPhiAtDistDeg(float screenDistM);
float overlayPctToDistM(float pct, float screenDistM);
float overlayPctToPhiDeg(float pct, float screenDistM);
float overlayPhiToPct(float phiDeg, float screenDistM);
float overlayMaxFloatPctAtDist(float screenDistM);

// Legacy degree-step depth layers helper (retained for compatibility).
void overlayComputeDepthLayers(float contentPhiDeg, int floatAuto,
                               int floatAutoOffsetSteps, int floatFixedSteps,
                               float layerSpreadDeg, float screenDistM,
                               OverlayDepthLayers* out);

// G5a percentage-based 3-layer depth solver (§6.13):
// - Applies INSIDE cap (f <= 10%, s <= 5%) unless debugLiftInsideCap != 0.
// - In floatAuto mode, pushes all 3 layers forward if far < contentPhi + 0.15 deg.
// - Enforces d_near >= 1.50 m and phi_near <= 1.5 deg via exact 3-step clamp:
//   (1) halve spread s -> (2) push all 3 back keeping halved s -> (3) stack at ceiling (s = 0).
void overlayComputeDepthLayersPct(float contentPhiDeg, int floatAuto,
                                  float floatPct, float spreadPct,
                                  float screenDistM, int position,
                                  int debugLiftInsideCap,
                                  OverlayDepthLayers* out);

// M1: Same solver using placed `screenDistM` (so light head lean does not wobble depth),
// while strictly enforcing the 1.50 m comfort floor and 1.5 deg disparity cap against the
// real `viewerDistM` when viewerDistM > 0.
void overlayComputeDepthLayersPctForViewer(float contentPhiDeg, int floatAuto,
                                           float floatPct, float spreadPct,
                                           float screenDistM, float viewerDistM,
                                           int position, int debugLiftInsideCap,
                                           OverlayDepthLayers* out);

float overlayResolveContentPhi(int stereoActive, int stereoSourceFormat,
                               float measuredDepthPhiDeg);
float overlayStepContentDepth(float curPhiDeg, float targetPhiDeg, float dt);

// Computes 64-bin 98th-percentile foreground crossed disparity (degrees) from a
// normalized [0..1] depth map (bottom-up GL row order) over screen vertical band
// [vTopFrac, vBotFrac] (measured top-down: 0 = top of picture, 1 = bottom).
float overlayHistogram98Percentile(const float* depthNorm, int w, int h,
                                   float vTopFrac, float vBotFrac,
                                   float convergence, float separation,
                                   float screenFovDeg);

// Per-eye horizontal UV shift for a given relative disparity deltaPhiDeg across a
// surface of horizontal angular width surfaceWidthDeg.
float overlayEyeShiftNormU(float deltaPhiDeg, float surfaceWidthDeg, int eyeIndex);

// ---- Shared G3/G4/G5a overlay surface geometry & danmaku zone solver ----

// Exact vertical FOV for a rectangular screen: 2 * atan(tan(H/2) * heightOverWidth).
float overlayVerticalFovDeg(float hFovDeg, float heightOverWidth);
// The picture's vertical angle from distM in front of its centre, as drawn: flat, the above off
// its horizontal angle hFovDeg; curved, 2 atan(h/2 / distM) with h the height the cylinder is
// drawn at (cylinderFit), since its edges come nearer than its centre and the flat formula off
// the curved horizontal angle put the picture's bottom 2.5 deg out at 70 deg, 5.6 at 90 and
// about 10 at 110, so whatever placed itself under the picture sat that far off it.
float overlayPictureVFovDeg(float hFovDeg, float heightOverWidth, float screenWidth,
                            float screenRadius, int screenCurved, float distM);

// Lazy GL init gate (B4): returns 1 only when danmaku is enabled (never initializes when OFF).
int overlayShouldInitDanmakuGl(int wantEnabled, int outlineMode);

// Bucketed eye swapchain sizing (B4/S1): chooses minimal swapchain dimensions covering neededW x neededH
// with ~5% downward shrink hysteresis, holding current allocation steady while dragging.
// Returns 1 if swapchain allocation should be (re)created.
int overlaySelectDanmakuSwapchainBucket(int neededW, int neededH,
                                        int curAllocW, int curAllocH,
                                        int dragging,
                                        int* outAllocW, int* outAllocH);

// S1: Returns 1 when any gesture that can continuously resize the danmaku zone (zone drag,
// screen adjust/move/resize, palette slider drag, hand row drag, or palette stick row repeat)
// is active so eye swapchains are never recreated mid-drag.
int overlayIsDanmakuBucketDragActive(int dmZoneDragActive, int screenAdjustActive,
                                     int screenGrabMode, int paletteSliderDragging,
                                     int paletteHandRowDragging, int paletteStickRowHolding);

// S1/T5: Bucket recreate, fallback, and retry back-off state machine. A failed recreate falls
// back to the previous bucket instead of latching glFailed and retries after back-off (5 s,
// then 30 s, max 3 total tries), never during a drag. glFailed latches ONLY on initial/fallback failure.
#define OVERLAY_BUCKET_RETRY_MAX_TRIES    3
#define OVERLAY_BUCKET_BACKOFF_1_NS       5000000000LL
#define OVERLAY_BUCKET_BACKOFF_2_NS       30000000000LL

typedef struct {
    int curW;
    int curH;
    int prevW;
    int prevH;
    int inResize;
    int inFallback;
    int failedTargetW;
    int failedTargetH;
    int failCount;
    int64_t nextRetryNs;
    int glFailed;
} DanmakuBucketState;

void overlayDanmakuBucketInit(DanmakuBucketState* st);
int overlayDanmakuBucketShouldResize(const DanmakuBucketState* st,
                                     int neededW, int neededH, int dragging,
                                     int64_t nowNs,
                                     int* outTargetW, int* outTargetH);
void overlayDanmakuBucketBeginResize(DanmakuBucketState* st, int targetW, int targetH);
void overlayDanmakuBucketOnAllocReady(DanmakuBucketState* st);
// Returns 1 when falling back to previous bucket (do NOT latch glFailed), 0 when glFailed latched.
int overlayDanmakuBucketOnAllocFail(DanmakuBucketState* st, int64_t nowNs);

// Eye submission integrity (B5): submits only when ALL requested eyes succeeded acquire/render.
int overlayResolveSubmittedDanmakuEyes(int requestedEyes, int drawnEyes);

// 200 ms fade-out state machine when switching danmaku position (§6.13, B6/S7/T3).
// Handles both manual position switches (holding incoming snapshot/uploads) and automatic
// resize-driven effective position changes (e.g. BELOW <-> ABOVE fallback, holding old layout)
// without snapping alpha back to 1 on mid-fade reversals or manual takeover.
typedef struct {
    int fadingOut;
    float alpha;
    int hasCommittedEffPos;
    int committedEffPos;
    int effFadeActive;
    int holdLayoutDuringManual;
    int recoveringManual;
    int recoveringEff;
} DanmakuPosFadeState;

void overlayPosFadeInit(DanmakuPosFadeState* st);
// Returns 1 when caller should adopt pending snapshot/uploads now, 0 while holding for old fade-out.
int overlayPosFadeStep(DanmakuPosFadeState* st,
                       int hasPendingSnapshot, int pendingEnabled, int pendingPosition,
                       int currentPosition, int hasActiveItems, int clearAtlasPending,
                       float dtSec);
// S7: Syncs committed effective position immediately (e.g. right after manual fade finishes).
void overlayPosFadeSyncEffective(DanmakuPosFadeState* st, int effectivePos);
// S7/T3: Steps 200 ms fade-out when effectivePos changes due to screen resize fallback (BELOW <-> ABOVE).
// Returns 1 while caller should keep using the held previous layout (for rendering, control-bar
// yield, zone hit test, and readout), 0 when caller should publish resolvedLayout.
int overlayPosFadeStepEffective(DanmakuPosFadeState* st,
                                int resolvedEffectivePos, int hasActiveItems,
                                int clearAtlasPending, int enabled, float dtSec);
// T3: Publishes the active layout (held layout during fade, else resolved) with current depth clamp
// flags so drawing, control-bar yield, zone hit test, and readout always agree 1:1.
void overlayPublishDanmakuLayout(const OverlayDanmakuZoneLayout* resolvedLayout,
                                 const OverlayDanmakuZoneLayout* heldLayout,
                                 int useHeldLayout, int hasHeldLayout,
                                 const OverlayDepthLayers* depth,
                                 OverlayDanmakuZoneLayout* outPublished);

int overlayComputeSurface(XrPosef screenPose, float screenWidth, float screenHeight,
                          float screenRadius, int screenCurved, int cylinderSupported,
                          int roomOn, int curveMode, float customCurvePct,
                          float screenDistM, float vTopFrac, float vBotFrac,
                          float popOutM, OverlaySurfaceGeom* out);
// R9: Uniformly scales a subtitle surface (quad or cylinder) by scale >= 1.0 around its bottom
// edge along screenPose +Y so far distance pushes keep >= 0.6x chosen angular text height and
// preserve the exact 1440:400 texel aspect without clipping.
void overlayScaleSubtitleSurfaceBottomAnchored(XrPosef screenPose, OverlaySurfaceGeom* surf,
                                               float scale);

// C4: Reference distance (3.0 m) for ABOVE/BELOW danmaku strip physical-size scaling so
// strips keep constant physical size relative to the screen during a distance push.
#define OVERLAY_STRIP_REF_DIST_M 3.0f
float overlayStripDistanceScale(float screenDistM);

// T1/U2: Latched side state for ABOVE/BELOW strips so mid-playback cues never flip the strip
// between ABOVE and BELOW until the screen moves (2 deg hysteresis) or belowTopOffsetDeg changes
// by > 0.5 deg (subtitles toggled, position switched, track loaded later, or sticky slot expansion).
typedef struct {
    int initialized;
    int requestedPos;
    int latchedSide;            // DANMAKU_POS_ABOVE or DANMAKU_POS_BELOW
    float lastScreenFovDeg;
    float lastScreenVFovDeg;
    float lastScreenCenterElevDeg;
    float lastScreenPitchDeg;
    float lastScreenDistM;
    float lastBelowTopOffsetDeg;
} DanmakuStripSideState;

void overlayStripSideInit(DanmakuStripSideState* st);
void overlayResolveDanmakuZone(const OverlayDanmakuZoneConfig* cfg,
                               OverlayDanmakuZoneLayout* out);
void overlayResolveDanmakuZoneWithSideLatch(const OverlayDanmakuZoneConfig* cfg,
                                            DanmakuStripSideState* sideState,
                                            OverlayDanmakuZoneLayout* out);

// Surround band viewer-anchor state (anchored on placement/recentre; re-anchors on > 0.5 m head move).
typedef struct {
    int valid;
    Vec3 pos;
} OverlaySurroundAnchor;

// One flat segment of a great-circle SURROUND band (rectangular) or hinged curved strip (trapezoid).
typedef struct {
    XrPosef pose;
    float width;     // midline width (m)
    float topWidth;  // top-rim width (m)
    float botWidth;  // bottom-rim width (m)
    float height;
    float u0;
    float u1;
} OverlaySurroundSegment;

// Surround great-circle danmaku band pure-C geometry helpers (S1/R6).
float overlaySurroundRadiusM(float screenDistM);
// 1 when an automatically placed SURROUND band would sit less than OVERLAY_SURROUND_SCREEN_MARGIN_M
// in front of a screen at screenDistM (screen nearer than OVERLAY_SURROUND_NEAR_SCREEN_M).
int overlaySurroundAutoTooNear(float screenDistM);
// The latched near-screen state from where the screen was put (placedDistM, screenSetDistRead):
// *latched 0 turns 1 below OVERLAY_SURROUND_NEAR_ENTER_M, 1 turns 0 at NEAR_SCREEN_M or further
// (the same 1e-4 m allowance overlaySurroundAutoTooNear keeps). Not seeded yet (*seeded 0), it
// starts on the band's side. Independent of the requested position, so a switch to SURROUND
// finds the state the screen is in. Returns the new state.
int overlaySurroundNearStep(int* latched, int* seeded, float placedDistM);
// What a placement saves of that latch (out[0] the state, out[1] the distance it reads; NEAR_VALUES
// in all): the state setDistM puts it in (a copy stepped, as the next frame steps it), so a pose
// saved the frame the stick or a drag puts the screen down carries the state it lands in.
void overlaySurroundNearSave(int latched, int seeded, float setDistM, float* out);
// Puts back what overlaySurroundNearSave saved with a restored placement: the stamp reads the
// saved distance while the screen sits where it was restored, and the latch starts in the saved
// state. saved NULL or unusable (a pose saved by an earlier build has neither) leaves both alone:
// the latch starts unseeded and reads the origin's distance, as before. Returns 1 when used.
int overlaySurroundNearRestore(const float* saved, XrPosef screenPose, ScreenSetDist* stamp,
                               int* latched, int* seeded);
// Maximum great-circle band centre elevation (deg) such that the band top edge (angular
// half-height `halfHeightDeg`) stays at or below `maxTopWorldElevDeg` at azimuth offset `azOffsetDeg`.
float overlaySurroundMaxCenterElevForAzimuth(float maxTopWorldElevDeg,
                                             float azOffsetDeg,
                                             float halfHeightDeg);
// World elevation (deg) of a great-circle band (centre elevation `centerElevDeg`, band latitude
// `phiDeg`: 0 = midline, +h/2 = top, -h/2 = bottom) at world azimuth offset `azRelDeg` from band
// centre (left-positive). Optionally outputs the corresponding band angle `thetaDeg` (+right).
float overlaySurroundWorldElevAtAzimuth(float centerElevDeg, float phiDeg,
                                        float azRelDeg, float* outThetaDeg);
// Computes the minimum world elevation (deg) of the screen's bottom edge across its full width
// relative to anchorPos.
float overlayComputeScreenBottomWorldElevDeg(Vec3 anchorPos, XrPosef screenPose,
                                             float screenWidth, float screenHeight,
                                             float screenRadius, int screenCurved,
                                             float fallbackElevDeg);
// Samples the screen's bottom edge across its full width relative to anchorPos, returning
// (azimuth offset from screen direction, world elevation) in degrees for great-circle clearance.
void overlayComputeScreenBottomEdgeProfile(Vec3 anchorPos, XrPosef screenPose,
                                           float screenWidth, float screenHeight,
                                           float screenRadius, int screenCurved,
                                           OverlaySurroundEdgeProfile* out);
// Computes the minimum world elevation (deg) of the under-screen stack bottom (subtitles + bar)
// across the screen's full width relative to anchorPos.
float overlayComputeUnderScreenStackBottomWorldElevDeg(Vec3 anchorPos, XrPosef screenPose,
                                                       float screenWidth, float screenRadius,
                                                       int screenCurved, float screenDistM,
                                                       float stackBotRelDeg,
                                                       float fallbackElevDeg);
// Samples the under-screen stack bottom (subtitles + bar) across the screen's full width relative
// to anchorPos for great-circle clearance.
void overlayComputeUnderScreenStackBottomEdgeProfile(Vec3 anchorPos, XrPosef screenPose,
                                                     float screenWidth, float screenRadius,
                                                     int screenCurved, float screenDistM,
                                                     float stackBotRelDeg,
                                                     OverlaySurroundEdgeProfile* out);
void overlayUpdateSurroundAnchor(OverlaySurroundAnchor* st, Vec3 headPos, int headValid, int forceReanchor);
void overlayComputeSurroundVerticalBounds(float screenBotWorldElevDeg, int rows, float fontDeg,
                                          float* outCenterElevDeg, float* outTopElevDeg,
                                          float* outBotElevDeg);
// T3: Surround vertical bounds clearing both screen bottom (-4 deg) and under-screen stack bottom
// (subtitles + bar position, -2 deg), staying within -50 deg and dropping rows down to 1 before overlapping.
void overlayComputeSurroundVerticalBoundsWithStack(float screenBotWorldElevDeg,
                                                   int hasStackBotWorldElev,
                                                   float stackBotWorldElevDeg,
                                                   int requestedRows, float fontDeg,
                                                   int* outEffectiveRows,
                                                   float* outCenterElevDeg,
                                                   float* outTopElevDeg,
                                                   float* outBotElevDeg);
// Full-width great-circle surround vertical bounds clearing every sample in screenBotProfile
// (-4 deg) and optional stackBotProfile (-2 deg), keeping default -28 deg and limit -50 deg.
void overlayComputeSurroundVerticalBoundsFromProfiles(
        const OverlaySurroundEdgeProfile* screenBotProfile,
        const OverlaySurroundEdgeProfile* stackBotProfile,
        int requestedRows, float fontDeg,
        int* outEffectiveRows,
        float* outCenterElevDeg,
        float* outTopElevDeg,
        float* outBotElevDeg);
// Computes the great-circle SURROUND danmaku surface centred on `anchorPos`, aligned to
// `screenPose`'s yaw (+ manual azimuth offset) and pitched by the band's centre elevation.
// When `cylinderSupported` is non-zero, returns a native pitched XrCompositionLayerCylinderKHR
// surface (`useCylinder = 1, useConicalProjection = 0`); when the cylinder extension is missing,
// returns a segmented projection surface (`useCylinder = 0, useConicalProjection = 1`).
int overlayComputeSurroundSurface(Vec3 anchorPos, XrPosef screenPose, float screenDistM,
                                  int cylinderSupported, const OverlayDanmakuZoneLayout* layout,
                                  OverlaySurfaceGeom* out);
int overlayBuildSurroundFlatSegments(const OverlaySurfaceGeom* cylSurf,
                                     OverlaySurroundSegment* outSegs, int maxSegs);

// Surround band levelled where the viewer looks. The band is the great circle through the
// anchor with frame B = yaw(psi) * pitch(e) (no roll), psi = the viewer's head yaw, so its
// tangent is horizontal at azimuth psi. Content stays anchored in world azimuth: content x in
// [0,1] covers contentYaw +/- contentWidthDeg/2 (x = 0 at the left edge), and a point at world
// azimuth a sits at band angle Theta(a - psi), elevation atan(tan e * cos(a - psi)) on the midline.
// The texture covers exactly the content window: band angles [bandCenter -/+ bandWidth/2].
// Band angles and azimuth offsets are left-positive (same as yaw = atan2(-dx, -dz)).
typedef struct {
    int valid;
    float headYawRad;       // psi
    float contentYawRad;    // content window centre: screen azimuth (+ manual offset)
    float screenYawRad;     // screen azimuth from the anchor (clearance profiles reference)
    float centerElevDeg;    // e
    float halfSpanDeg;      // padded angular half-height of the texture (tan-mapped rows)
    float contentWidthDeg;  // world-azimuth span of the content window (layout widthDeg, 150)
    float bandCenterDeg;    // band angle of the texture centre, measured from psi
    float bandWidthDeg;     // band angle covered by the texture (cylinder central angle)
} OverlaySurroundBandFrame;

// Head yaw driving the band (radians, left-positive). Exact from the head's forward vector for
// any roll up to OVERLAY_SURROUND_POLE_BLEND_FROM_DEG of pitch; from there to
// OVERLAY_SURROUND_POLE_BLEND_TO_DEG it blends to the yaw the head's up vector gives, which
// goes through straight up or down without a step, and carries on the same way past it (the
// head pitched back over, the forward vector pointing behind). It holds the previous value only
// when both are degenerate. No smoothing: a 0.05 deg hysteresis keeps psi (and the band
// texture) unchanged under tracking jitter while the head is still. Orientation alone is enough.
#define OVERLAY_SURROUND_HEAD_YAW_DEADBAND_DEG 0.05f
#define OVERLAY_SURROUND_POLE_BLEND_FROM_DEG 80.0f
#define OVERLAY_SURROUND_POLE_BLEND_TO_DEG 89.5f
// A manual band is levelled at the head yaw, so where it crosses the screen moves as the head
// turns. What subtitles and the control bar avoid is its reach over every head yaw from which
// any of the screen can be in view: the screen's half width plus OVERLAY_SURROUND_AVOID_FIELD_
// HALF_DEG either side of the screen (the headset's field: PICO 4, 105 deg across), at most
// 90 deg, so it depends on where the screen, band and subtitles are and never moves with the
// head. With the head pitched or rolled more of the band's sides can come into view and cross
// the subtitles; those comments give way (overlayDanmakuGiveWayStep) rather than the subtitles.
#define OVERLAY_SURROUND_AVOID_FIELD_HALF_DEG 52.5f
#define OVERLAY_SURROUND_AVOID_YAW_RANGE_MAX_DEG 90.0f
#define OVERLAY_SURROUND_AVOID_YAW_GRID_DEG 10.0f
// The head may stand this far off where the footprint is taken from: the band, nearer (or
// farther) than the screen, then crosses it up to atan(s / rB) - atan(s / D) off, which the
// footprint is grown by either way
#define OVERLAY_SURROUND_AVOID_HEAD_SHIFT_M 0.2f
float overlaySurroundAvoidYawHalfRangeDeg(float screenFovDeg);
float overlaySurroundStepHeadYaw(XrQuaternionf headOri, float prevYawRad, int prevValid,
                                 int* outValid);
// The yaw a band about anchorPos is levelled at for a head at headPos (B4), so the band looks
// level where the gaze column crosses it while the head is off the anchor (levelled at the
// head's own heading it tilted there by 1.4 deg 0.2 m off a 0.8 m sphere and 13.5 deg 0.5 m
// off). With the head at the anchor it is the heading (overlaySurroundStepHeadYaw); it stays
// within OVERLAY_SURROUND_LEVEL_MAX_DEG of the heading, goes back to it as the band's crossing
// leaves the view (50..80 deg from the gaze) and near straight up or down, and the same
// deadband holds it under jitter. Needs only the layout's elevation and
// sphere (the band frame's yaw does not feed back into either).
#define OVERLAY_SURROUND_LEVEL_MAX_DEG 45.0f
#define OVERLAY_SURROUND_LEVEL_DAMP 0.05f
#define OVERLAY_SURROUND_LEVEL_ITERS 12
#define OVERLAY_SURROUND_LEVEL_FADE_FROM_DEG 50.0f
#define OVERLAY_SURROUND_LEVEL_FADE_TO_DEG 80.0f
// ... and back to the heading as the head nears the band's sphere: from 0.65 of its radius out
// the gaze column's crossing swings round and levelling there tilts the band worse than the
// heading does (0.6 m off a 0.8 m sphere, the worst over the gaze directions: 50 deg against
// 25). Faded over 0.50..0.65 no gaze sees it tilt more than with the heading, and walking out
// through it turns the yaw at most 1.5 deg per cm (over 0.63..0.65, 16 mm on the smallest
// sphere: 17 deg per cm). The re-anchor (0.5 m) keeps the head within 0.625 of the smallest
// sphere; this keeps the yaw safe without it.
#define OVERLAY_SURROUND_LEVEL_OFFSET_FADE_FROM 0.50f
#define OVERLAY_SURROUND_LEVEL_OFFSET_FADE_TO 0.65f
float overlaySurroundStepLevelYaw(XrQuaternionf headOri, Vec3 headPos, Vec3 anchorPos,
                                  const OverlayDanmakuZoneLayout* layout, float screenDistM,
                                  float prevYawRad, int prevValid, int* outValid);
// Midline band angle (deg) of world azimuth offset azRelDeg from psi: atan2(sin d cos e, cos d),
// unwrapped onto the same turn as azRelDeg (monotonic in azRelDeg).
float overlaySurroundMidlineBandAngleDeg(float centerElevDeg, float azRelDeg);
// Band angle (deg) at band latitude phiDeg whose world azimuth offset from psi is azRelDeg.
float overlaySurroundBandAngleForAzimuth(float centerElevDeg, float phiDeg, float azRelDeg);
// World azimuth offset from psi and world elevation (deg) of band point (thetaDeg, phiDeg).
void overlaySurroundBandPointWorld(float centerElevDeg, float thetaDeg, float phiDeg,
                                   float* outAzRelDeg, float* outElevDeg);
// Content window centre azimuth (rad): screen azimuth from anchorPos + manual azimuth offset.
float overlaySurroundContentYawRad(Vec3 anchorPos, XrPosef screenPose,
                                   const OverlayDanmakuZoneLayout* layout);
int overlayComputeSurroundBandFrame(Vec3 anchorPos, XrPosef screenPose,
                                    const OverlayDanmakuZoneLayout* layout, float headYawRad,
                                    OverlaySurroundBandFrame* out);
// Surround surface for the viewer's head yaw (the renderer's surface). overlayComputeSurroundSurface
// is this surface for a viewer facing the content window centre (headYaw = contentYaw).
int overlayComputeSurroundSurfaceAtHeadYaw(Vec3 anchorPos, XrPosef screenPose, float screenDistM,
                                           int cylinderSupported,
                                           const OverlayDanmakuZoneLayout* layout,
                                           float headYawRad, OverlaySurfaceGeom* out);
// Worst-case along-band compression of world-azimuth spacing over every head yaw and row:
// cos(max(|top|, |bot|)) / cos(heightDeg / 2). Kotlin's surround lane gap divides by it.
float overlaySurroundLaneCompression(float topElevDeg, float botElevDeg);

// Auto-placement clearance kept at every head yaw: comments whose top enters the screen-bottom
// (-4 deg) or under-screen stack (-2 deg) clearance fade out over 1.5 deg; outside the screen's
// azimuth span the ceiling rises 1 deg per deg so comments never pop at the screen's side edges.
#define OVERLAY_SURROUND_CLEARANCE_FADE_DEG  1.5f
#define OVERLAY_SURROUND_CLEARANCE_TAPER     1.0f
typedef struct {
    int active;
    OverlaySurroundEdgeProfile screenBot;
    int hasStackBot;
    OverlaySurroundEdgeProfile stackBot;
} OverlaySurroundClearance;
// Highest allowed top elevation (deg) at azimuth azRelScreenDeg from the screen direction.
float overlaySurroundClearanceCeilingDeg(const OverlaySurroundClearance* clr, float azRelScreenDeg);
// Backing hole (u0, v0, u1, v1 in band texture UV; empty when u0 >= u1) covering the band
// columns whose top edge enters the clearance, deepening from the top edge with the intrusion.
void overlaySurroundClearanceBackingHole(const OverlaySurroundBandFrame* bf,
                                         const OverlaySurroundClearance* clr,
                                         float zoneVMin, float outRect[4]);

// Per-eye narrowed asymmetric projection frustum and native-density viewport sizing
// for great-circle SURROUND and hinged curved ABOVE/BELOW strips.
typedef struct {
    int visible;           // 1 if any part of the surface intersects eyeFullFov
    XrFovf fov;            // narrowed asymmetric FOV (eye pose stays unchanged)
    int width;             // per-eye render viewport width (px)
    int height;            // per-eye render viewport height (px)
    float fovWDeg;         // narrowed horizontal FOV span (deg)
    float fovHDeg;         // narrowed vertical FOV span (deg)
    float pxPerDegX;       // resulting horizontal angular density (width / fovWDeg)
    float pxPerDegY;       // resulting vertical angular density (height / fovHDeg)
    float nativePxPerDegX; // headset native horizontal density (recommendedEyeW / eyeFullHFovDeg)
    float nativePxPerDegY; // headset native vertical density (recommendedEyeH / eyeFullVFovDeg)
    int cappedX;           // 1 if horizontal viewport hit the max-texture / 4096 cap
    int cappedY;           // 1 if vertical viewport hit the max-texture / 4096 cap
} OverlayDanmakuProjView;

// Computes a per-eye narrowed asymmetric projection FOV tightly covering all visible segments
// of `surf` inside `eyeFullFov` (+ `marginDeg` guard band) and the pixel viewport achieving
// >= headset native density in both axes (capped at 4096, glMaxTexSize, runtime maxEye, and
// OVERLAY_DANMAKU_PROJ_MAX_PIXELS total area per eye by lowering density uniformly).
int overlayComputeDanmakuProjView(const OverlaySurfaceGeom* surf,
                                  XrPosef eyePose, XrFovf eyeFullFov,
                                  int recommendedEyeW, int recommendedEyeH,
                                  int maxEyeW, int maxEyeH, int glMaxTexSize,
                                  float marginDeg,
                                  OverlayDanmakuProjView* out);

// Per-eye projection swapchain grow/shrink pool state (caps total area <= 2.5 MP and shrinks
// back down after OVERLAY_DANMAKU_PROJ_SHRINK_DELAY_NS continuously below half allocated area).
typedef struct {
    int allocW;
    int allocH;
    int64_t underHalfSinceNs;
} OverlayDanmakuProjPoolState;

void overlayDanmakuProjPoolInit(OverlayDanmakuProjPoolState* st);
int overlayStepDanmakuProjPool(OverlayDanmakuProjPoolState* st,
                               int wantW, int wantH,
                               int maxCapW, int maxCapH,
                               int dragging, int64_t nowNs,
                               int* outNewW, int* outNewH);

// Separates layout/input zone-active state from per-frame layer submission so off-FOV conical
// projection culling never disturbs subtitles, control bar yield, toasts, or zone drags, and
// never falls through to the direct cylinder/quad branch when a conical projection was culled.
typedef struct {
    int zoneActive;       // 1 whenever danmaku is enabled, laid out, and has content or outline
    int submitProjLayer;  // 1 -> submit conical XrCompositionLayerProjection this frame
    int submitDirectEyes; // 0/1/2 -> direct cylinder/quad eye layers; always 0 when useConicalProj
} OverlayDanmakuFrameState;

void overlayResolveDanmakuFrameState(int glReady, int surfaceValid,
                                     int visibleItems, int showOutline,
                                     int useConicalProj, int projRendered,
                                     int requestedEyes, int directDrawnEyes,
                                     OverlayDanmakuFrameState* out);

// Places the danmaku zone physically at real mid distance `midDistM` (§6.13):
// - ABOVE/BELOW strips hinge on the edge nearest the screen and pitch toward screenPlacementOrigin()
//   in all modes (including in-room mode, where strips tilt toward the theater seat), clamped to +/-35 deg.
// - CROSS and INSIDE stay strictly coplanar with screenPose (pitch-0 bit-exactness holds for
//   CROSS/INSIDE only).
int overlayComputeDanmakuZoneSurface(XrPosef screenPose, float screenWidth, float screenHeight,
                                     float screenRadius, int screenCurved, int cylinderSupported,
                                     int roomOn, float screenDistM, float screenCenterElevDeg,
                                     float midDistM, const OverlayDanmakuZoneLayout* layout,
                                     OverlaySurfaceGeom* out);

// Computes the non-projection fallback surface (coplanar strip cylinder/quad or pitched
// great-circle surround cylinder/quad) when projection GL/swapchain setup fails or is disabled.
int overlayComputeDanmakuFallbackSurface(Vec3 surroundAnchorPos, XrPosef screenPose,
                                         float screenWidth, float screenHeight,
                                         float screenRadius, int screenCurved,
                                         int cylinderSupported, int roomOn,
                                         float screenDistM, float screenCenterElevDeg,
                                         float midDistM, const OverlayDanmakuZoneLayout* layout,
                                         OverlaySurfaceGeom* out);
// Same, with the surround band levelled at the viewer's head yaw (renderer path).
int overlayComputeDanmakuFallbackSurfaceAtHeadYaw(Vec3 surroundAnchorPos, XrPosef screenPose,
                                                  float screenWidth, float screenHeight,
                                                  float screenRadius, int screenCurved,
                                                  int cylinderSupported, int roomOn,
                                                  float screenDistM, float screenCenterElevDeg,
                                                  float midDistM,
                                                  const OverlayDanmakuZoneLayout* layout,
                                                  float headYawRad, OverlaySurfaceGeom* out);

// Off-picture soft dark backing auto opacity (§6.13):
// AUTO: 0.40 * (1 - dimmerAlpha / 0.58) (0 in theater/void), OFF: 0, ON: 0.40; 300 ms ease.
float overlayComputeBackingTargetAlpha(int backingMode, int inRoomOrVoid, float dimmerAlpha);
float overlayStepBackingAlpha(float currentAlpha, float targetAlpha, float dtSec);

// Control bar & toast downward yield when danmaku zone is effectively BELOW and/or subtitles sit BELOW (§6.13).
float overlayComputeControlBarYieldVFrac(int danmakuActive, int effectivePos,
                                         float zoneBotElevDeg, float screenFovDeg,
                                         float screenVFovDeg, float screenCenterElevDeg);
float overlayComputeControlBarYieldVFracWithSubtitle(int danmakuActive, int effectivePos,
                                                     float zoneBotElevDeg,
                                                     int subtitleBelowActive,
                                                     float subtitleBotElevDeg,
                                                     float screenFovDeg,
                                                     float screenVFovDeg,
                                                     float screenCenterElevDeg);
float overlayComputeControlBarBottomRelDeg(int danmakuActive, int effectivePos,
                                           float zoneBotElevDeg,
                                           int subtitleBelowActive,
                                           float subtitleBotElevDeg,
                                           float screenFovDeg,
                                           float screenVFovDeg,
                                           float barScale);
float overlayComputeToastDropDeg(int danmakuActive, int effectivePos,
                                 float zoneBotElevDeg, float defaultDropDeg);
// T2: Signed view-space elevation (deg; negative = below gaze, positive = above gaze) for toasts
// & readouts clearing BOTH below-screen subtitle slot and BELOW danmaku strip (picking below stack
// or above screen/over-screen stack, whichever is closer to gaze within +55 deg ceiling).
float overlayComputeToastElevDeg(int danmakuActive, int effectivePos,
                                 float dmTopElevDeg, float dmBotElevDeg,
                                 int subtitleBelowActive, float subtitleSlotBotElevDeg,
                                 int subtitleAboveActive, float subtitleAboveTopElevDeg,
                                 float screenVFovDeg,
                                 float defaultDropDeg, float toastHalfHeightDeg);

// U5: Stateful toast & readout placement latch (allocation-free, embedded in XrCtx):
// - Readout stays strictly at the elevation chosen at the start of an adjust gesture (no mid-gesture jump).
// - Notice toasts apply 2 deg side hysteresis across notices, never flip while fading out, and never
//   flip side more than once per subtitle/BELOW-strip toggle.
typedef struct {
    int readoutLatched;
    float readoutElevDeg;
    int lastToastSide;         // 0 = unset, -1 = below, +1 = above
    int noticeActive;
    int noticeKind;
    int noticeArg;
    float noticeElevDeg;
    int noticeSide;            // -1 = below, +1 = above
    int lastStackMask;         // bit 0: subBelowActive, bit 1: dmBelowActive
    int flippedThisToggle;
} OverlayToastPlacementState;

void overlayToastPlacementInit(OverlayToastPlacementState* st);
float overlayStepReadoutElevDeg(OverlayToastPlacementState* st, int readoutActive,
                                int danmakuActive, int effectivePos,
                                float dmTopElevDeg, float dmBotElevDeg,
                                int subtitleBelowActive, float subtitleSlotBotElevDeg,
                                int subtitleAboveActive, float subtitleAboveTopElevDeg,
                                float screenVFovDeg,
                                float defaultDropDeg, float toastHalfHeightDeg);
float overlayStepNoticeToastElevDeg(OverlayToastPlacementState* st,
                                    int toastVisible, int fadingOut,
                                    int noticeKind, int noticeArg,
                                    int danmakuActive, int effectivePos,
                                    float dmTopElevDeg, float dmBotElevDeg,
                                    int subtitleBelowActive, float subtitleSlotBotElevDeg,
                                    int subtitleAboveActive, float subtitleAboveTopElevDeg,
                                    float screenVFovDeg,
                                    float defaultDropDeg, float toastHalfHeightDeg);

// Avoidance inputs derived from the active danmaku layout (including a manually placed SURROUND
// band projected into the screen's frame) so subtitles, control bar, and toasts avoid it cleanly.
typedef struct {
    int active;                    // 1 if danmaku participates in screen-frame avoidance
    int effectivePos;              // effective DANMAKU_POS_* for bar yield, above-sub, toast
    float topElevDeg;              // screen-relative top elevation (deg)
    float botElevDeg;              // screen-relative bottom elevation (deg)
    int belowSubOccActive;         // 1 when manual SURROUND overlaps screen horizontally (below-sub occluder)
    float belowSubOccTopRelDeg;    // manual band screen-relative top elevation (deg)
    float belowSubOccBotRelDeg;    // manual band screen-relative bottom elevation (deg)
    int inPicOccActive;            // 1 when manual SURROUND crosses the picture (informational:
                                   // subtitles inside the picture do not move for it)
    float inPicOccTopWorldElevDeg; // world top elevation (deg) of that crossing
    float inPicOccBotWorldElevDeg; // world bottom elevation (deg) of that crossing
} OverlayDanmakuAvoidance;

// Projects the manual SURROUND great-circle band's true 3D top/bottom edges directly onto
// the actual screen surface (flat plane or coaxial cylinder in `screenPose`'s local frame),
// yielding exact per-column screen-relative bounds for flat, curved, tilted, and rolled screens.
void overlayComputeDanmakuAvoidanceInputsForScreen(int zoneActive,
                                                   const OverlayDanmakuZoneLayout* layout,
                                                   int subtitleBelowActive,
                                                   float subtitleSlotBotElevDeg,
                                                   Vec3 anchorPos,
                                                   XrPosef screenPose,
                                                   float screenWidth,
                                                   float screenHeight,
                                                   float screenRadius,
                                                   int screenCurved,
                                                   float screenDistM,
                                                   float screenFovDeg,
                                                   float screenVFovDeg,
                                                   float screenCenterElevDeg,
                                                   float screenPitchDeg,
                                                   OverlayDanmakuAvoidance* out);

void overlayComputeDanmakuAvoidanceInputs(int zoneActive,
                                          const OverlayDanmakuZoneLayout* layout,
                                          int subtitleBelowActive,
                                          float subtitleSlotBotElevDeg,
                                          float screenFovDeg,
                                          float screenVFovDeg,
                                          float screenCenterElevDeg,
                                          float screenPitchDeg,
                                          OverlayDanmakuAvoidance* out);

// Exact-input cache for overlayComputeDanmakuAvoidanceInputsForScreen (avoids repeating the
// 65-sample + 20-step bisection 3D projection on steady frames and across the two-pass subtitle
// avoidance calls in xr_layers.c). Compares every input bit-exact with zero tolerance.
typedef struct {
    int zoneActive;
    int hasLayout;
    int effectivePos;
    int surroundManual;
    float widthDeg;
    float topElevDeg;
    float botElevDeg;
    float surroundAzOffsetDeg;
    int subtitleBelowActive;
    float subtitleSlotBotElevDeg;
    Vec3 anchorPos;
    XrPosef screenPose;
    float screenWidth;
    float screenHeight;
    float screenRadius;
    int screenCurved;
    float screenDistM;
    float screenFovDeg;
    float screenVFovDeg;
    float screenCenterElevDeg;
    float screenPitchDeg;
    int followsHead;
} OverlayDanmakuAvoidanceFullKey;

typedef struct {
    int effectivePos;
    int surroundManual;
    float widthDeg;
    float topElevDeg;
    float botElevDeg;
    float surroundAzOffsetDeg;
    Vec3 anchorPos;
    XrPosef screenPose;
    float screenWidth;
    float screenRadius;
    int screenCurved;
    float screenDistM;
    float screenFovDeg;
    int followsHead;
} OverlayDanmakuAvoidanceProjKey;

typedef struct {
    int valid;
    OverlayDanmakuAvoidanceFullKey fullKey;
    OverlayDanmakuAvoidance result;
    int projValid;
    OverlayDanmakuAvoidanceProjKey projKey;
    int projAnyOverlap;
    float projRelTop;
    float projRelBot;
    float projFootTopWorld;
    float projFootBotWorld;
    uint32_t projRecomputeCount;
    // 1 while the manual band is levelled at the head yaw: its footprint is then the union over
    // every head yaw from which the screen can be seen; 0, the gaze on the screen centre
    int bandFollowsHead;
} OverlayDanmakuAvoidanceCache;

void overlayDanmakuAvoidanceCacheInit(OverlayDanmakuAvoidanceCache* cache);
// Whether the manual band is levelled at the head yaw (the renderer's surroundHeadYawValid).
// The footprint never reads the yaw itself, only the range it can take.
void overlayDanmakuAvoidanceCacheSetBandFollowsHead(OverlayDanmakuAvoidanceCache* cache,
                                                    int follows);

// Returns 1 on exact full-input cache hit (copied cached result without recomputing), or 0 on
// miss (recomputed *out and updated *cache; reuses cached 3D projection footprint when only
// subtitle/FOV inputs changed while geometry is bit-exact unchanged).
int overlayComputeDanmakuAvoidanceInputsForScreenCached(
        OverlayDanmakuAvoidanceCache* cache,
        int zoneActive,
        const OverlayDanmakuZoneLayout* layout,
        int subtitleBelowActive,
        float subtitleSlotBotElevDeg,
        Vec3 anchorPos,
        XrPosef screenPose,
        float screenWidth,
        float screenHeight,
        float screenRadius,
        int screenCurved,
        float screenDistM,
        float screenFovDeg,
        float screenVFovDeg,
        float screenCenterElevDeg,
        float screenPitchDeg,
        OverlayDanmakuAvoidance* out);

int overlayCountLocalLayers(const OverlayLayerFlags* f);

// ============================================================================
// Pure-C G5a direct manipulation of danmaku zone (hover + grip/trigger/hand drag)
// ============================================================================

typedef struct {
    int active;
    int hover;
    int byTrigger;
    int byHand;
    int isSurroundDrag;
    int dragHand;
    int axis;               // DMZONE_AXIS_*
    int prePos;
    float preOverhangDeg;
    float preGapDeg;
    int preRows;
    float curOverhangDeg;
    float curGapDeg;
    int curRows;
    int preSurroundManual;
    float preSurroundAzOffsetDeg;
    float preSurroundElevDeg;
    float preSurroundRadiusM;
    float curSurroundAzOffsetDeg;
    float curSurroundElevDeg;
    float curSurroundRadiusM;
    // Unclamped band elevation accumulated 1:1 from the ray's elevation change; the band shows
    // it clamped to -70..+70 so pushing past a limit and coming back never slips.
    float surroundRawElevDeg;
    float surroundHandOriginRadiusM;
    XrPosef lastSurroundAimPose;
    int hasLastSurroundAim;
    int surroundZenithHold;    // ray within 10 deg of zenith/nadir: azimuth change ignored
    int hasSurroundHoverHaptic;
    int64_t lastSurroundHoverHapticNs;
    int hasLastSurroundDistDetent;
    float lastSurroundDistDetentM;
    float startAimElevDeg;
    float startGapDeg;
    Vec3 handOrigin;
    float handStartOverhangDeg;
    float handStartGapDeg;
    int64_t handHoldStartNs;
    int handHolding;
    int64_t trigDownNs;
    int trigCandidate;
    // Width detent dwell (300 ms) & discrete row-step edge latch
    int64_t detentHoldUntilNs;
    float detentHoldWidthDeg;
    int detentHoldDir;
    int hasLastDetent;
    float lastDetentWidthDeg;
    int limitHitAxis;
    int limitHitDir;
    int rowStickLatched;
    int prevGrip;
    int prevTrigger;
    int prevB;
    int prevHover;
} DanmakuZoneDragState;

typedef struct {
    int64_t nowNs;
    float dt;
    int eligible;              // 1 if localMedia, danmaku enabled, not modal/screen-adjust/palette-busy
    int triggerAdjustEnabled;  // user's "按住扳机调整屏幕" setting also allows trigger+stickX on zone
    int isHandTracking;
    int rayHitsOffPictureZone; // from overlayDanmakuZoneRayHit (excludes picture overlap!)
    int otherTargetHovered;    // 1 if any ray currently hovers another target (screen/bar/palette/subtitles)
    int gripDown;
    int triggerDown;
    int btnB;
    float rStickX;
    float rStickY;
    float aimElevDeg;          // operating controller ray elevation angle (deg)
    XrPosef aimPose;           // 1-Euro smoothed controller/hand aim ray (for SURROUND sphere drag)
    int aimPoseValid;
    Vec3 handPos;
    Vec3 headRight;
    Vec3 headUp;
    Vec3 headForward;
    Vec3 surroundAnchorPos;    // sphere centre for SURROUND drag
    float screenYawDeg;        // screen azimuth deg (atan2(-dx, -dz)) relative to surroundAnchorPos
    OverlayDanmakuZoneLayout layout;
    float curOverhangDeg;
    float curGapDeg;
    int curRows;
    int curSurroundManual;
    float curSurroundAzOffsetDeg;
    float curSurroundElevDeg;
    float curSurroundRadiusM;
} DanmakuZoneDragInput;

typedef struct {
    int hover;
    int hoverEntered;
    int hoverHaptic;           // 1 -> emit single rate-limited (600 ms) surround hover tick
    int active;
    int started;
    int saved;
    int undone;
    int axis;                  // DMZONE_AXIS_*
    float overhangDeg;
    float gapDeg;
    int rows;
    int surroundManual;
    float surroundAzOffsetDeg;
    float surroundElevDeg;
    float surroundRadiusM;
    int hasSurroundHitWorld;
    Vec3 surroundHitWorld;
    int hapticEvent;           // SCREEN_HAPTIC_NONE / HINT / DETENT / LIMIT
    int consumeB;              // 1 if B undid zone drag (must NOT pass B to palette/exit!)
    int claimRay;              // 1 while hovering or dragging off-picture zone
} DanmakuZoneDragOutput;

void danmakuZoneDragInit(DanmakuZoneDragState* st);
void danmakuZoneDragReset(DanmakuZoneDragState* st);

// Generic 1:1 ray hit-test against a quad, cylinder, or conical surface (u, v in [0..1]).
int overlaySurfaceRayHit(XrPosef aimPose, const OverlaySurfaceGeom* surf,
                         float* outU, float* outV, float* outT, Vec3* outHitWorld);

// Priority rule: screen, palette, control bar, and visible subtitles keep priority over SURROUND.
int overlaySurroundRayBlockedByHigherPriority(int hoverKind, int onTransportBar,
                                              int paletteBusy, int rayHitsSubtitle);

// Intersects pointer ray with the surround sphere centred on `sphereCenter` of radius `radius`,
// returning world azimuth (yawDeg, matching atan2(-dx, -dz)) and elevation (elevDeg).
int overlaySurroundRaySphereAngles(XrPosef aimPose, Vec3 sphereCenter, float radius,
                                   float* outYawDeg, float* outElevDeg, Vec3* outHitWorld);

// Ray hit-test against the danmaku zone surface (native pitched cylinder or segmented projection
// for great-circle SURROUND; cylinder/quad/segments for strips) with strict band bounds
// (v in [texMarginV, 1 - texMarginV]) and strict picture-overlap exclusion.
int overlayDanmakuZoneRayHit(XrPosef aimPose, const OverlaySurfaceGeom* surf,
                             const OverlayDanmakuZoneLayout* layout, int wasHovered,
                             float* outU, float* outV, Vec3* outHitWorld);

void overlayStepDanmakuZoneDrag(DanmakuZoneDragState* st,
                                const DanmakuZoneDragInput* in,
                                DanmakuZoneDragOutput* out);

// ============================================================================
// Pure-C production helpers for danmaku slot generations, anchor-based monotonic
// snapshot clock, and §6.5/16-layer real drop ladder (shared & host-tested).
// ============================================================================

typedef struct {
    uint32_t uploadedGen[DANMAKU_MAX_SLOTS];
} DanmakuSlotTable;

void danmakuSlotTableClear(DanmakuSlotTable* t);
void danmakuSlotTableMarkUploaded(DanmakuSlotTable* t, int slotIndex, uint32_t gen);
int danmakuSlotTableIsReady(const DanmakuSlotTable* t, int slotIndex, uint32_t gen);

typedef struct {
    int initialized;
    int paused;
    double anchorTimelineSec;
    int64_t anchorMonoNs;
    double currentSec;
} DanmakuClockTracker;

void danmakuClockReset(DanmakuClockTracker* c);
void danmakuClockSetAnchor(DanmakuClockTracker* c, int64_t timelineMs,
                           int64_t anchorMonoNs, int paused, int hardReset);
float danmakuClockSample(DanmakuClockTracker* c, int64_t nowMonoNs, float dtSec);

typedef struct {
    float x0;           // normalized [0..1] start X at spawnTimeSec (top-left of quad)
    float y0;           // normalized [0..1] top Y within active zone [0..1]
    float w;            // normalized width relative to zone width W
    float h;            // normalized height relative to zone height
    float velXPerSec;   // normalized zone-width units/sec (negative for scroll left)
    float u0, v0;       // atlas top-left UV [0..1] (half-texel inset)
    float du, dv;       // atlas UV span (half-texel inset)
    float r, g, b;      // text color [0..1] (baked in RGBA8 atlas; alpha in baseAlpha)
    float baseAlpha;    // 0..1 base opacity
    float spawnTimeSec; // item spawn time on native danmaku timeline
    float durationSec;  // item lifetime in real seconds (0 = infinite/preview)
    float fadeSec;      // linear fade-in/fade-out duration (0.15s for top/bottom, 0 for scroll)
    int mode;           // DANMAKU_MODE_SCROLL / TOP / BOTTOM
    int layerBand;      // DANMAKU_LAYER_FAR / MID / NEAR
    int trackIndex;     // lane index within mode (0-based; used to cull disappeared lanes on layout shrink)
    float fixedPhiDeg;  // item's disparity at spawn (frozen unless user drags Float/Layer)
    float animFromPhi;  // start disparity for 200 ms user-drag transition
    float animToPhi;    // target disparity for 200 ms user-drag transition
    int slotIndex;      // atlas slot index in [0, DANMAKU_MAX_SLOTS)
    uint32_t slotGen;   // expected generation; skipped until GPU upload of this gen lands
} DanmakuNativeItem;

// Per-instance GPU vertex buffer struct: the 13 floats the vertex shader reads (attributes at
// offsetof, stride sizeof), then which comment it is, which the shader does not read (the
// give-way fade keeps its state by it through the SURROUND remap's compaction)
typedef struct {
    float rect[4];      // x0, y0, w, h in [0..1] zone coords
    float uv[4];        // u0, v0, du, dv in [0..1] atlas coords
    float colorAlpha[4];// r, g, b, alpha
    float phiDeg;       // effective crossed disparity in degrees
    int32_t slot;       // its atlas slot in [0, DANMAKU_MAX_SLOTS)
    uint32_t gen;       // that slot's generation (>= 1); 0 when the comment is not tracked
} DanmakuGpuInstance;

typedef struct {
    int isClear;        // 1 -> atlas cleared (resets DanmakuSlotTable)
    int slotIndex;      // [0, DANMAKU_MAX_SLOTS) when !isClear
    uint32_t slotGen;   // >= 1 when !isClear
} DanmakuUploadSlotEvent;

typedef struct {
    int enabled;
    int paused;
    DanmakuClockTracker clockTracker;
    DanmakuSlotTable slotTable;
    int depthAnimActive;
    float depthAnimElapsedS;
    int itemCount;
    DanmakuNativeItem items[DANMAKU_MAX_ITEMS];
    OverlayDepthLayers currentDepth;
    // Layout the active snapshot's normalized rects were computed against (0 when unspecified)
    int hasLayoutMeta;
    int layoutEffectivePos;
    float layoutWidthDeg;
    float layoutHeightDeg;
    float layoutTexMarginDeg;
} DanmakuFramePipeline;

typedef struct {
    int hasSnapshot;
    int enabled;
    int paused;
    int64_t anchorTimelineMs;
    int64_t anchorMonoNs;
    int clockReset;
    int animateDepth;
    int itemCount;
    const DanmakuNativeItem* items;
    OverlayDepthLayers nextDepth;
    // Snapshot source layout metadata + current frame's resolved render layout for zero-squash remap
    int hasLayoutMeta;
    int layoutEffectivePos;
    float layoutWidthDeg;
    float layoutHeightDeg;
    float layoutTexMarginDeg;
    const OverlayDanmakuZoneLayout* renderLayout;
} DanmakuSnapshotInput;

// Remaps one item's normalized rect from its snapshot layout into `renderLayout` on the render
// thread when native changes effective row count / height / width before Kotlin's next tick arrives.
// Returns 1 to draw (with updated *ioX/*ioY/*ioW/*ioH keeping 1:1 glyph aspect), or 0 to drop
// items whose lane disappeared or whose effective position switched.
int overlayRemapDanmakuItemToLayout(const DanmakuNativeItem* it,
                                    int snapEffectivePos,
                                    float snapWidthDeg, float snapHeightDeg,
                                    float snapTexMarginDeg,
                                    const OverlayDanmakuZoneLayout* renderLayout,
                                    float* ioX, float* ioY, float* ioW, float* ioH);

// Maps SURROUND instances from content coordinates (x = world azimuth across the content window)
// into the band texture of `bf`: each item's centre lands on its exact world azimuth on its row
// (exact per-row inverse, not the midline), its band-angle width (true glyph size) is kept, items
// outside the texture are dropped, and with `clr` active (auto placement) items whose top enters
// the screen/stack clearance at this head yaw fade out. Returns the compacted instance count.
int overlaySurroundRemapInstances(const OverlaySurroundBandFrame* bf,
                                  const OverlaySurroundClearance* clr,
                                  DanmakuGpuInstance* inst, int count);

// The same remap with the clearance fade read from tables kept between frames. The fade needs,
// along each row top, the band's world elevation and azimuth (which depend only on the band's
// elevation and height, not on its yaw or the screen) and the clearance ceiling (which depends
// only on the clearance, in screen-relative azimuth). Each is tabulated lazily (a sample is
// computed the first time it is needed) and read by linear interpolation: rows every
// OVERLAY_SURROUND_ENV_ROW_STEP_DEG of band angle, the ceiling every
// OVERLAY_SURROUND_ENV_CEIL_STEP_DEG. So a head turn (a new band yaw) reuses everything; a new
// clearance (screen moved) reads the ceiling directly until it holds for a frame; a new band
// elevation or height, or more rows than OVERLAY_SURROUND_ENV_ROWS in one frame, takes the exact
// path. A NULL cache is overlaySurroundRemapInstances.
#define OVERLAY_SURROUND_ENV_ROWS 32
#define OVERLAY_SURROUND_ENV_ROW_STEP_DEG 1.0f
#define OVERLAY_SURROUND_ENV_ROW_SAMPLES 360
#define OVERLAY_SURROUND_ENV_CEIL_STEP_DEG 0.1f
#define OVERLAY_SURROUND_ENV_CEIL_SAMPLES 3601
#define OVERLAY_SURROUND_ENV_CLR_KEY_MAX (3 + 4 * OVERLAY_SURROUND_EDGE_SAMPLES)
typedef struct {
    int used;
    unsigned stamp;         // call the row was last used in
    uint32_t vTopBits;      // texture v of the row top
    uint32_t hBits;         // item height phiCenterDeg is for
    float phiTopDeg;
    float phiCenterDeg;
    float elevDeg[OVERLAY_SURROUND_ENV_ROW_SAMPLES];   // NaN until computed
    float azDevDeg[OVERLAY_SURROUND_ENV_ROW_SAMPLES];  // world azimuth minus band angle
} OverlaySurroundEnvRow;
typedef struct {
    int geomValid;
    float geomKey[2];       // band centre elevation and half height the rows are for
    int clrValid;
    int clrStable;          // the clearance was the same on the previous call
    int clrKeyCount;
    float clrKey[OVERLAY_SURROUND_ENV_CLR_KEY_MAX];
    unsigned stamp;
    int nextRow;
    int lastRow;
    long rowSamplesComputed;    // exact evaluations made (none while nothing changes)
    long ceilSamplesComputed;
    long exactCalls;            // calls that took the exact path
    float ceilDeg[OVERLAY_SURROUND_ENV_CEIL_SAMPLES];
    OverlaySurroundEnvRow rows[OVERLAY_SURROUND_ENV_ROWS];
} OverlaySurroundRemapCache;
int overlaySurroundRemapInstancesCached(const OverlaySurroundBandFrame* bf,
                                        const OverlaySurroundClearance* clr,
                                        OverlaySurroundRemapCache* cache,
                                        DanmakuGpuInstance* inst, int count);

// The band texture is laid out for a texture yaw that follows the band's level yaw in steps
// bounded by the worst-case world-azimuth error of the rigid residual rotation
// (overlaySurroundApplyLevelResidual). Near the horizon (|e| small) the rigid rotation preserves
// world azimuth so larger steps (up to 2 deg at e = 0) avoid redundant redraws on static content;
// at steeper elevations (e.g. default -28 deg to -70 deg) the non-rigid world-azimuth warp
// grows as sin^2(e) + off-midline row shear, so the step tightens below the 0.05 deg head-yaw
// deadband to keep every comment's world azimuth anchored within ~0.01 deg (well under 0.05 deg).
#define OVERLAY_SURROUND_TEX_YAW_STEP_MIN_DEG 0.0f
#define OVERLAY_SURROUND_TEX_YAW_STEP_MAX_DEG 2.0f
#define OVERLAY_SURROUND_TEX_YAW_POP_DEG 0.015f
float overlaySurroundTexYawStepDeg(float centerElevDeg);
float overlaySurroundStepTexYaw(float levelYawRad, float centerElevDeg, float prevTexYawRad,
                                int prevValid);
// Turns a surround surface computed at texYawRad onto the band levelled at levelYawRad.
void overlaySurroundApplyLevelResidual(OverlaySurfaceGeom* s, Vec3 anchorPos,
                                       float centerElevDeg, float texYawRad, float levelYawRad);

// Builds N watertight flat trapezoid vertices (4 verts x 6 floats: x,y,z, u*q,v*q,q) with sub-rect
// UV scale inside projSrcTex, matching DANMAKU_SURROUND_FALLBACK_{VERTEX,FRAGMENT}_SRC.
int overlayBuildSurroundProjVertices(const OverlaySurroundSegment* segs, int segCount,
                                     int drawTexW, int drawTexH, int projSrcW, int projSrcH,
                                     float* outVerts, int maxVertFloats);

// Pure-C content/layout fingerprint for redundant-render reuse (xr_danmaku.c).
typedef struct {
    const OverlayDanmakuZoneLayout* renderLayout;
    const DanmakuGpuInstance* gpuInst;
    uint64_t atlasRevision;
    float backingAlphaCurrent;
    float midPhiDeg;
    float farRelPhi;
    int visible;
    int showOutline;
    int outlineMode;
    int texW;
    int texH;
    int eyeCount;
    int dragging;
    float backingFeatherU;
    float backingFeatherV;
    float posFadeAlpha;
    float effOpacity;
} OverlayDanmakuContentHashIn;

uint64_t overlayDanmakuContentHash(const OverlayDanmakuContentHashIn* in);

// Pure-C projection swapchain cache reuse predicate (xr_danmaku.c).
typedef struct {
    int cacheValid;
    int allocW;
    int allocH;
    int cacheAllocW;
    int cacheAllocH;
    const OverlaySurfaceGeom* surface;
    const OverlaySurfaceGeom* cacheSurface;
    XrPosef eyePoses[2];
    XrFovf eyeFullFovs[2];
    XrPosef cacheEyePoses[2];
    XrFovf cacheEyeFullFovs[2];
    XrFovf cacheNarrowFovs[2];
    OverlayDanmakuProjView pv[2];
    int cachePvVis[2];
    int cachePvW[2];
    int cachePvH[2];
} OverlayDanmakuProjSwapCheck;

int overlayDanmakuProjSwapUnchanged(const OverlayDanmakuProjSwapCheck* chk);

void danmakuPipelineInit(DanmakuFramePipeline* pipe);
int danmakuPipelineStepFrame(DanmakuFramePipeline* pipe,
                             const DanmakuUploadSlotEvent* uploads, int uploadCount,
                             const DanmakuSnapshotInput* snapshot,
                             int64_t frameMonoNs, float dtSec,
                             DanmakuGpuInstance* outInst, int maxOut,
                             int* outAnyParallax);

// Danmaku gives way to subtitles (Bilibili's 防挡字幕). While a cue is showing, every frame, the
// comments whose drawn quads cross the subtitles' drawn rectangle, both seen from the head with
// a OVERLAY_GIVEWAY_MARGIN_DEG margin around the subtitles, fade to OVERLAY_GIVEWAY_ALPHA of their
// alpha over OVERLAY_GIVEWAY_FADE_S, and come back the same way once clear (or the cue is gone).
// A comment on its way to the subtitles starts fading where its motion as seen from the head
// (taken from the last frame) would bring it to them within the fade, so it is down before it
// gets there; one that is over them without having come (the cue starts under it, it appears
// there, it jumps there) is put down at once. The subtitles are never held back for it: the
// keep-out is where they were last drawn (between cues too, so a new cue's first frame where the
// last one was has the comments over it down), so only a cue drawn somewhere new (the first of
// all, one after a jump) can have a comment over it above OVERLAY_GIVEWAY_ALPHA, for that one
// frame. Comments keep moving; only their alpha changes. Every band, strip and mode, head-locked
// too: the danmaku and the subtitles are drawn in the same space.
#define OVERLAY_GIVEWAY_ALPHA 0.15f
#define OVERLAY_GIVEWAY_FADE_S 0.15f
#define OVERLAY_GIVEWAY_MARGIN_DEG 1.0f
// What a comment's lead may reach: a step in what it is seen against (the band texture
// re-stepping, a subtitle jump) is not taken for motion beyond this
#define OVERLAY_GIVEWAY_MAX_LEAD_DEG 12.0f
// The surface's own motion as seen from the head (it turning with the head) is carried on this
// many frames, at most this far up or down; the scroll along it is looked ahead the whole fade
#define OVERLAY_GIVEWAY_SURF_LEAD_FRAMES 2.0f
#define OVERLAY_GIVEWAY_SURF_LEAD_LAT_DEG 1.0f
// Sampled across and down the subtitles' drawn rectangle
#define OVERLAY_GIVEWAY_SUB_COLS 9
#define OVERLAY_GIVEWAY_SUB_ROWS 3

// Where on a surface the point (u, v) of its texture is drawn (u left to right, v top to bottom,
// both 0..1; a conical surface on the flat segments it is drawn as, past its edges on the end
// segment's plane): 0 when the surface is degenerate
int overlaySurfacePointAtUv(const OverlaySurfaceGeom* surf, float u, float v, Vec3* out);

// The subtitles as last drawn, kept for the next frame's danmaku pass, which runs before them
#define OVERLAY_GIVEWAY_SUB_SLOT 1     // under or over the picture: the text is at the top,
                                       // contentFrac of the panel
#define OVERLAY_GIVEWAY_SUB_PANEL 2    // inside the picture where the user put them: all of it
#define OVERLAY_GIVEWAY_SUB_CROPPED 3  // T8's inside fallback: cropped to the text drawn on it
typedef struct {
    int valid;
    int kind;
    float contentFrac;          // the text the surface was drawn for (CROPPED)
    OverlaySurfaceGeom surf;
    int prevValid;
    OverlaySurfaceGeom prev;    // the frame before, to carry their motion on by a frame
} OverlayGiveWaySubtitle;
void overlayGiveWaySubtitleReset(OverlayGiveWaySubtitle* s);
// No cue showing: where they were last drawn is kept, for the next cue's first frame, but not
// their motion
void overlayGiveWaySubtitleHold(OverlayGiveWaySubtitle* s);
void overlayGiveWaySubtitleRecord(OverlayGiveWaySubtitle* s, const OverlaySurfaceGeom* surf,
                                  int kind, float contentFrac);

// The subtitles' drawn rectangle as seen from the eye, in longitude / latitude about their own up
// (longitude 0 towards their centre): its samples, where they are and where their last motion
// takes them by the next frame, boxed between each two adjacent columns and grown by the margin
typedef struct {
    int valid;
    Vec3 eye;
    Vec3 fwd, right, up;            // fwd level in their up, unless seen straight along it
    float lon0, lon1, lat0, lat1;   // rad, margin included: all of it
    float colLon0[OVERLAY_GIVEWAY_SUB_COLS - 1], colLon1[OVERLAY_GIVEWAY_SUB_COLS - 1];
    float colLat0[OVERLAY_GIVEWAY_SUB_COLS - 1], colLat1[OVERLAY_GIVEWAY_SUB_COLS - 1];
} OverlayGiveWayKeepOut;
// For the cue showing now (contentFracNow: its text's part of the panel; a cropped surface drawn
// for other text is taken on its bottom at this text's height): 0 when nothing has been drawn
int overlayGiveWayKeepOutBuild(const OverlayGiveWaySubtitle* s, float contentFracNow, Vec3 eye,
                               float marginDeg, OverlayGiveWayKeepOut* out);
// A point's longitude / latitude in the keep-out's frame (0 when it is at the eye)
int overlayGiveWayLonLat(const OverlayGiveWayKeepOut* ko, Vec3 p, float* lon, float* lat);

// Per comment (atlas slot and its generation): the fade, and where it was last frame (on its
// texture, and as seen)
typedef struct {
    uint32_t stamp;                  // steps taken
    int faded;                       // comments under 1 after the last step
    uint32_t gen[DANMAKU_MAX_SLOTS];
    uint32_t lastStep[DANMAKU_MAX_SLOTS];
    uint32_t lastSeen[DANMAKU_MAX_SLOTS];   // the step its place was last taken in a keep-out
    float mult[DANMAKU_MAX_SLOTS];
    float lastUc[DANMAKU_MAX_SLOTS];        // its texture centre then
    float lastLon[DANMAKU_MAX_SLOTS];
    float lastLat[DANMAKU_MAX_SLOTS];
} OverlayDanmakuGiveWay;
void overlayDanmakuGiveWayReset(OverlayDanmakuGiveWay* g);
// One frame over the instances about to be drawn, in place (colorAlpha[3] scaled): ko NULL or
// not valid when no cue is showing. dmSurf is the danmaku surface they are drawn on,
// zoneWidthDeg / zoneHeightDeg its texture's angular size (for a quick reject and how finely a
// long comment is sampled), midPhiDeg the vertex shader's u_midPhiDeg (each eye's shift is taken
// either way). No allocation. Returns how many comments are under 1.
int overlayDanmakuGiveWayStep(OverlayDanmakuGiveWay* g, const OverlayGiveWayKeepOut* ko,
                              const OverlaySurfaceGeom* dmSurf, float zoneWidthDeg,
                              float zoneHeightDeg, float midPhiDeg, float dt,
                              DanmakuGpuInstance* inst, int count);
// Whether the subtitles drawn on surf (kind / contentFrac as recorded) lie within the keep-out
// the danmaku gave way to this frame (they are drawn either way: a jump is not waited for)
int overlayGiveWayKeepOutCovers(const OverlayGiveWayKeepOut* ko, const OverlaySurfaceGeom* surf,
                                int kind, float contentFrac);

// Real composition-layer categories used by xr_layers.c and its §6.5/R2 drop ladder.
typedef enum {
    OVERLAY_SLOT_OTHER = 0,
    OVERLAY_SLOT_TOAST = 1,
    OVERLAY_SLOT_GROUND_GLOW = 2,
    OVERLAY_SLOT_GROUND_GRID = 3,
    OVERLAY_SLOT_MODELS = 4,
    OVERLAY_SLOT_COG_HOVER = 5,
    OVERLAY_SLOT_COG_BUTTON = 6,
    OVERLAY_SLOT_COG_CLOCK = 7,
    OVERLAY_SLOT_DANMAKU_SHADOW = 8,
    OVERLAY_SLOT_DANMAKU = 9,
    OVERLAY_SLOT_SUBTITLE = 10,
    OVERLAY_SLOT_STICK_BADGE = 11,
    // The dim over a VR180/360 sphere while something is up over it: only a
    // softening, so it goes right after the toast when the frame is short
    OVERLAY_SLOT_IMMERSIVE_DIM = 12,
    // The controller models' layer with the ray and its dot drawn into it
    // (xr_pointer_geom.h): the pointer would go with it, so a short frame
    // never gives it up, as it never gave up the ray's own two quads, where
    // the models alone go early
    OVERLAY_SLOT_MODELS_POINTER = 13,
    // Informational stats overlay quad (top-left of screen): droppable under
    // tight layer limits ahead of essential UI (palette, session strip, video).
    OVERLAY_SLOT_STATS = 14,
    // Secondary virtual screen hover outline (Dreama Host multi-screen): droppable
    // before any secondary video screen if composition layer budget is saturated.
    OVERLAY_SLOT_EXTRA_OUTLINE = 15,
    // Secondary virtual screen video layers (pushed in gaze-proximity order so
    // trimming from the tail drops only screens farthest outside the viewer's FOV).
    OVERLAY_SLOT_EXTRA_SCREEN = 16
} OverlayLayerSlotKind;

// Evaluates the real production drop ladder against min(maxLayers, OVERLAY_HARD_MAX_LAYERS).
// Drop priority (R2): toast -> immersive dim -> contact glow -> ground grid -> models ->
// cogHover -> cogButton -> cogClock -> danmakuShadow -> danmaku -> subtitle -> stick badge.
// Never the models carrying the ray (OVERLAY_SLOT_MODELS_POINTER): with them would go the ray
// and the cursor, which as quads of their own (OVERLAY_SLOT_OTHER) are never dropped either,
// and the one layer costs less than those two.
int overlayApplyLayerBudget(const int* slotKinds, int count, int maxLayers, int* keepOut);

// Same as overlayApplyLayerBudget, with an optional per-layer drop priority array
// (lower priority value = kept longer; e.g. gaze rank 0 = hovered/active screen,
// 1 = nearest to gaze, ..., N-1 = farthest outside FOV). When slotPriority is non-NULL,
// OVERLAY_SLOT_EXTRA_SCREEN layers are trimmed strictly highest-priority-value (lowest gaze
// priority) first instead of from the tail, so callers can submit screens in back-to-front
// distance order while still trimming placed and auto screens by gaze priority.
int overlayApplyLayerBudgetWithPriority(const int* slotKinds, const int* slotPriority,
                                        int count, int maxLayers, int* keepOut);

// The probe of a frame xrEndFrame turned down with the compositor's sphere in
// goes up with the sphere's own layers alone, [sphereFrom, sphereTo) of the
// frame's list, so what it says is the sphere's doing: everything else is left
// out, and the dim over the sphere (OVERLAY_SLOT_IMMERSIVE_DIM) wherever it
// sits, so the probe never blames the sphere for the dim. keepOut[i] is 1 for
// each layer kept, 0 else; returns how many are kept.
int overlayKeepSphereAlone(const int* slotKinds, int count, int sphereFrom, int sphereTo,
                           int* keepOut);

// ============================================================================
// Pure-C flat-frame composition layer admission predicates and real assembly
// planner shared directly between xr_layers.c (production frame submission) and
// host unit tests (zero drift between runtime gating and layer-budget tests).
// ============================================================================

#define OVERLAY_FRAME_MAX_LAYERS 40

typedef enum {
    OVERLAY_LAYER_ROOM           = 0,
    OVERLAY_LAYER_DIMMER         = 1,
    OVERLAY_LAYER_GROUND_GRID    = 2,
    OVERLAY_LAYER_GROUND_GLOW    = 3,
    OVERLAY_LAYER_GLOW           = 4,
    OVERLAY_LAYER_VIDEO_L        = 5,
    OVERLAY_LAYER_VIDEO_R        = 6,
    OVERLAY_LAYER_DANMAKU_SHADOW = 7,
    OVERLAY_LAYER_DANMAKU_0      = 8,
    OVERLAY_LAYER_DANMAKU_1      = 9,
    OVERLAY_LAYER_SUBTITLE       = 10,
    OVERLAY_LAYER_STATS          = 11,
    OVERLAY_LAYER_TRANSPORT      = 12,
    OVERLAY_LAYER_HANDLE         = 13,
    OVERLAY_LAYER_BAR_BUTTON     = 14,
    OVERLAY_LAYER_COG_BUTTON     = 15,
    OVERLAY_LAYER_COG_PANEL      = 16,
    OVERLAY_LAYER_COG_CLOCK      = 17,
    OVERLAY_LAYER_COG_HOVER      = 18,
    OVERLAY_LAYER_HAND_HINT      = 19,
    OVERLAY_LAYER_HAND_HINT_MARK = 20,
    OVERLAY_LAYER_PALETTE        = 21,
    OVERLAY_LAYER_DOCK           = 22,
    OVERLAY_LAYER_MODELS         = 23,
    OVERLAY_LAYER_STICK_BADGE    = 24,
    OVERLAY_LAYER_POINTER_BEAM   = 25,
    OVERLAY_LAYER_POINTER_DOT    = 26,
    OVERLAY_LAYER_TOAST          = 27
} OverlayFlatLayerId;

// Shared session-kind and per-layer admission predicates called directly by xr_layers.c.
int overlaySessionIsLocalFile(int sessionKind);
int overlaySessionHasPalette(int sessionKind);
int overlaySessionHasLegacyBar(int sessionKind);
int overlayShowRoomLayer(int roomOn, int roomRendered, int roomViewsValid, int passthrough);
int overlayShowGroundRefLayer(int sessionKind, int roomOn, int groundRefVisible,
                              int groundArtReady, int groundSwapchainReady);
int overlayShowStatsLayer(int overlayHasContent, int overlayVisible, int overlaySwapchainReady);
int overlayShowHandleBar(int sessionKind, int barArea, int roomOn);
int overlayShowHandleCorner(int sessionKind, int barArea, int screenAdjustActive,
                            int hoverCorner, int cornerSidePositive);
int overlayShowModelLayer(int modelsShowing, int modelRendered, int passthrough);
int overlayShowStickBadgeLayer(int sessionKind, int visible, int artReady,
                               float alpha, int swapchainReady);

typedef struct {
    int sessionKind;            // SESSION_KIND_MOONLIGHT / LOCAL_FILE / DREAMA_HOST
    int splashUp;
    int everRendered;
    int shouldRender;
    int pictureHidden;
    int roomOn;
    int roomRendered;
    int roomViewsValid;
    int passthrough;
    int passthroughDim;
    int dimmerArtReady;
    int dimmerSwapchainReady;
    int groundRefVisible;
    int groundShowGrid;
    int groundShowLineAndGlow;
    int groundArtReady;
    int groundSwapchainReady;
    int glowOn;
    int glowRendered;
    int swapchainHasFrame;
    int videoEyes;              // 1 (mono) or 2 (stereo)
    int danmakuReady;
    int danmakuShadow;
    int danmakuEyes;            // 0..2
    int subtitleVisible;
    int subtitleReady;
    int overlayHasContent;
    int overlayVisible;
    int overlaySwapchainReady;
    int screenAdjustActive;
    int dmZoneDragActive;
    int transportWanted;
    int barArea;
    int transportHasContent;
    int transportSwapchainReady;
    int handleArtReady;
    int hoverCorner;
    int cornerSidePositive;
    int legacyBarOtherButtons;  // count of non-cog legacy bar buttons up (0..7)
    int legacyCogButton;        // 1 if cogButton is up
    int cogOpen;
    int cogClock;
    int cogHover;
    int handHintVisible;
    int handHintHover;
    int paletteVisible;
    int paletteArtReady;
    float paletteAlpha;
    int paletteSwapchainReady;
    int dockArtReady;
    int dockSwapchainReady;
    int modelsShowing;
    int modelRendered;
    int modelImagePointer;
    int stickBadgeVisible;
    int stickBadgeArtReady;
    float stickBadgeAlpha;
    int stickBadgeSwapchainReady;
    int pointerBeam;
    int pointerDot;
    int toastArtReady;
    int toastDrawnKind;         // TOAST_* (e.g. TOAST_SCREEN_READOUT or notice)
    int noticeShowing;
    int noticeMatch;
    float toastFadeLevel;
    int maxLayerCount;          // runtime cap passed to overlayApplyLayerBudget
} OverlayFlatFrameInput;

typedef struct {
    int rawCount;
    int keptCount;
    int modelsUp;
    int modelsCarryPointer;
    int rawSlotKind[OVERLAY_FRAME_MAX_LAYERS];
    int rawLayerId[OVERLAY_FRAME_MAX_LAYERS];
    int keep[OVERLAY_FRAME_MAX_LAYERS];
    uint32_t rawLayerMask;
    uint32_t keptLayerMask;
} OverlayFlatFrameResult;

// Assembles a flat frame in xr_layers.c's exact draw order using the shared
// production admission predicates (overlayShow*, paletteShow*, screenShow*,
// pointerInModels) and applies overlayApplyLayerBudget against in->maxLayerCount.
int overlayAssembleFlatFrame(const OverlayFlatFrameInput* in, OverlayFlatFrameResult* out);

// ============================================================================
// Pure-C G3 static subtitle stereoscopic depth tracker (decoupled from danmaku
// float % per §6.13: always content + 0.10 deg, 3-frame median + forward-only)
// and pinned-palette avoidance.
// ============================================================================

typedef struct {
    int initialized;
    uint32_t lastCueId;
    uint32_t lastDepthSeq;  // S3: only sample median when depth map sequence advances
    int sampleCount;        // 0..3 distinct depth-map samples collected at start of cue
    float samples[3];
    float latchedContentPhiDeg;
    float currentFarPhiDeg;
    float animFromPhiDeg;
    float animToPhiDeg;
    int animActive;
    int animAllowRetreat;
    float animElapsedS;
} SubtitleDepthTracker;

void subtitleDepthReset(SubtitleDepthTracker* t);
float subtitleDepthStep(SubtitleDepthTracker* t, uint32_t cueId,
                        int stereoActive, int stereoSourceFormat,
                        float measuredSubPhiDeg, uint32_t depthSeq,
                        int floatAuto, int floatAutoOffsetSteps, int floatFixedSteps,
                        float screenDistM, int userFloatChanged, float dtSec,
                        float* outFarPhiDeg, float* outPopOutM);

typedef struct {
    int avoiding;
    float currentLiftDeg;
    float animFromDeg;
    float animToDeg;
    int animActive;
    float animElapsedS;
    int floorInitialized;
    int floorClamped;
    float stableScreenBotElevDeg;
    float currentFloorLiftDeg;
    float floorAnimFromDeg;
    float floorAnimToDeg;
    int floorAnimActive;
    float floorAnimElapsedS;
} SubtitleAvoidanceState;

void subtitleAvoidanceReset(SubtitleAvoidanceState* s);
void overlayStepSubtitlePlacement(SubtitleAvoidanceState* avoid,
                                  float screenFovDeg, float screenVFovDeg,
                                  float screenCenterElevDeg,
                                  float userPosDeg, float boxHeightDeg,
                                  int occluderActive, float occluderTopElevDeg,
                                  float occluderBotElevDeg, int occluderHorizOverlap,
                                  float dtSec,
                                  float* outVTopFrac, float* outVBotFrac,
                                  float* outEffectivePosDeg);

// Pure-C canonical screen context for subtitles (fixes head-locked viewSpace vs localSpace
// mismatch and live head-height drift; computes exact vertical FOV and screen-plane pitch).
// The distance an overlay sizes against where no held one is to hand (placed distance under
// 0.25 m): from the head, not the origin, whose 3 m fallback near it sized everything for a
// far screen. A head-locked screen's pose is head-relative and a room's is the wall's, so
// both keep the origin's.
float overlayViewerDistM(XrPosef screenPose, int headLocked, int roomOn, Vec3 headPos);
void overlayComputeSubtitleScreenContext(XrPosef screenPose, int headLocked, int roomOn,
                                         Vec3 headPos, float screenWidth, float aspect,
                                         float screenRadius, int screenCurved,
                                         float placedDistM,
                                         float* outDistM, float* outCurFovDeg,
                                         float* outVFovDeg, float* outCenterElevDeg,
                                         float* outPitchDeg);

// Below-screen subtitle placement solver (default SUBTITLE_POS_BELOW):
// - Places panel centered under screen bottom edge (0.6 deg gap), screen plane depth, max width = screen width.
// - Falls back ABOVE screen (and above ABOVE danmaku strip if present) when below hits -50 deg world limit.
// - Under a manual band, see OVERLAY_SUBTITLE_UNDER_BAND_MIN_BOT for the order it takes.
// - Exports belowReserveDeg so BELOW danmaku strip and transport bar stack cleanly below subtitles.
typedef struct {
    int posMode;                // SUBTITLE_POS_BELOW or SUBTITLE_POS_INSIDE
    int active;                 // 1 when a subtitle track is enabled/active (reserves below slot)
    int visible;                // 1 when a cue is currently displayed
    float screenFovDeg;         // S: screen horizontal FOV (deg)
    float screenVFovDeg;        // V: exact screen vertical FOV (deg)
    float screenCenterElevDeg;  // canonical screen centre elevation (deg)
    float screenPitchDeg;       // screen plane pitch (deg, 0 = vertical, -elev = facing viewer)
    float screenDistM;          // D: placement distance (m)
    float contentHeightFrac;    // fraction of SUBTITLE_TEX_H occupied by visible lines/bitmap [0.12..1.0]
    float reserveHeightFrac;    // T1: stable track slot height frac (2-line sticky to 3-line); <= 0 uses contentHeightFrac
    float inPicturePosDeg;      // T8: fallback-inside bottom offset (deg; <= 0 defaults to 2.0 deg)
    int aboveDanmakuActive;     // 1 when danmaku is rendered in DANMAKU_POS_ABOVE
    float aboveDanmakuTopElevDeg; // top elevation of ABOVE danmaku strip (screen-relative deg)
    int belowDanmakuOccActive;  // 1 when a manual SURROUND band may overlap the below-screen subtitle slot
    float belowDanmakuOccTopRelDeg; // manual band screen-relative top elevation (deg)
    float belowDanmakuOccBotRelDeg; // manual band screen-relative bottom elevation (deg)
    int prevBelowDanmakuAvoid;  // previous frame's belowDanmakuAvoidState (0=normal, 1=under-band, 2=fallback)
} OverlaySubtitlePlacementConfig;

typedef struct {
    int placedBelow;            // 1 if below screen, 0 if fallback above or inside
    int fallbackAbove;          // 1 if BELOW had no room above -50 deg and fell back ABOVE (within +55 deg)
    int fallbackInside;         // 1 if BOTH below (-50 deg) and above (+55 deg) had no room -> in-picture bottom (T8),
                                // or a manual band took the slot and under it was too deep
    int aboveDanmakuAnchored;   // 1 if fallbackAbove is stacked above an active ABOVE danmaku strip
    int belowDanmakuAvoidState; // hysteresis latch for next frame (0=normal, 1=under-band, 2=fallback)
    float gapDeg;               // gap between screen (or ABOVE danmaku) and visible text
    float panelHeightDeg;       // full 1440x400 panel angular height at width == screen width
    float contentHeightFrac;    // fraction of SUBTITLE_TEX_H occupied by visible content [0.12..1.0]
    float contentHeightDeg;     // angular height of actual visible subtitle lines/bitmap
    float slotHeightFrac;       // T1: stable reserved slot fraction of SUBTITLE_TEX_H
    float slotHeightDeg;        // T1: stable reserved slot angular height (deg)
    float topElevDeg;           // top edge of 1440x400 panel (screen-relative deg)
    float botElevDeg;           // bottom edge of 1440x400 panel (screen-relative deg)
    float contentTopElevDeg;    // top of actual visible text (screen-relative deg)
    float contentBotElevDeg;    // bottom of actual visible text (screen-relative deg)
    float slotBotElevDeg;       // T1: stable bottom of reserved subtitle slot (screen-relative deg)
    float belowReserveDeg;      // T1: stable reserve below picBot for BELOW danmaku & transport bar stacking
} OverlaySubtitlePlacementLayout;

void overlayResolveSubtitleBelowPlacement(const OverlaySubtitlePlacementConfig* cfg,
                                          OverlaySubtitlePlacementLayout* out);

// The drawn below/above-screen subtitle glides when its solved place changes (a band or screen
// being dragged moves the slot under the band; S2): its distance from the screen edge it hangs
// off follows the solved one critically damped, settled to 1% in OVERLAY_SUBTITLE_SLOT_EASE_S,
// while the screen edge itself is followed exactly (a resized screen does not run into it). A
// change of side (below <-> above, or into the picture) is taken at once, since gliding across
// would sweep the text over the picture.
#define OVERLAY_SUBTITLE_SLOT_EASE_S 0.2f
typedef struct {
    int valid;
    int side;           // 1 below the screen, 2 above it
    float offsetDeg;    // drawn: below, picBot - contentTop; above, contentBot - picTop
    float velDegS;
} OverlaySubtitleSlotEase;
void overlaySubtitleSlotEaseReset(OverlaySubtitleSlotEase* ease);
// Moves ioLay (the solved layout) to where it is drawn this frame; returns 1 while still easing
int overlaySubtitleSlotEaseStep(OverlaySubtitleSlotEase* ease, float screenVFovDeg, float dt,
                                OverlaySubtitlePlacementLayout* ioLay);

// U3: Computes the OpenXR GL-origin subImage crop rect (offsetY, extentH) for the top-aligned
// visible content slice of the 1440x400 subtitle swapchain when T8 fallbackInside runs the
// real in-picture subtitle path (band bits, stereoscopic pop-out, avoidance, R9 size floor).
void overlayComputeSubtitleFallbackInsideRect(float contentHeightFrac,
                                              int* outOffsetY, int* outExtentH);

// The in-picture subtitle box for overlayStepSubtitlePlacement, as the picture is drawn
// (overlayPictureVFovDeg, curved too): its angular height (extentH texture rows on the picture's
// width) and the user's position over the picture's bottom, kept where it is on the screen
// through a distance push (scaled as the picture's drawn height against the same screen at
// SCREEN_DIST_DEFAULT_M). vFovDeg is the picture's drawn vertical angle at screenDistM.
void overlaySubtitleInsideBox(float curFovDeg, float vFovDeg, float aspect, float screenWidth,
                              float screenRadius, int screenCurved, float screenDistM,
                              int extentH, float userPosDeg, float* outBoxHDeg,
                              float* outEffPosDeg);

// Builds flat quad or coaxial curved cylinder surface for the below/above-screen subtitle panel
// strictly in screenPose's plane orientation (follows tilt/curve/distance), zero extra pop-out,
// width == screen width.
int overlayComputeSubtitlePlaneSurface(XrPosef screenPose, float screenWidth, float screenHeight,
                                       float screenRadius, int screenCurved, int cylinderSupported,
                                       int roomOn, float screenDistM,
                                       const OverlaySubtitlePlacementLayout* lay,
                                       OverlaySurfaceGeom* out);

#endif
