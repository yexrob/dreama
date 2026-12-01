// World-locked passthrough window ("透视键盘区") geometry, feathering,
// two-corner / drag placement, grip-move, corner-resize, and recentre
// re-anchoring maths. Pure C with no GL, OpenXR runtime, or Android calls
// so the host test suite exercises the exact code shipped to the headset.

#ifndef XR_PASSTHROUGH_WINDOW_H
#define XR_PASSTHROUGH_WINDOW_H

#include <stdint.h>
#include "xr_controller.h"
#include "xr_math.h"
#include "xr_shared.h"

// Default horizontal desk rectangle: 60 x 30 cm, 45 cm ahead of and 35 cm
// below the head at placement time, yaw aligned with head yaw, 1.5 cm feather.
// Extruded into a 3D volume: 3 cm below desk plane (PT_WIN_BOX_BOTTOM_EXTEND_M)
// to 30 cm above desk plane by default (PT_WIN_BOX_HEIGHT_M, clamped 0.15-1.0 m).
#define PT_WIN_DEFAULT_WIDTH_M      0.60f
#define PT_WIN_DEFAULT_DEPTH_M      0.30f
#define PT_WIN_DEFAULT_FWD_M        0.45f
#define PT_WIN_DEFAULT_DOWN_M       0.35f
#define PT_WIN_FEATHER_M            0.015f
#define PT_WIN_CORNER_RADIUS_M      0.040f

#define PT_WIN_MIN_WIDTH_M          0.14f
#define PT_WIN_MAX_WIDTH_M          1.80f
#define PT_WIN_MIN_DEPTH_M          0.10f
#define PT_WIN_MAX_DEPTH_M          1.20f

// Exit hysteresis for head-inside-box full-passthrough trigger: fade-in starts
// strictly when an eye enters the box (0 cm margin), and fade-out begins only
// once both eyes are at least 3 cm outside the box boundary.
#define PT_WIN_HEAD_EXIT_HYST_M     0.03f
#define PT_WIN_HEAD_FADE_S          0.15f
#define PT_WIN_MODEL_FADE_S         0.15f

// Thumbstick up/down box height adjust deadzone and rate while editing.
#define PT_WIN_HEIGHT_STICK_DEADZONE  0.20f
#define PT_WIN_HEIGHT_STICK_SPEED_MPS 0.45f

// Same 100 ms recentre hold xr_session.c uses for head aim when changeTime
// arrives as 0 or ahead of when the runtime actually moves LOCAL space.
#define PT_WIN_RECENTRE_HOLD_NS              100000000LL

// L2: STAGE-in-LOCAL change thresholds (1 mm and 0.1 deg) so sub-millimetre
// tracking jitter never bumps ptWinStateGen.
#define PT_WIN_STAGE_CHANGE_POS_M            0.001f
#define PT_WIN_STAGE_CHANGE_YAW_RAD          (0.1f * 0.017453292519943295f)

// M-a: In 3D cinema room mode with the cutout active and no new video frame
// (paused or low fps), trigger an extra room+cutout pass when the head moves
// more than ~1 cm or rotates more than ~0.5 deg since the last room render,
// capped at 30 Hz.
#define PT_WIN_ROOM_PARALLAX_POS_M           0.01f
#define PT_WIN_ROOM_PARALLAX_ANGLE_RAD       (0.5f * 0.017453292519943295f)
#define PT_WIN_ROOM_PARALLAX_MIN_INTERVAL_NS 33333333LL

// Minimum drag distance on the desk plane to treat press-drag-release as a
// single-stroke rectangle rather than the first corner of a two-click flow.
#define PT_WIN_DRAG_COMMIT_DIST_M   0.06f
// Hit radius around each corner handle during editing.
#define PT_WIN_CORNER_HIT_RADIUS_M  0.065f
// Maximum ray-plane distance accepted when aiming at the desk.
#define PT_WIN_MAX_RAY_DIST_M       5.0f
// Extra quad border outside nominal halfW/halfD so the 1.5 cm feather,
// glowing edit outline, and corner handles sit strictly inside the quad.
#define PT_WIN_QUAD_MARGIN_M        0.055f

// Corner indices in local XZ coordinates:
//   0: (-halfW, -halfD) far-left
//   1: (+halfW, -halfD) far-right
//   2: (+halfW, +halfD) near-right
//   3: (-halfW, +halfD) near-left
// Opposite corner of c is (c + 2) & 3.
#define PT_WIN_CORNER_COUNT         4

