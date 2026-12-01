// Pure-C multi-screen VR layout, ray-hit picking, and visibility-priority
// ordering for Dreama Host virtual screens. No GL or OpenXR calls, so the host
// unit tests in player/app/src/test/cpp exercise the exact production code.
#ifndef XR_MULTISCREEN_H
#define XR_MULTISCREEN_H

#include "xr_math.h"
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

// Clamps an extra screen width or height into [0, XR_MAX_EXTRA_SCREEN_DIM] (<= 0 -> 0).
int xrMultiScreenClampDim(int dim);

typedef struct {
    int screenIndex; // Protocol screen index (>= 1)
    float aspect;    // Width / height (e.g. 16.0f / 9.0f)
} XrMultiScreenDesc;

typedef struct {
    int screenIndex; // Protocol screen index (0 = primary, >= 1 = secondary)
    int row;         // 0 = main arc, +1 = row above, -1 = row below, +2/-2 overflow
    float azDeg;     // Center horizontal azimuth in degrees (+ right, - left)
    float elDeg;     // Center vertical elevation in degrees (+ up, - down)
    float halfAzDeg; // Horizontal half-span on this row (degrees)
    float halfElDeg; // Vertical half-span (degrees)
    XrPosef pose;    // Center pose in primaryPose's space
    float width;     // Physical width in metres (height * aspect)
    float height;    // Physical height in metres (matches primaryHeight)
    float radius;    // Cylinder radius in metres when curved != 0, else 0
    int curved;      // 1 when cylinder layer should be used, 0 for flat quad
} XrMultiScreenPlacement;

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

// Tests a controller/hand aim ray against the primary screen (screenIndex 0)
// and all placed secondary screens, selecting the closest positive in-bounds
// hit (u in [0, 1], v in [0, 1]). Returns 1 if any screen was hit.
int xrMultiScreenPick(XrPosef aim, XrPosef primaryPose, float primaryWidth, float primaryHeight,
                      float primaryRadius, int primaryCurved,
                      const XrMultiScreenPlacement* extras, int extraCount,
                      int* outScreenIndex, float* outU, float* outV);

// Orders extra screen indices [0..count-1] by submission priority so any
// OpenXR composition-layer budget trimming only drops screens farthest outside
// the viewer's field of view: hoveredScreenIndex first, then smallest angular
// distance from headForward, then ascending screenIndex.
void xrMultiScreenSortPriority(Vec3 headPos, Vec3 headForward, int hoveredScreenIndex,
                               const XrMultiScreenPlacement* placements, int count,
                               int* outOrder);

#endif
