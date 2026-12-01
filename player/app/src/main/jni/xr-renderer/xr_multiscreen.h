// Pure-C multi-screen VR layout, per-screen placement overrides, ray-hit
// picking (with overlap and handles), back-to-front draw ordering, and
// visibility-priority ordering for Dreama Host virtual screens. No GL or
// OpenXR calls, so the host unit tests in player/app/src/test/cpp exercise
// the exact production code.
#ifndef XR_MULTISCREEN_H
#define XR_MULTISCREEN_H

#include <stdint.h>

#include "xr_layout.h"
#include "xr_math.h"
#include "xr_screen_ctrl.h"
#include "xr_swapchain_budget.h"

// Angular gap between adjacent screens on the same arc and between rows (deg).
#define XR_MULTI_SCREEN_GAP_DEG       2.0f
// Past about +/-100 deg on the current row, start a second row above, then below.
#define XR_MULTI_SCREEN_ROW_LIMIT_DEG 100.0f
// Hard azimuth ceiling so left and right wings never collide behind the viewer.
#define XR_MULTI_SCREEN_MAX_AZ_DEG    178.0f
// Hard elevation ceiling so overflow rows never collapse at zenith/nadir.
#define XR_MULTI_SCREEN_MAX_EL_DEG    82.0f
// Hard per-axis texture/swapchain pixel limit for extra virtual screens (M2).
#define XR_MAX_EXTRA_SCREEN_DIM       4096
// Capacity of persisted/in-session per-screen placement overrides (keyed by screenIndex 1..255).
#ifndef XR_MAX_STORED_EXTRA_PLACEMENTS
#define XR_MAX_STORED_EXTRA_PLACEMENTS 32
#endif

// Clamps an extra screen width or height into [0, XR_MAX_EXTRA_SCREEN_DIM] (<= 0 -> 0).
int xrMultiScreenClampDim(int dim);

typedef struct {
    int screenIndex; // Protocol screen index (>= 1)
    float aspect;    // Width / height (e.g. 16.0f / 9.0f)
} XrMultiScreenDesc;

// Per-screen world-locked placement override for a user-placed extra screen.
// Stored in the exact same reference frame (localSpace / viewSpace) as primary.
typedef struct {
    int screenIndex;         // Protocol screen index (>= 1)
    int placed;              // 0 = auto arc (follows primary), 1 = world-locked placed
    XrPosef pose;            // World pose in primaryPose's reference space
    float width;             // Physical width in metres (at panelCurve)
    float radius;            // Cylinder radius in metres when curved, else 0 / 4*d
    float panelCurve;        // Curvature [0..1] when width/radius were stored
    float nominalWidthM;     // Nominal flat width preserved across distance adjustments
    float placedDistM;       // Distance from origin in metres
    ScreenSetDist setDist;   // Stick/move-bar stamped viewer distance
    Vec3 faceRef;            // Reference head point the screen was last squared to
    int hasExplicitPitch;    // 1 if pose carries an explicit pitch (face-viewer aware)
} XrMultiScreenOverride;

// Keyed store of per-screen placement overrides. Preserves entries when screen
// count shrinks so growing the screen count back restores their placement.
typedef struct {
    int count;
    XrMultiScreenOverride items[XR_MAX_STORED_EXTRA_PLACEMENTS];
} XrMultiScreenPlacementStore;

typedef struct {
    int screenIndex; // Protocol screen index (0 = primary, >= 1 = secondary)
    int row;         // 0 = main arc, +1 = row above, -1 = row below, +2/-2 overflow
    float azDeg;     // Center horizontal azimuth relative to primary (+ right, - left)
    float elDeg;     // Center vertical elevation relative to primary (+ up, - down)
    float halfAzDeg; // Horizontal half-span on this row (degrees)
    float halfElDeg; // Vertical half-span (degrees)
    XrPosef pose;    // Center pose in primaryPose's space
    float width;     // Physical width in metres
    float height;    // Physical height in metres
    float radius;    // Cylinder radius in metres when curved != 0, else 0
    int curved;      // 1 when cylinder layer should be used, 0 for flat quad
    int placed;      // 1 if world-locked by user override, 0 if on auto arc
} XrMultiScreenPlacement;