typedef enum {
    PT_EDIT_OFF = 0,
    PT_EDIT_READY = 1,
    PT_EDIT_PLACE_DRAG = 2,
    PT_EDIT_PLACE_CORNER2 = 3,
    PT_EDIT_RESIZE_CORNER = 4,
    PT_EDIT_GRAB_MOVE = 5
} PtWinEditMode;

// 3D rounded-rectangle passthrough box anchored on the desk plane in LOCAL or
// STAGE reference space: extends PT_WIN_BOX_BOTTOM_EXTEND_M (3 cm) below
// center.y and boxHeight (default 30 cm, clamped 0.15-1.0 m) above center.y.
typedef struct {
    int enabled;        // 1 = passthrough cutout active when alpha-blend available
    int hasRegion;      // 1 = valid geometry exists
    int frameKind;      // PT_WIN_FRAME_LOCAL or PT_WIN_FRAME_STAGE
    Vec3 center;        // center (cx, deskPlaneY, cz) in frameKind space
    float width;        // X span in rect-local coordinates (meters)
    float depth;        // Z span in rect-local coordinates (meters)
    float boxHeight;    // Y height above deskPlaneY (meters, default 0.30f, clamped 0.15..1.0)
    float yaw;          // rotation around +Y (radians, 0 = faces -Z, right = +X)
    float cornerRadius; // rounded corner radius (meters)
    float feather;      // edge feather width (meters, default 0.015f)
} PtWinRect;

// Pending LOCAL reference-space recentre tracker (used when STAGE space is
// unavailable) so the desk cutout re-anchors only after max(changeTime, holdTime)
// and never clears pending on a stale identity delta.
typedef struct {
    int pending;
    int64_t changeTime;
    int64_t holdTime;
    int64_t applyTime;
    int poseValid;
    XrPosef newSpaceInOld;
    int hasOldStage;
    XrPosef oldStageInLocal;
} PtWinRecentreClock;

// Post-commit button swallow latches so B, left Y, grip, and trigger held at
// edit commit/cancel never close the palette, toggle danmaku, arm exit, start
// screen adjust, or trigger play/pause until released (B3, L5).
typedef struct {
    int swallowB;
    int swallowY;
    int swallowGrip;
    int swallowTrigger;
} PtWinSwallowState;

// Interactive editing state for placement, grip-move, and corner-resize.
typedef struct {
    PtWinEditMode mode;
    int editHand;           // hand currently dragging/resizing/placing (-1 if none)
    int hoverCorner;        // 0..3 when hovering a corner in READY/RESIZE, else -1
    int activeCorner;       // 0..3 when in RESIZE_CORNER, else -1
    int hoverBody;          // 1 when ray hits inside/near body in READY
    float planeY;           // desk height captured at corner 1
    Vec3 cornerA;           // first corner in LOCAL space
    float refYaw;           // head yaw captured at placement start
    float maxDragDist;      // peak XZ drag distance during PLACE_DRAG
    PtWinRect startRect;    // exact snapshot before edit began (restored on cancel)
    PtWinRect baseRect;     // snapshot at start of current sub-drag (resize/grab/place)
    Vec3 grabStartHandPos;  // hand position when grip grab started
    float grabStartHandYaw; // hand yaw when grip grab started
    int hasBeamHit;         // 1 when edit cursor landed on desk plane
    Vec3 beamHit;           // where pointer beam should terminate during edit
    int heightAdjusting;    // 1 while thumbstick up/down is actively changing boxHeight
    int heightLimitHit;     // latch so limit haptic fires once when hitting min/max height
} PtWinEditState;

// Per-frame input snapshot passed to ptWinEditStep.
typedef struct {
    int headValid;
    XrPosef headPose;
    int aimValid;           // primary edit hand (right controller or active hand)
    XrPosef aimPose;
    int gripValid;          // 1 when OpenXR controller grip pose is valid in LOCAL space
    XrPosef gripPose;
    int isController;       // 1 for controller (applies controllerBottomOffset), 0 for bare hands
    int leftHand;           // 1 for left hand, 0 for right hand
    const ControllerMeshBounds* controllerBounds; // optional mesh bounds (NULL -> fallback constant)
    float stickY;           // active hand thumbstick Y (-1..+1) for box height adjust
    float dt;               // frame delta seconds for thumbstick height adjust
    int triggerDown;
    int triggerEdge;
    int gripDown;
    int gripEdge;
    int commitEdge;         // e.g. B button pressed
    int cancelEdge;
    int uiBlocked;          // 1 if ray is currently over the palette / panel UI
} PtWinEditInput;

// Outputs produced by one frame of ptWinEditStep.
typedef struct {
    int rectChanged;        // 1 if PtWinRect geometry changed this frame
    int committed;          // 1 if edit session finished & committed this frame
    int cancelled;          // 1 if edit session was cancelled without commit
    int hapticKind;         // 0 none, 1 tick, 2 confirm
} PtWinEditResult;

// --- Pure geometry & feathering ---

float ptWinWrapPi(float a);
float ptWinClampHeight(float h);
void ptWinInitDefault(PtWinRect* r);
void ptWinClampRect(PtWinRect* r);

// Computes desk surface Y when placing the window with a controller or hand:
// for controllers, subtracts the orientation-aware distance from grip (or aim
// fallback) origin down to the lowest vertex of the controller mesh (or
// CONTROLLER_BOTTOM_OFFSET_FALLBACK_M if mesh bounds are missing).
float ptWinDeskYFromPlacementPose(XrPosef aimPose, int gripValid, XrPosef gripPose,
                                  int isController, int leftHand,
                                  const ControllerMeshBounds* bounds);

// One-time v1 -> v2 migration for saved regions captured from raw aimPose.y:
// lowers r->center.y by PT_WIN_LEGACY_OFFSET_M once when *prefsVersion <
// PT_WIN_PREFS_VERSION and r->hasRegion is 1, then sets *prefsVersion to
// PT_WIN_PREFS_VERSION. Returns 1 iff migration was applied.
int ptWinMigrateLegacyPrefs(PtWinRect* r, int* prefsVersion);

// --- 3D extruded rounded-box volume, analytic ray/box feather, head-inside & hand fade ---

// Returns the world-space geometric midpoint center and half-extents (halfW,
// halfH, halfD) of the 3D box spanning [center.y - 0.03, center.y + boxHeight].
void ptWinBoxLocalCenterAndHalfExtents(const PtWinRect* r, Vec3* outMidCenter, Vec3* outHalfExt);
Vec3 ptWinWorldToBoxLocal(const PtWinRect* r, Vec3 worldPt);
Vec3 ptWinWorldDirToBoxLocal(const PtWinRect* r, Vec3 worldDir);

// Exact 3D Euclidean SDF to the extruded rounded-rectangle volume (< 0 inside).
float ptWinBoxPointSdf(const PtWinRect* r, Vec3 worldPt);
int ptWinBoxPointInside(const PtWinRect* r, Vec3 worldPt);

// Minimum Euclidean distance (>= 0) from ray (rayOriginWorld + t*rayDirWorld,
// t >= 0) to the 3D rounded box volume, using the same analytic slab + fast
// interior + 12-step golden-section search as PT_WINDOW_CUT_FRAGMENT_SRC.
float ptWinRayBoxDist(const PtWinRect* r, Vec3 rayOriginWorld, Vec3 rayDirWorld);

// Combined keep-alpha in [0, 1] for a ray with head-inside fade factor in [0, 1].
// When the ray origin (eye) is inside the box, boxKeep stays 1.0 so (1 - headFade)
// alone drives the smooth fade instead of popping to 0 on entry.
float ptWinRayBoxKeepAlpha(const PtWinRect* r, Vec3 rayOriginWorld, Vec3 rayDirWorld,
                           float headFade);

// Head-inside-box trigger with strict entry and exit hysteresis:
// - when wasInside == 0: returns 1 iff the eye (or either stereo eye of headPose)
//   is strictly inside the box (no outer margin).
// - when wasInside != 0: stays 1 until all tested eye positions are at least
//   exitHystM (3 cm) outside the box boundary.
int ptWinHeadInBox(const PtWinRect* r, Vec3 eyePos, int wasInside, float exitHystM);
int ptWinHeadPoseInBox(const PtWinRect* r, XrPosef headPose, float halfIpdM,
                       int wasInside, float exitHystM);

// Advances linear fade progress in [0, 1] toward targetOn (0 or 1) over
// durationS seconds and returns Hermite smoothstep(progress).
float ptWinStepFade(float* progress, int targetOn, float dtS, float durationS);