typedef struct {
    int hit;         // 1 if any surface, handle, or halo was hit
    int screenIndex; // 0 = primary, >= 1 = extra screen
    int hoverKind;   // HOVER_SCREEN, HOVER_BAR, HOVER_CORNER, HOVER_HALO, HOVER_NONE
    int corner;      // 0..3 when hoverKind == HOVER_CORNER
    float u;         // Hit U coordinate on screenIndex
    float v;         // Hit V coordinate on screenIndex
    float dist;      // Positive ray hit distance in metres
} XrMultiScreenPickResult;

typedef struct {
    int isPrimary;       // 1 for primary (screenIndex 0), 0 for extra screen
    int placementIndex;  // Index into placements[] when !isPrimary, else -1
    int screenIndex;     // 0 for primary, >= 1 for extra screen
    float distM;         // Viewer distance from headPos to screen center (metres)
    int gazePriority;    // 0 = highest priority (hovered/active), increasing away from gaze
} XrMultiScreenDrawItem;

// Placement override store operations.
void xrMultiScreenStoreInit(XrMultiScreenPlacementStore* store);
const XrMultiScreenOverride* xrMultiScreenStoreFind(const XrMultiScreenPlacementStore* store,
                                                    int screenIndex);
XrMultiScreenOverride* xrMultiScreenStoreFindMut(XrMultiScreenPlacementStore* store,
                                                 int screenIndex);
XrMultiScreenOverride* xrMultiScreenStoreSetPlaced(XrMultiScreenPlacementStore* store,
                                                   int screenIndex,
                                                   const XrMultiScreenOverride* value);
int xrMultiScreenStoreIsPlaced(const XrMultiScreenPlacementStore* store, int screenIndex);
int xrMultiScreenStorePlacedCount(const XrMultiScreenPlacementStore* store);
void xrMultiScreenStoreClear(XrMultiScreenPlacementStore* store, int screenIndex);
void xrMultiScreenStoreClearAll(XrMultiScreenPlacementStore* store);

// Computes 3D poses for all extra virtual screens around the primary screen:
// - Exact same physical height as primaryHeight; width = height * aspect
// - Alternates right (+az) / left (-az) on the same arc of radius arcRadiusM
//   with a 2 deg gap, facing the arc center (viewer)
// - Past ~+/-100 deg outer edge, starts a second row above (+1), then below (-1),
//   on the exact same sphere radius arcRadiusM; if still more screens remain,
//   extends rows 0, +1, -1 outward up to +/-178 deg, then rows +2, -2
// - Follows primaryPose, primaryWidth, primaryHeight, arcRadiusM, and curvature
//   rigidly.
// Returns the number of placements written to outPlacements (<= maxOut).
int xrMultiScreenComputeLayout(XrPosef primaryPose, float primaryWidth, float primaryHeight,
                               float arcRadiusM, float primaryRadius, int primaryCurved,
                               const XrMultiScreenDesc* extras, int extraCount,
                               XrMultiScreenPlacement* outPlacements, int maxOut);

// Same as xrMultiScreenComputeLayout, honouring per-screen placed overrides in store:
// - Unplaced screens stay in canonical auto-arc slots fixed by screenIndex (gaps allowed)
//   and follow primaryPose, size, distance, and curvature.
// - Placed screens stay world-locked at their own pose and width, ignore primary moves,
//   adapt their curvature to primaryCurve / cylinderSupported, and report live azDeg/elDeg
//   relative to primaryPose from viewerPos.
int xrMultiScreenComputeLayoutWithOverrides(XrPosef primaryPose, float primaryWidth,
                                            float primaryHeight, float arcRadiusM,
                                            float primaryRadius, int primaryCurved,
                                            float primaryCurve, int cylinderSupported,
                                            Vec3 viewerPos,
                                            const XrMultiScreenDesc* extras, int extraCount,
                                            const XrMultiScreenPlacementStore* store,
                                            XrMultiScreenPlacement* outPlacements, int maxOut);