// Steps the head-inside-box fade state machine for one display frame:
// - hardReset != 0 (focus loss, splash, immersive, or unsupported alpha blend)
//   resets *wasInside and *progress immediately to 0.
// - cutoutOn == 0 (cutout turned off while head is inside) clears *wasInside
//   and lets ptWinStepFade smoothly ramp back to 0 over PT_WIN_HEAD_FADE_S.
// - cutoutOn != 0 triggers strictly inside the box with 3 cm exit hysteresis.
float ptWinStepHeadFade(int* wasInside, float* progress, int hardReset,
                        int cutoutOn, int headPoseValid,
                        const PtWinRect* r, XrPosef headPose,
                        float halfIpdM, float dtS);

// Returns 1 iff a virtual hand/controller model at modelPos should fade out:
// cutout enabled & hasRegion, NOT in edit mode, and modelPos inside the 3D box.
int ptWinModelShouldFade(const PtWinRect* r, int editActive, Vec3 modelPos);

// Extracts horizontal yaw around +Y from head orientation (0 = -Z forward).
float ptWinHeadYaw(XrQuaternionf headOri);

// Places a default 60x30 cm horizontal rect 45 cm in front of and 35 cm below
// headPose, with yaw aligned to the head's horizontal forward direction.
void ptWinDefaultFromHead(XrPosef headPose, PtWinRect* out);

// Coordinate transforms between LOCAL world space and rect-local XZ plane.
void ptWinWorldToLocalXZ(const PtWinRect* r, Vec3 worldPt, float* outLx, float* outLz);
Vec3 ptWinLocalXZToWorld(const PtWinRect* r, float lx, float lz);
Vec3 ptWinCornerWorld(const PtWinRect* r, int cornerIndex);

// Signed distance to rounded rectangle in rect-local XZ (< 0 inside, 0 on edge, > 0 outside).
float ptWinRoundedRectSdf(float lx, float lz, float halfW, float halfD, float radius);
float ptWinPointSdf(const PtWinRect* r, Vec3 worldPt);
int ptWinPointInside(const PtWinRect* r, Vec3 worldPt);

// Environment keep-alpha in [0, 1]: 0 inside window (sdf <= 0), Hermite
// smoothstep across [0, featherM], 1 outside (sdf >= featherM).
float ptWinFeatherKeepAlpha(float sdf, float featherM);

// Linear-light sRGB color multiplier corresponding to keepAlpha in [0, 1].
// Multiplying gamma-encoded (~2.2) room RGB by pow(k, 1/2.2) scales linear
// radiance by k while setting alpha to k, avoiding an sRGB dark fringe.
float ptWinFeatherSrgbColorFactor(float keepAlpha);

// --- Blend-mode safety gate (B2) ---

// Returns 1 iff this frame should request XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND.
// Full passthrough / dim environments (envPassthrough == 1) request ALPHA_BLEND
// once focused and past splash. In opaque environments (Room / Void), ALPHA_BLEND
// is requested ONLY when the cutout layer (room or dedicated backdrop) was
// actually submitted on this frame, so Void never leaks into full passthrough.
int ptWinShouldRequestAlphaBlend(int alphaBlendSupported,
                                 int focusedFrames,
                                 int splashUp,
                                 int envPassthrough,
                                 int ptWinWantsAlpha,
                                 int cutoutLayerSubmitted);

// --- STAGE <-> LOCAL conversion, preservation & pose predicates (B1 / M2 / L1 / L2) ---

void ptWinStageToLocal(const PtWinRect* stageRect, XrPosef stageInLocal, PtWinRect* outLocal);
void ptWinLocalToStage(const PtWinRect* localRect, XrPosef stageInLocal, PtWinRect* outStage);
// Updates canonical persisted storage from a live LOCAL rect while strictly
// preserving any previously saved STAGE region when STAGE is unavailable in
// this session (L1). Returns 1 if liveLocal is a session-only temporary LOCAL
// override (canonical STAGE kept intact, *outShouldPersist = 0), or 0 otherwise.
int ptWinSyncCanonicalAfterLocalChange(PtWinRect* canonical,
                                       const PtWinRect* liveLocal,
                                       int stageValid,
                                       XrPosef stageInLocal,
                                       int* outShouldPersist);
int ptWinRectPoseDiffers(const PtWinRect* a, const PtWinRect* b, float posEpsM, float yawEpsRad);
int ptWinPoseIsNearIdentity(XrPosef pose, float posEpsM, float angleEpsRad);

// --- Paused / low-fps cinema room parallax refresh gate (M-a) ---

// Returns 1 iff 3D room mode with an active cutout should run an extra room+cut
// pass because no new video frame rendered this display frame, at least 33.3 ms
// (30 Hz cap) have elapsed since lastRenderNs, and the head pose moved > 1 cm
// or rotated > 0.5 deg since lastHead.
int ptWinRoomNeedsParallaxRefresh(int roomRenderedThisFrame,
                                  int hasLastHead, XrPosef lastHead,
                                  int curHeadValid, XrPosef curHead,
                                  int64_t lastRenderNs, int64_t nowNs);

// --- Post-commit button swallow (B3 / L5) ---

void ptWinSwallowReset(PtWinSwallowState* sw);
void ptWinSwallowLatch(PtWinSwallowState* sw, int rawTrigger, int rawGrip, int rawB, int rawY);
int ptWinSwallowStep(PtWinSwallowState* sw,
                     int rawTrigger, int rawGrip, int rawB, int rawY,
                     int* outTrigger, int* outGrip, int* outB, int* outY);

// --- Ray intersection & two-corner / resize placement ---

int ptWinRayIntersectPlane(XrPosef rayPose, float planeY, Vec3* outHit, float* outT);
int ptWinDeskPointFromAim(XrPosef aimPose, float planeY, Vec3* outPt);

// Builds a horizontal rounded rect at cornerA.y from two opposite corners,
// aligned with refYaw and clamped to [PT_WIN_MIN_*, PT_WIN_MAX_*] while
// keeping cornerA anchored.
void ptWinFromTwoCorners(Vec3 cornerA, Vec3 cornerB, float refYaw, PtWinRect* out);

// Resizes base by dragging corner `draggedCorner` to `newCornerWorld` on
// base->center.y while keeping the opposite corner anchored.
void ptWinResizeFromCorner(const PtWinRect* base, int draggedCorner,
                           Vec3 newCornerWorld, PtWinRect* out);

int ptWinHitTestCorner(const PtWinRect* r, Vec3 deskPt);
int ptWinHitTestBody(const PtWinRect* r, Vec3 deskPt, float padM);

// --- Recentre re-anchoring ---

Vec3 ptWinReanchorPoint(Vec3 pOld, XrPosef newSpaceInOld);
float ptWinReanchorYaw(float yawOld, XrQuaternionf newSpaceOriInOld);
void ptWinReanchorOnRecentre(PtWinRect* r, XrPosef newSpaceInOld);
void ptWinEditReanchorOnRecentre(PtWinEditState* edit, XrPosef newSpaceInOld);

// Computes newLocalInOldLocal from two STAGE-in-LOCAL observations (fallback
// when OpenXR ReferenceSpaceChangePending reports poseValid == XR_FALSE).
XrPosef ptWinComposePoseDeltaFromStage(XrPosef oldStageInLocal, XrPosef newStageInLocal);

void ptWinRecentreReset(PtWinRecentreClock* clock);
void ptWinRecentreSchedule(PtWinRecentreClock* clock, int64_t changeTime, int64_t holdTime,
                           int poseValid, XrPosef newSpaceInOld,
                           int hasOldStage, XrPosef oldStageInLocal);
// Returns 1 when recentre delta was applied to rect (and edit if non-NULL).
int ptWinRecentreTick(PtWinRecentreClock* clock, int64_t displayTime,
                      int hasNewStage, XrPosef newStageInLocal,
                      PtWinRect* rect, PtWinEditState* edit);

// --- Interactive edit state machine ---

void ptWinEditInit(PtWinEditState* edit);
// Begins editing. If rect->hasRegion == 0 and headValid, seeds the default
// 60x30 cm rect at 45 cm forward / 35 cm below head so the user immediately
// sees a glowing region they can grab/resize OR replace via two corners.
void ptWinEditBegin(PtWinEditState* edit, PtWinRect* rect,
                    int headValid, XrPosef headPose);
void ptWinEditStop(PtWinEditState* edit, PtWinRect* rect, int commit);
void ptWinEditStep(PtWinEditState* edit, PtWinRect* rect,
                   const PtWinEditInput* in, PtWinEditResult* out);

#endif