// Computes azimuth (+ right, - left) and elevation (+ up, - down) in degrees of
// screenPose's center relative to primaryPose's center as seen from viewerPos.
void xrMultiScreenRelativeAngles(XrPosef primaryPose, Vec3 viewerPos, XrPosef screenPose,
                                 float* outAzDeg, float* outElDeg);

// Quantises azimuth/elevation in degrees to protocol v1.2 SCREEN_ARRANGE i16 centi-degrees
// (degrees * 100, clamped to [-18000, +18000] and [-9000, +9000]).
void xrMultiScreenAnglesToCentiDeg(float azDeg, float elDeg,
                                   int16_t* outAzCenti, int16_t* outElCenti);

// Recentres every placed extra screen around the vertical axis through the origin
// by the exact same yaw rotation that recentres oldPrimaryPose onto straight ahead (-Z),
// keeping placed screens fixed relative to both the viewer and the primary screen
// (preserving distance, height, orientation facing the user, and tilt/roll).
void xrMultiScreenRecentrePlaced(XrMultiScreenPlacementStore* store, XrPosef oldPrimaryPose,
                                 int faceActive);

// Tests a controller/hand aim ray against the primary screen (screenIndex 0)
// and all placed secondary screens, selecting the closest positive in-bounds
// hit (u in [0, 1], v in [0, 1]). Returns 1 if any screen was hit.
int xrMultiScreenPick(XrPosef aim, XrPosef primaryPose, float primaryWidth, float primaryHeight,
                      float primaryRadius, int primaryCurved,
                      const XrMultiScreenPlacement* extras, int extraCount,
                      int* outScreenIndex, float* outU, float* outV);

// Generalised Dreama Host ray picker across primary (screenIndex 0) and all active
// extra screens (screenIndex >= 1), including each screen's move bar (when allowBar)
// and 4 resize corners (primaryCornerSide for primary, CORNER_FRAC * width for extras
// when allowExtraCorners). Selects the closest positive 3D hit across overlapping
// screens; falls back to nearest halo only when no surface or handle was hit.
int xrMultiScreenPickWithHandles(XrPosef aim, XrPosef primaryPose, float primaryWidth,
                                 float primaryHeight, float primaryRadius, int primaryCurved,
                                 float primaryCornerSide, int allowBar, int allowExtraCorners,
                                 const XrMultiScreenPlacement* extras, int extraCount,
                                 XrMultiScreenPickResult* out);

// Orders extra screen indices [0..count-1] by submission priority so any
// OpenXR composition-layer budget trimming only drops screens farthest outside
// the viewer's field of view: hoveredScreenIndex first, then smallest angular
// distance from headForward, then ascending screenIndex.
void xrMultiScreenSortPriority(Vec3 headPos, Vec3 headForward, int hoveredScreenIndex,
                               const XrMultiScreenPlacement* placements, int count,
                               int* outOrder);

// Builds a unified back-to-front draw list containing primary (isPrimary=1) and all
// active extra screens sorted farthest-first (so nearer screens draw over farther ones,
// with primary properly interleaved), while annotating each extra screen with its
// gaze-priority rank (0 = hovered/active screen, then smallest angle from headForward)
// for layer-budget trimming via overlayApplyLayerBudgetWithPriority().
// Returns total items written (1 + count, clamped to maxOut).
int xrMultiScreenOrderBackToFront(Vec3 headPos, Vec3 headForward,
                                  int hoveredScreenIndex, int activeScreenIndex,
                                  XrPosef primaryPose,
                                  const XrMultiScreenPlacement* placements, int count,
                                  XrMultiScreenDrawItem* outItems, int maxOut);

// Generates the subtle, thin premultiplied RGBA8 hover outline texture used by
// Dreama Host secondary screens (HOST_OUTLINE_TEX_W x HOST_OUTLINE_TEX_H).
void xrMultiScreenBuildHoverOutlineRGBA(unsigned char* outRgba, int width, int height);

// Generates the fallback Dreama Host move-bar pill (premultiplied RGBA8) placed
// inside the move-bar tile before Java uploads a labelled screen-name texture.
void xrMultiScreenBuildDefaultMoveBarRGBA(unsigned char* outRgba, int width, int height);

#endif
