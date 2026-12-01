// Screen manipulation, continuous curvature geometry, layer-budget predicates,
// and local-playback input decision state machine (ux-spec.md §6.4, §6.5, §6.12).
// Pure C with no GL, Android, or OpenXR runtime calls so host unit tests
// exercise every rule, boundary, glue function, and table cell deterministically.

#ifndef XR_SCREEN_CTRL_H
#define XR_SCREEN_CTRL_H

#include <stdint.h>
#include "xr_layout.h"

// ============================================================================
// Tunable interaction & geometry constants (待头显验证)
// Centralized here so headset tuning touches one place.
// ============================================================================

// PC streaming screen bounds — strictly identical to main (never widened by Part C
// local-playback distance push).
#define SCREEN_STREAM_MIN_WIDTH    0.25f
#define SCREEN_STREAM_MAX_WIDTH    16.0f
#define SCREEN_STREAM_FOV_MIN_DEG  30.0f
#define SCREEN_STREAM_FOV_MAX_DEG  90.0f
#define SCREEN_STREAM_DIST_MIN_M   2.0f
#define SCREEN_STREAM_DIST_MAX_M   8.0f

// Shared default screen physical width bounds (metres) match PC streaming / main (16 m).
// Local playback distance push (C2) uses SCREEN_LOCAL_MAX_WIDTH (120 m) to cover
// 110 deg flat width at 40 m (2 * 40 * tan(55 deg) = 114.25 m); the far 巨幕 placement
// (80 deg at 30 m) is 50.3 m wide flat. Every local screen is 12..110 deg wide at 0.5..40 m
// (the distance push holds those angles by resizing), flat or curved no wider than that
// 114.25 m, so the cap never binds and never stops a push.
#define SCREEN_MIN_WIDTH           SCREEN_STREAM_MIN_WIDTH
#define SCREEN_MAX_WIDTH           SCREEN_STREAM_MAX_WIDTH
#define SCREEN_LOCAL_MAX_WIDTH     120.0f

// Grab modes shared between applyGrab (xr_input.c) and glue guards
#define GRAB_NONE   0
#define GRAB_MOVE   1
#define GRAB_RESIZE 2
#define GRAB_SPHERE 3

// Screen size (horizontal angular width, degrees) and detents (§6.12).
// Size axis (stick X / size slider) keeps 30..90 deg; distance push (stick Y /
// distance slider, C2) keeps the physical width while the angular width stays within
// 12..110 deg, and past either end resizes the screen to hold it there, so the distance
// always reaches both 0.5 and 40 m whatever the screen's size.
#define SCREEN_FOV_MIN_DEG        30.0f
#define SCREEN_FOV_MAX_DEG        90.0f
#define SCREEN_DIST_FOV_MIN_DEG   12.0f
#define SCREEN_DIST_FOV_MAX_DEG   110.0f
#define SCREEN_FOV_DEFAULT_DEG    50.0f
#define SCREEN_FOV_DETENT_COUNT   4

// Screen viewing distance for local playback (metres, logarithmic scale) and detents
// (C2: 0.5..40 m; 40 m leaves room past the 30 m 巨幕 placement). Below ~1.2 m vergence changes enough with distance to be felt (3 deg at
// 1.2 m, 7 deg at 0.5 m), so pulling a small screen close reads as "near", not as "bigger".
// 1.2 m, the former floor, stays as a detent with the haptic tick: a felt comfort line.
// PC streaming keeps SCREEN_STREAM_DIST_MIN_M / MAX_M.
#define SCREEN_DIST_MIN_M         0.5f
#define SCREEN_DIST_COMFORT_M     1.2f
#define SCREEN_DIST_MAX_M         40.0f
#define SCREEN_DIST_DEFAULT_M     3.0f
#define SCREEN_DIST_DETENT_COUNT  4

// Curvature below this threshold renders as a flat quad (§6.12)
#define SCREEN_CURVE_EPS          0.005f

// Trigger click vs hold-hint / hand-pinch enter threshold (350 ms, 待头显验证)
#define SCREEN_CLICK_HOLD_NS      350000000LL

// Thumbstick deadzone & engagement thresholds (§6.4, 待头显验证)
#define SCREEN_STICK_DEADZONE     0.25f
#define SCREEN_STICK_ENGAGE       0.50f

// Full-deflection adjustment rates (F4: PICO-style screen adjust)
// Size: 24 deg/s (30..90 deg in 2.5 s);
// Distance: x1.7411011/s = 4^(1/2.5) (log scale: any 4x span, e.g. 2.0..8.0 m, in 2.5 s;
// local 0.5..40 m end to end in 7.9 s, 0.5..1.2 m in 1.6 s, 3..30 m in 4.2 s)
#define SCREEN_FOV_SPEED_DEG_S    24.0f
#define SCREEN_DIST_LOG_RATE      1.7411011f

// Inertia of the stick adjust (trigger or grip on the picture + stick). The rate eases in
// toward what the stick asks for with time constant SCREEN_ADJUST_RAMP_TAU_S (95% of full
// rate after 0.3 s; easing back down to a smaller deflection the same way). When the stick
// centres, or the trigger / grip lets go, the axis glides to a stop over SCREEN_ADJUST_GLIDE_S:
// velocity falls as (1 - t/T)^2, so it reaches zero with zero slope and never reverses (no
// overshoot); the glide covers a third of velocity x T. Every step is the closed-form integral
// over the frame's dt, so 72 / 90 / 120 Hz land in the same place. A limit ends that axis's
// motion on the frame it is reached (exactly at the limit). After a release only, the motion
// settles onto a detent (SCREEN_FOV_SNAP_DEG / SCREEN_DIST_SNAP_FRAC of it): a glide whose end
// would fall within that of a detent still ahead is re-timed to land on it (duration between
// SCREEN_ADJUST_RETARGET_MIN and _MAX of the glide it replaces, never under
// SCREEN_ADJUST_RETARGET_FLOOR_S), otherwise the screen, once at rest, eases onto the detent
// over SCREEN_ADJUST_SETTLE_S (smoothstep, from rest to rest). Only an axis the stick drove in
// this adjust settles. The adjust is saved when everything has come to rest.
#define SCREEN_ADJUST_RAMP_TAU_S       0.10f
#define SCREEN_ADJUST_GLIDE_S          0.35f
#define SCREEN_ADJUST_SETTLE_S         0.20f
#define SCREEN_ADJUST_RETARGET_MIN     0.5f
#define SCREEN_ADJUST_RETARGET_MAX     2.0f
#define SCREEN_ADJUST_RETARGET_FLOOR_S 0.10f
// Below these an axis counts as at rest (deg/s for size, ln(m)/s for distance)
#define SCREEN_ADJUST_REST_FOV_DEG_S   0.02f
#define SCREEN_ADJUST_REST_LOG_DIST_S  0.0005f

// The far 巨幕 placement (palette 屏幕 page): 80 deg wide at 30 m, centre raised 6.5 deg above
// the eye on the screen's current bearing, squared to the viewer (PICO's own player hangs a
// ~82 deg screen ~37 m out, ~10 deg up). Turning it off puts the screen back exactly.
#define SCREEN_GIANT_FOV_DEG           80.0f
#define SCREEN_GIANT_DIST_M            30.0f
#define SCREEN_GIANT_ELEV_DEG          6.5f

// Detent dwell hold time (F4: 0 ms on stick — haptic tick only, no sticky freeze;
// hand-tracking pinch retains 300 ms visual hold via SCREEN_HAND_DETENT_HOLD_NS)
#define SCREEN_DETENT_HOLD_NS     0LL
#define SCREEN_HAND_DETENT_HOLD_NS 300000000LL
#define SCREEN_FOV_SNAP_DEG       1.5f
#define SCREEN_DIST_SNAP_FRAC     0.04f

// Hand-tracking pinch-adjust parameters (§6.4, 待头显验证)
#define SCREEN_HAND_DRIFT_MAX_DEG   1.5f
#define SCREEN_HAND_DEADZONE_M      0.015f
#define SCREEN_HAND_DIST_STEP_M     0.015f
#define SCREEN_HAND_DIST_FACTOR     1.05f
#define SCREEN_HAND_FOV_DEG_PER_M   100.0f
// Pause stillness window along the locked axis that releases hand axis lock
// so the user can switch between distance and size within a single pinch
#define SCREEN_HAND_UNLOCK_PAUSE_NS 300000000LL
#define SCREEN_HAND_UNLOCK_STILL_M  0.010f

// Stick seek cadence & double-B exit window (§6.4, repeat cadence 待头显验证)
#define SCREEN_SEEK_STEP_SEC      10
#define SCREEN_SEEK_FAST_SEC      30
#define SCREEN_SEEK_FAST_HOLD_NS  1000000000LL
#define SCREEN_SEEK_REPEAT_NS     400000000LL
#define SCREEN_B_EXIT_WINDOW_NS   2000000000LL
// Left menu (≡) long-press threshold for toggling raise-to-show (§6.3, §6.4: 0.8 s)
#define SCREEN_MENU_LONG_PRESS_NS 800000000LL

// Palette row continuous stick repeat (§6.3, §6.5, 待头显验证): 400 ms delay -> 8 Hz (125 ms)
#define SCREEN_PALETTE_REPEAT_DELAY_NS    400000000LL
#define SCREEN_PALETTE_REPEAT_INTERVAL_NS 125000000LL

// Haptic feedback durations & amplitudes (§4.5, §6.12, 待头显验证)
#define SCREEN_HAPTIC_HINT_MS      5
#define SCREEN_HAPTIC_HINT_AMP     0.2f
#define SCREEN_HAPTIC_DETENT_MS    15
#define SCREEN_HAPTIC_DETENT_AMP   0.5f
#define SCREEN_HAPTIC_LIMIT_MS     10
#define SCREEN_HAPTIC_LIMIT_AMP    0.4f
#define SCREEN_HAPTIC_LIMIT_GAP_MS 60

// Screen-adjust readout placement in head space (§6.1, §6.12, 待头显验证)
// Exact spec §6.12: 24 deg x 2.8 deg, 960 x 112 px, 18 deg below gaze at 0.80 m
#define SCREEN_READOUT_DIST_M      0.80f
#define SCREEN_READOUT_FOV_W_DEG   24.0f
#define SCREEN_READOUT_FOV_H_DEG   2.8f
#define SCREEN_READOUT_DROP_DEG    18.0f
// The readout and the toast hang off the eyes nearer than any screen at the
// old 1.2 m floor, and are drawn over the picture. A screen pulled nearer than
// their 0.80 m (below ~0.94 m) brings them in to this fraction of its distance,
// so they stay in front of the picture rather than behind what they cover
// (待头显验证). Their angular size is kept. There is no comfort floor under
// that: a head leaning in to a screen nearer than ~0.29 m would put a 0.25 m
// floor behind the picture it is drawn over. Only the near plane holds it.
#define SCREEN_HEAD_UI_NEAR_FRAC   0.85f
#define SCREEN_HEAD_UI_MIN_M       0.05f

// G1: Controller-attached stick badge timing & geometry (local playback only)
#define STICK_BADGE_DELAY_NS         120000000LL // 120 ms hold before appearing
#define STICK_BADGE_FADE_IN_NS       100000000LL // 100 ms fade in
#define STICK_BADGE_FADE_OUT_NS      150000000LL // 150 ms fade out on release
#define STICK_BADGE_UP_M             0.06f       // 6 cm above aim pose origin (world up)
#define STICK_BADGE_FWD_M            0.16f       // 16 cm in front along aim direction
#define STICK_BADGE_DIAMETER_M       0.09f       // 9 cm diameter disc
#define STICK_BADGE_OCCLUDE_MARGIN_M 0.005f      // 5 mm cursor clearance margin
#define STICK_BADGE_OCCLUDE_HYST_M   0.020f      // 2 cm hysteresis against edge flicker (A7)

// Diagonal inches constant for 16:9 picture: cos(atan(9/16)) = 0.8716 (§6.12)
#define SCREEN_DIAG_WIDTH_RATIO    0.8716f
#define SCREEN_METRES_PER_INCH     0.0254f

// Proud offset for coaxial curved transport strip (1.2 cm in front of screen)
#define TRANSPORT_PROUD_M            0.012f
// C4 legibility floors (R9): transport bar stays >= 2.2 deg angular height and
// subtitle text stays >= 0.6x of the user's chosen angular size on far distance pushes.
#define TRANSPORT_MIN_ANGULAR_H_DEG  2.2f
#define TRANSPORT_MAX_DIST_SCALE     4.0f
#define SUBTITLE_MIN_ANGULAR_FRAC    0.6f
#define SUBTITLE_MAX_DIST_SCALE      4.0f

// Hardware ceiling & §6.5 simultaneous layer design budget
#define LAYER_BUDGET_HARDWARE_MAX  16
#define LAYER_BUDGET_DESIGN_MAX    13

// Ray target classification at input pass time (§6.4 Rule 1)
#define SCREEN_TARGET_NONE          0
#define SCREEN_TARGET_SCREEN        1
#define SCREEN_TARGET_CONTROL       2
#define SCREEN_TARGET_PALETTE_ROW   3
#define SCREEN_TARGET_PALETTE_OTHER 4
#define SCREEN_TARGET_CARD          5

// Overlay card kinds for B-button priority (§6.4 Rule 10)
#define SCREEN_CARD_NONE     0
#define SCREEN_CARD_ERROR    1
#define SCREEN_CARD_CAST     2
#define SCREEN_CARD_NEXT_EP  3

// B-button resolved actions
#define SCREEN_B_NONE          0
#define SCREEN_B_UNDO_ADJUST   1
#define SCREEN_B_CLOSE_CARD    2
#define SCREEN_B_CLOSE_PALETTE 3
#define SCREEN_B_EXIT_PROMPT   4
#define SCREEN_B_EXIT_CONFIRM  5

// Haptic event kinds emitted by screenInputStep
#define SCREEN_HAPTIC_NONE   0
#define SCREEN_HAPTIC_HINT   1
#define SCREEN_HAPTIC_DETENT 2
#define SCREEN_HAPTIC_LIMIT  3

// Internal hold states
#define SCREEN_HOLD_IDLE       0
#define SCREEN_HOLD_ON_SCREEN  1
#define SCREEN_HOLD_HINTED     2
#define SCREEN_HOLD_ADJUSTING  3
#define SCREEN_HOLD_CANCELLED  4
#define SCREEN_HOLD_CONTROL    5

#define SCREEN_GRIP_IDLE       0
#define SCREEN_GRIP_SPHERE     1
#define SCREEN_GRIP_ADJUSTING  2
#define SCREEN_GRIP_CANCELLED  3

#define SCREEN_STICK_INTENT_NONE        0
#define SCREEN_STICK_INTENT_SEEK        1
#define SCREEN_STICK_INTENT_PALETTE_ROW 2
#define SCREEN_STICK_INTENT_NOOP        3

// Coaxial curved strip layer geometry (transport bar in G1; reusable for
// curved subtitles/danmaku in G3/G4)
typedef struct {
    XrPosef axisPose;
    float radius;
    float centralAngle;
    float aspectRatio;
} CurvedStrip;

// Layer-budget scenario flags matching ux-spec.md §6.5.
// Per §6.5, the dimmer/room slot is always active (1 layer: passthrough dimmer
// OR 3D cinema room) in every playback state.
typedef struct {
    int inRoom;          // 1 = 3D room layer; 0 = passthrough/void dimmer layer (still 1 slot per §6.5)
    int stereo;          // 1 = 2 eyes, 0 = 1 mono eye
    int hasDanmaku;      // 2 layers (L/R parallax) when active (G4)
    int hasSubtitle;     // 1 shared layer when active (G3)
    int hasControlBar;   // 1 layer when visible and NOT adjusting screen
    int hasPalette;      // 1 layer when palette open (G2)
    int hasReadout;      // 1 layer while adjusting screen (shares toast slot, hides control bar)
    int hasToast;        // 1 layer when toast showing (shares readout slot)
    int hasCard;         // 1 layer when popup card showing
    int hasPointer;      // ray + dot = 2 layers
    int hasController;   // controller model = 1 layer (0 in hand tracking)
    int hasGlow;         // ambilight glow behind picture = 1 layer
} LayerBudgetScene;

// Per-frame inputs to the pure local-playback decision state machine
typedef struct {
    int64_t nowNs;
    float dt;
    int target;
    int paletteOpen;
    int paletteOnHand;      // 1 when unpinned hand-mounted palette is open (F1: B never hides hand palette)
    int cardKind;
    int triggerAdjustEnabled;
    int inRoom;
    int isHandTracking;
    int externalGrabActive; // 1 while bar-move (GRAB_MOVE) or corner-resize (GRAB_RESIZE) is active
    int triggerDown;
    int gripDown;
    float rStickX;
    float rStickY;
    int rStickClick;
    float lStickX;
    float lStickY;
    int btnA;
    int btnB;
    int btnY;
    int btnMenu;
    Vec3 aimDir;
    Vec3 handPos;
    Vec3 headRight;
    Vec3 headForward;
    float curFovDeg;
    float curDistM;
    // The nominal width the screen keeps (screenKeptNominalWidth), 0 for none: the width shown
    float curNominalWidthM;
} ScreenInputFrame;

// One axis of the stick adjust's inertia (see SCREEN_ADJUST_RAMP_TAU_S). Units are degrees of
// angular width for the size axis and ln(metres) for the distance axis.
#define SCREEN_AXIS_EASE   0 // following the stick at vel (at rest when vel is 0)
#define SCREEN_AXIS_GLIDE  1 // coming to a stop: covers travel over dur, velocity (1 - t/dur)^2
#define SCREEN_AXIS_SETTLE 2 // easing onto a detent from rest: smoothstep over dur
typedef struct {
    int mode;
    float vel;       // while easing, units per second
    float travel;    // a glide's or settle's whole displacement from where it began
    float dur;       // its length, seconds
    float t;         // seconds of it gone
    int landOn;      // it ends exactly on landValue (a detent)
    float landValue; // degrees for size, metres for distance
    int touched;     // the stick drove this axis during the adjust
    int settleTried; // after the release: whether coming to rest has looked for a detent yet
    int glideDir;    // which way the release glide went (0: at rest when let go); a settle
                     // never turns back against it, so nothing bounces back to a detent
} ScreenAxisMotion;

// Persistent state across frames for local-playback input decisions
typedef struct {
    int prevTrigger;
    int prevGrip;
    int prevA;
    int prevB;
    int prevY;
    int prevMenu;
    int64_t menuDownNs;
    int menuLongFired;
    int prevRStickClick;

    int trigState;
    int64_t trigDownNs;
    int trigStickLeftDz;
    int trigPrePushed;
    int trigHandMode;
    Vec3 trigStartDir;
    float trigMaxDriftDeg;

    int gripState;
    int gripPrePushed;

    int adjustActive;
    int adjustByGrip;
    int adjustByHand;
    int adjustAxis;
    float adjustFovDeg;
    float adjustDistM;
    float preAdjustFovDeg;
    float preAdjustDistM;
    // The nominal width the adjust keeps (screenKeptNominalWidth): the distance axis keeps it,
    // the size axis and the hand adjust set it from the angle they leave; and from before it, for B
    float adjustNominalW;
    float preAdjustNominalW;
    // Inertia of the stick adjust. adjustGliding: the trigger / grip has let go and the screen
    // is still gliding or settling; adjustActive is 0 by then and the save waits for it.
    ScreenAxisMotion sizeMotion;
    ScreenAxisMotion distMotion;
    int adjustGliding;
    // A palette press asked the glide to land (screenInputRequestGlideCommit): the next step
    // commits it, saved there, before anything else
    int glideCommitRequested;
    // A glide something else stopped where it was (screenInputStopGlideSaveNext): the next step
    // reports the save of the screen as it then reads (adjustSavedInPlace)
    int restSavePending;

    Vec3 handOrigin;
    float handAxisOriginFov;
    float handAxisOriginDist;
    Vec3 handStillAnchor;
    int64_t handStillSinceNs;

    int64_t detentHoldUntilNs;
    int detentHoldAxis;
    float detentHoldValue;
    int detentHoldDir;
    int hasLastDetent;
    int lastDetentAxis;
    float lastDetentValue;
    int hasLastSizeDetent;
    float lastSizeDetentValue;
    int hasLastDistDetent;
    float lastDistDetentValue;

    int limitHitAxis;
    int limitHitDir;
    int sizeLimitDir;
    int distLimitDir;
    int sizeAtLimitNow;
    int distAtLimitNow;

    int stickPostAdjustLock;
    int stickXIntent;
    int stickXDir;
    int64_t stickXStartNs;
    int64_t stickXNextRepeatNs;

    int lStickXLatched;
    int lStickYDir;
    int64_t lStickYNextNs;

    int64_t lastBExitPromptNs;
} ScreenInputState;

// Resolved per-frame actions and readout state
typedef struct {
    int playPause;
    int seekDeltaSec;
    int bAction;
    int yToggleDanmaku;
    int menuTogglePalette;
    int menuLongPress;
    int clickControl;
    int paletteRowStep;
    int paletteRowReset;
    int paletteTabStep;
    int palettePageStep;

    int adjustActive;
    // Released, still gliding / settling to where it will be saved: the screen is still placed
    // from fovDeg / distM (as while adjustActive), and adjustSaved follows when it comes to rest
    int adjustGliding;
    int adjustStarted;
    int adjustSaved;
    // Saved as the screen reads now (fovDeg / distM are the frame's own), not placed from them:
    // a glide a recentre stopped, which has already turned the screen round
    int adjustSavedInPlace;
    int adjustUndone;
    int adjustAxis;
    int sphereDragActive;
    int showHintToast;
    int hideControlBar;
    int paletteDimmed;
    int hapticEvent;

    float fovDeg;
    float distM;
    // The nominal width that goes with fovDeg / distM (the adjust's while it runs, comes to rest
    // or is saved; before it after an undo): what the caller keeps for the next
    float nominalWidthM;
    int diagonalInches;
    int sizePresetIdx;

    // G1: Controller-attached stick badge outputs (replaces old 350 ms showHintToast)
    int stickBadgeArmed;
    float stickBadgeStickX;
    float stickBadgeStickY;
    int stickBadgeLimits;
} ScreenInputResult;

// G1: Controller-attached stick badge fade & timing state (120 ms hold, 100 ms in, 150 ms out)
typedef struct {
    int armed;
    int64_t armStartNs;
    int fadeTarget;
    int fadeRunning;
    int64_t fadeStartNs;
    float fadeStartAlpha;
    float fadeAlpha;
    int lastLimitMask;
    int occludedShifted;
} ScreenStickBadgeState;

typedef struct {
    int visible;
    int armed;
    float alpha;
    float stickX;
    float stickY;
    int limitMask;
} ScreenStickBadgeOut;

// C3 / R3: Ground reference floor quad geometry & 1 cm movement cache
#define SCREEN_GROUND_HOLD_NS         600000000LL // 600 ms hold after stick adjust ends
#define SCREEN_GROUND_FADE_NS         250000000LL // 250 ms fade-out after hold
#define SCREEN_GROUND_FALLBACK_DROP_M 1.2f        // 1.2 m below head if floor height unknown
#define SCREEN_GROUND_GRID_CELL_M     1.0f        // 1 m floor grid cells
#define SCREEN_GROUND_GRID_FADE_M     14.0f       // grid lines fade out by 14 m
#define SCREEN_GROUND_GRID_SIZE_M     28.0f       // 28 m x 28 m floor grid quad (28 cells)
#define SCREEN_GROUND_CONTACT_EPS_M   0.01f       // update contact quad only when screen moves >= 1 cm
#define SCREEN_GROUND_CONTACT_LIFT_M  0.003f      // 3 mm above grid quad to prevent z-fighting
// Fraction of contact texture width spanned by the crisp under-screen bar (left/right margin for glow)
#define SCREEN_GROUND_LINE_SPAN_FRAC  0.76f

typedef struct {
    int active;
    int wasAdjusting;
    int64_t releaseNs;
} ScreenGroundRefState;

typedef struct {
    int visible;
    int showGrid;
    int showLineAndGlow;
    float alpha;
} ScreenGroundRefOut;

typedef struct {
    XrPosef gridPose;       // flat on floor in localSpace, snapped to 1 m world grid near viewer
    float gridSizeM;        // width == height == SCREEN_GROUND_GRID_SIZE_M
    XrPosef contactPose;    // flat on floor under screen bottom edge in localSpace
    float contactWidthM;    // along screen bottom edge (segmentLen / SCREEN_GROUND_LINE_SPAN_FRAC)
    float contactDepthM;    // perpendicular to screen bottom edge (glow band depth)
    float contactAlphaScale;// height attenuation [0.25..1.0]
    float floorY;
    Vec3 lineA;
    Vec3 lineB;
    float heightAboveFloor;
} ScreenGroundQuads;

typedef struct {
    int valid;
    Vec3 lastPosA;
    Vec3 lastPosB;
    float lastFloorY;
    float lastHeightAbove;
    ScreenGroundQuads cached;
} ScreenGroundCache;

// ---- Screen size, distance, inches & curvature math ----

extern const float SCREEN_FOV_DETENTS[SCREEN_FOV_DETENT_COUNT];
extern const float SCREEN_DIST_DETENTS[SCREEN_DIST_DETENT_COUNT];

float screenClampFov(float fovDeg);
float screenClampDistFov(float fovDeg);
float screenClampDist(float distM);
float screenStreamClampDist(float distM);
float screenStreamClampFov(float fovDeg);
float screenStreamClampWidth(float widthM);
// R1/R4: Clamps a local size operation target FOV strictly to [30..90] when starting inside [30..90],
// or prevents moving further outside [30..90] without jumping when starting from a distance-pushed FOV.
float screenClampLocalSizeTarget(float startFovDeg, float rawTargetFovDeg);
// R4: Computes target FOV for a 30..90 size slider; in local playback when startFovDeg is outside
// [30..90], moves relatively from startFovDeg with zero jump on touch.
float screenSizeSliderTargetFov(float startFovDeg, float startNorm, float curNorm, int localMedia);
float screenFlatWidth(float fovDeg, float distM);
float screenFovFromFlatWidth(float flatW, float distM);
// C4: Angular FOV that the screen's physical width would subtend at the default 3.0 m distance.
// Invariant across distance pushes (constant physical width) and equal to fovDeg at 3.0 m.
float screenPhysicalRefFovDeg(float fovDeg, float distM);
// R9: Physical growth multiplier (>= 1.0) so transport bar holds >= 2.2 deg angular height on far pushes.
float screenTransportScaleForDistance(float screenWidth, float distM);
// R9: Physical growth multiplier (>= 1.0) so subtitle text holds >= 0.6x chosen angular size on far pushes.
float screenSubtitlePhysicalScale(float curFovDeg, float distM);
// How far ahead of the eyes a head-locked readout or toast hangs (baseM) with
// the screen screenViewerDistM from them: baseM, or in front of a nearer screen
float screenHeadUiDistM(float baseM, float screenViewerDistM);
// The local screen's nominal flat width W: what the size controls set (the stick's X axis, the
// palette's size row, the 巨幕 preset, a size reset), and what a distance change keeps. The
// screen shows it at screenFovForNominalWidth, 2 atan(W / 2d) held to 12..110 deg, so a screen
// pushed out past 12 deg (or pulled in past 110) shows 12 (110) while it keeps W, and comes back
// to the angle it had when it is brought back: a distance round trip changes nothing.
//
// screenNominalWidthFor checks a W read back from a save, once, when a playback starts, against
// the screen as it was put back (screenNominalWidthForPlacement: the restored pose's width at
// the distance it was placed at), or against the size and distance stored with it for the
// palette's own copy (PaletteStore.readGlobal):
// the W is the screen's while it still accounts for them: at the 12 deg edge (within
// SCREEN_NOMINAL_EDGE_TOL_DEG: a save in place reads the angle off a head a little nearer or
// farther than the screen was set, 0.6 m at 14 m or 2 cm at 0.5 m) one no wider than what they
// make, at the 110 deg edge one no narrower, and in between one within SCREEN_NOMINAL_WIDTH_TOL
// of it. Anything else (no W kept, 0; or a save from before W was) is the width they make. The
// result lies in SCREEN_NOMINAL_MIN_W..SCREEN_NOMINAL_MAX_W.
// While playing nothing checks W against the head again: every path that changes the size sets
// W itself (screenKeptNominalWidth only fills in a missing one).
#define SCREEN_NOMINAL_EDGE_TOL_DEG 3.0f
#define SCREEN_NOMINAL_WIDTH_TOL    0.01f
#define SCREEN_NOMINAL_MIN_W        0.105104f // 12 deg at 0.5 m
#define SCREEN_NOMINAL_MAX_W        114.2518f // 110 deg at 40 m
float screenNominalWidthFor(float keptW, float fovDeg, float distM);
// The W the screen has: keptW where there is one (> 0, held to the range), else the width shown,
// fovDeg at distM. No check against what is shown, which the head moving changes.
float screenKeptNominalWidth(float keptW, float fovDeg, float distM);
// screenNominalWidthFor against a screen as it is placed (a restored pose: its width, radius
// and the distance it was put at), for the once-a-playback check of a stored W: the angle that
// screen makes at that distance is the one checked
float screenNominalWidthForPlacement(float keptW, float width, float placedDistM, float radius,
                                     int curved);
// The same after a move (the bar's or a drag's): the screen keeps its width and the distance is
// the head's from where it was let go, so a W the new angle no longer fits (a 巨幕 W pulled in to
// 110 deg and moved back out to 81 deg) is the width it now shows, and the stick's next push
// starts from the angle the screen shows rather than jumping to 110 deg
float screenNominalWidthAfterMove(float keptW, XrPosef screenPose, Vec3 head, float width,
                                  float radius, int curved);
// The angular width a screen of nominal width W shows at distM: clamped to 12..110 deg
float screenFovForNominalWidth(float nominalW, float distM);
// F4/C2: Applies a distance change to a screen of nominal width W. The distance is limited only by
// its own ends [0.5..40 m], the same for every screen; W is kept, and the angle shown is
// screenFovForNominalWidth (past 12 / 110 deg the shown width gives way to hold the angle, W does
// not). Returns 1 if the move was clamped at 0.5 or 40 m in the direction of movement.
int screenApplyDistanceNominal(float nominalW, float curDistM, float targetDistM,
                               float* outFovDeg, float* outDistM);
// screenApplyDistanceNominal for a screen whose nominal width is the one it shows (curFovDeg at
// curDistM)
int screenApplyDistanceKeepingPhysicalWidth(float curFovDeg, float curDistM,
                                            float targetDistM,
                                            float* outFovDeg, float* outDistM);
int screenDiagonalInches(float fovDeg, float distM);
int screenSizePresetIndex(float fovDeg);
float screenSizeNorm(float fovDeg);
float screenDistNorm(float distM);

// Distance from viewer reference point to screen centre (fallback SCREEN_DIST_DEFAULT_M)
float screenDistanceFrom(XrPosef screenPose, Vec3 refPos);
// T1: Canonical placed distance from the reference origin at eye height (0, 0, 0), ignoring head lean
float screenPlacedDistanceFromOrigin(XrPosef screenPose);

// Local playback's viewing distance as the overlays size against it (danmaku field of view,
// subtitle scale, the transport bar's growth). The origin is wrong for it once the head is
// off it: lying down, leaning, or after a drag held off the live head (±60% at 0.5 m with
// the head 0.3 m off). The head's own distance breathes with every sway, so it is held:
// it is taken afresh whenever the screen moves further than the band, carried along by the
// screen's own change of distance on smaller moves (a 1 mm nudge moves it 1 mm, not to the
// head's live distance), and otherwise follows only once the head has gone further than
// SCREEN_VIEW_DIST_BAND_FRAC of it (at least SCREEN_VIEW_DIST_BAND_MIN_M) from what is held,
// keeping that much play. Rooms, streaming and head-locked screens keep the origin's distance.
#define SCREEN_VIEW_DIST_BAND_FRAC  0.06f
#define SCREEN_VIEW_DIST_BAND_MIN_M 0.03f
#define SCREEN_VIEW_DIST_MIN_M      0.25f
typedef struct {
    float heldM;
    Vec3 screenPos;
    int valid;
} ScreenViewDist;
float screenViewDistStep(ScreenViewDist* s, XrPosef screenPose, Vec3 viewer);

// Where the screen was put, as a distance, for choices that must not follow the head's sway
// (the automatic danmaku band's near-screen fallback): the stick's own distance while the
// screen still sits exactly where the stick left it (so the 1.2 m detent reads 1.2 m whatever
// the head did since), else the placement's distance from the origin.
typedef struct {
    Vec3 screenPos;
    float distM;
    int valid;
} ScreenSetDist;
void screenSetDistStamp(ScreenSetDist* s, XrPosef screenPose, float distM);
float screenSetDistRead(const ScreenSetDist* s, XrPosef screenPose);

// Continuous curvature radius R = D / c (0 when flat, c <= SCREEN_CURVE_EPS)
float screenCurvatureRadius(float distM, float curve);
// Cylinder arc width that preserves horizontal angular width fovDeg from viewer
float screenCurvedArcWidth(float fovDeg, float distM, float curve);
// Exact inverse: horizontal angular width seen from viewer at distM
float screenFovFromPlacement(float width, float distM, float radius, int curved);
// Quantize continuous curvature [0..1] to 5% steps (0, 0.05, ..., 1.0)
float screenQuantizeCurve(float curve);

// PC streaming & standard 30..90 deg placement helper (max width 16 m, identical to main).
void screenPlacementForFov(float fovDeg, float distM, float curve, int cylinderSupported,
                           float* outWidth, float* outRadius);
// Local-playback placement helper allowing C2 distance-push angular width [12..110] deg
// and physical width up to SCREEN_LOCAL_MAX_WIDTH (120 m).
void screenPlacementForLocal(float fovDeg, float distM, float curve, int cylinderSupported,
                             float* outWidth, float* outRadius);

// Migrates a saved pose (potentially from the legacy R = D*(1+3*(1-c)) formula) to R = D / c
// while preserving the horizontal angular width the viewer originally saw.
void screenMigratePoseGeometry(XrPosef screenPose, Vec3 refPos,
                               float storedWidth, float storedRadius,
                               float curve, int cylinderSupported,
                               float* outWidth, float* outRadius);
void screenMigratePoseGeometryForMode(XrPosef screenPose, Vec3 refPos,
                                      float storedWidth, float storedRadius,
                                      float curve, int cylinderSupported, int localMedia,
                                      float* outWidth, float* outRadius);

// Placement state shared by xr_input.c updatePlacement and local palette set-dims
// so host unit tests directly verify that palette size/distance/curve updates
// preserve custom grabbed orientation & never trigger a false sliderMoved reseed.
typedef struct {
    int placementValid;
    int sliderSeen;
    float lastDistance;
    float lastQuadWidth;
    XrPosef screenPose;
    float screenWidth;
    float screenRadius;
    int poseNeedsCurveMigration;
    int poseDirty;
    int grabMode;
} ScreenPlacementState;

// Applies VR Quick Palette screen size/distance/curve changes while preserving
// current screen direction/orientation and WITHOUT touching lastDistance/lastQuadWidth
// (so the next frame's updatePlacement does not falsely reseed & snap back).
void screenApplyLocalDims(ScreenPlacementState* st, Vec3 headPos,
                          float fovDeg, float distM, float curve,
                          int cylinderSupported, int roomOn, float* outPanelCurve);

// Pure placement update matching xr_input.c updatePlacement. Returns 1 if reseeded.
int screenUpdatePlacement(ScreenPlacementState* st, Vec3 headPos,
                          float distance, float quadWidth, float curvature,
                          int cylinderSupported, int* outMigrated);
int screenUpdatePlacementForMode(ScreenPlacementState* st, Vec3 headPos,
                                 float distance, float quadWidth, float curvature,
                                 int cylinderSupported, int localMedia, int* outMigrated);

// Coaxial curved strip geometry for bottom-aligned overlays (transport bar)
float screenClampTransportYieldVFrac(float yieldVFrac);
int screenCurvedStrip(XrPosef screenPose, float screenWidth, float screenHeight,
                      float screenRadius, float marginFrac, float texAspect,
                      float proudM, CurvedStrip* out);
int screenCurvedStripYielded(XrPosef screenPose, float screenWidth, float screenHeight,
                             float screenRadius, float marginFrac, float texAspect,
                             float proudM, float yieldVFrac, CurvedStrip* out);
int screenCurvedStripScaled(XrPosef screenPose, float screenWidth, float screenHeight,
                            float screenRadius, float marginFrac, float texAspect,
                            float proudM, float yieldVFrac, float barScale, CurvedStrip* out);

// Chord sagitta offset so a flat overlay sits cleanly in front of curved edges
float screenCurvedChordZ(float radius, float halfAngle);

// Shared hit test matching TransportBar.java bounds (optional downward yield & R9 legibility scale)
int screenTransportBarHit(float u, float v, float videoAspect);
int screenTransportBarHitYielded(float u, float v, float videoAspect, float yieldVFrac);
int screenTransportBarHitScaled(float u, float v, float videoAspect, float yieldVFrac, float barScale);

// G2 / A1 / A2: Screen facing gate, angle extraction, canonical placement reference point,
// and single shared facing helper used by sphere drag, bar drag, restore, recentre & cog sliders.
int screenFaceViewerActive(int localMedia, int inRoom, int faceViewerPref);
Vec3 screenPlacementOrigin(void);
float screenPoseYaw(XrQuaternionf q);
float screenPosePitch(XrQuaternionf q);
float screenPoseRoll(XrQuaternionf q);
float screenAutoFacingYaw(Vec3 screenPos, Vec3 refPos, float fallbackYaw);
float screenAutoFacingPitch(Vec3 screenPos, Vec3 refPos);
XrQuaternionf screenComputeFacingOrientation(Vec3 screenPos, Vec3 refPos,
                                             float tiltOffsetRad, float rollRad,
                                             float fallbackYaw);
XrQuaternionf screenOrientFaceViewer(Vec3 screenPos, Vec3 headPos, float fallbackYaw);
XrQuaternionf screenOrientVertical(Vec3 screenPos, Vec3 headPos, float fallbackYaw);
// A1/A2: Applies facing rule on restore ONLY when faceActive != 0; setting OFF / PC streaming is a no-op.
void screenApplyFaceViewerPose(XrPosef* pose, Vec3 refPos, float tiltOffsetRad, int faceActive);
// R8: Restores saved screen orientation using an explicit hasExplicitPitch flag so deliberate
// savedPitch == 0 (cog Tilt cancelling auto-pitch) is never misclassified as legacy vertical data.
void screenRestorePoseOrientation(XrPosef* pose, Vec3 refPos, int faceActive,
                                  int hasExplicitPitch, float maxTiltRad,
                                  float* outTiltOffsetRad);
// Puts back a saved placement exactly as it was last seen: the saved orientation is kept (a
// drag squares the screen to the live head, so re-aiming it at the origin would swing it
// round on every launch). Only the cog Tilt offset is read back, against the point it was
// squared to (outFaceRef), saved with it. A placement saved without one (by main, with or
// without the explicit pitch flag) is restored exactly as main does: re-aimed at the origin
// (screenRestorePoseOrientation), the reference the origin. Nothing changes with faceActive 0.
void screenRestoreSavedPose(XrPosef* pose, int faceActive, int hasExplicitPitch,
                            int hasFaceRef, Vec3 savedFaceRef, float maxTiltRad,
                            float* outTiltOffsetRad, Vec3* outFaceRef);
// A1/A2: Applies live toggle of screenFaceViewer in local playback outside a room, preserving tilt offset & roll.
void screenToggleFaceViewerPose(XrPosef* pose, Vec3 refPos, float tiltOffsetRad, int enabled);
// A1/A2: Recentre keeps main's poseRecentred height & roll/tilt; when faceActive != 0 re-orients via shared helper.
XrPosef screenRecentrePose(XrPosef screen, int faceActive);
// The same, reading the cog Tilt offset against faceRef (the point the screen was last squared
// to, see screenFaceRefAfterDrag) rather than the origin; the recentred screen faces the origin.
XrPosef screenRecentrePoseFrom(XrPosef screen, int faceActive, Vec3 faceRef);
// A1: Cog Tilt & Height helpers honoring screenFaceViewerActive (Tilt = offset on top of autoPitch; Height re-tilts).
float screenCogReadTiltRad(XrPosef screenPose, Vec3 refPos, int faceActive, float maxTiltRad);
void screenCogApplyTiltRad(XrPosef* screenPose, Vec3 refPos, int faceActive,
                           float targetTiltRad, float* ioTiltOffsetRad);
void screenCogApplyHeightY(XrPosef* screenPose, Vec3 refPos, int faceActive,
                           float newY, float* ioTiltOffsetRad);

// Grip-on-screen sphere drag preserving distance from headPos, yaw at headPos and the grab's
// pitch and roll held. PC streaming's drag, exactly as on main (SCREEN_DRAG_HOLD).
XrPosef screenSphereDrag(XrPosef grabScreen, XrPosef grabAim, XrPosef curAim,
                         Vec3 headPos, float grabPitch, float grabRoll);

// Move-bar GRAB_MOVE step & finish (M1/T1): updates screenPose (gaze-carry or rigid-attach
// facing viewer) AND refreshes screenPlacedDistM from the canonical reference origin (0, 0, 0).
// PC streaming's bar drag, exactly as on main (SCREEN_DRAG_HOLD).
void screenGrabMoveStep(int grabByGaze, XrPosef grabScreen, XrPosef grabAim, XrPosef curAim,
                        Vec3 carry, float grabScale, Vec3 headPos,
                        float grabPitch, float grabRoll,
                        XrPosef* ioScreenPose, float* ioPlacedDistM);
// The finish also stamps where the screen was put (ioSetDist, may be NULL) as its distance from
// the head it was let go at: what the stick's readout starts from there, and so what the
// near-screen latch reads, rather than the origin's, off by as much as the head is off it.
void screenGrabMoveFinish(XrPosef screenPose, Vec3 head, float* ioPlacedDistM,
                          ScreenSetDist* ioSetDist);

// How a dragged screen is turned while it moves and once it is let go.
// Local playback outside a room squares the screen up to the live head with no
// roll, the same way a room hangs it on its wall: FACE (the "屏幕朝向我" setting,
// on by default) also pitches it so its normal points at the head, LEVEL (that
// setting off) keeps the pitch the grab started with, which is upright unless
// the cog Tilt set one. PC streaming keeps main's drag (HOLD). A room pins the
// screen to its wall and never drags it.
#define SCREEN_DRAG_HOLD  0
#define SCREEN_DRAG_LEVEL 1
#define SCREEN_DRAG_FACE  2
int screenDragOrientMode(int localMedia, int inRoom, int faceViewerPref);

// The pitch a FACE drag stops at, just inside +/- 90 deg so yaw stays defined
#define SCREEN_LEVEL_PITCH_MAX_RAD 1.52f
// How long whatever the screen was turned by when it was grabbed (a cog Tilt or
// Rotate, a head that moved since it was placed) takes to ease out, so the grab
// never snaps it square. Smoothstep, so it leaves and lands at rest (待头显验证).
#define SCREEN_LEVEL_EASE_NS 300000000LL
// The drag turns the screen as the turret turns (heading about world up, then elevation, so
// horizontal stays horizontal and wherever the aim goes and comes back the screen comes back
// with it), the reading of it (on this side of the pole or over it) nearer the turn so far.
// Near the poles, where the turret's heading swings round, the turn is instead carried by the
// aim's own step each frame (the least rotation taking last frame's ray to this one's), so it
// never moves faster than the aim there: carried alone with the aim within
// SCREEN_LEVEL_TURN_POLE_LO (sin 10 deg) of straight up or down, stepping as the turret steps
// past SCREEN_LEVEL_TURN_POLE_HI (sin 19.5 deg, so up to 70 deg elevation every drag is the
// turret's), blended in between (smoothstep, the turret's
// twist about the ray added in part). What carrying it near a pole leaves between the turn and
// the turret (a pass 6 deg beside the pole, about 30 deg about the ray) is drawn in by at most
// SCREEN_LEVEL_TURN_PULL of each step after; a drag that never goes near a pole is the turret's
// throughout. Before, carried everywhere and only drawn toward the turret by that 0.4, a grab
// off the screen centre twisted away as the aim swept sideways high up (a 90 deg round trip at
// 50 deg left the centre 214 mm off).
#define SCREEN_LEVEL_TURN_PULL    0.4f
#define SCREEN_LEVEL_TURN_POLE_LO 0.1736f
#define SCREEN_LEVEL_TURN_POLE_HI 0.3338f
// The heading the screen squares up with follows the head's bearing from it at no more than
// SCREEN_LEVEL_YAW_RATE (600 deg/s), and is held while the head is within
// SCREEN_LEVEL_YAW_HOLD_IN (sin 6 deg) of straight below or above it, until it is past
// SCREEN_LEVEL_YAW_HOLD_OUT (sin 9 deg): carried over the head the screen comes out the far side
// turned round, and turns round at that rate (8.3 deg a frame at 72 Hz, a half turn in 0.3 s)
// rather than in one frame, and a hand wobbling near the zenith never spins it (待头显验证).
#define SCREEN_LEVEL_YAW_RATE     10.471976f
#define SCREEN_LEVEL_YAW_HOLD_IN  0.1045f
#define SCREEN_LEVEL_YAW_HOLD_OUT 0.1564f

typedef struct {
    // A local drag, or the end of its ease after the hand let go, owns the
    // screen's orientation
    int active;
    int mode;
    // LEVEL keeps the pitch the grab started with
    float heldPitch;
    // The drag's turn so far and the aim's ray it was last carried to (screenLevelTurn)
    XrQuaternionf turn;
    Vec3 turnAim;
    int turnValid;
    // The heading the screen squares up with, whether it is held over or under the head, when
    // it was last stepped, and whether it is still turning toward the head's bearing
    float faceYaw;
    int yawHeld;
    int64_t yawNs;
    int yawPending;
    // What the screen was turned by off its target at the grab, in the
    // target's own frame, and when the ease out of it started
    int easing;
    int64_t startNs;
    XrQuaternionf dev;
    // Let go before the ease finished: it finishes toward the head where it
    // was at the release, so the screen settles and then stays put
    int released;
    Vec3 head;
    // The orientation the ease last wrote. Anything else turning the screen
    // in the meantime (recentre, the cog, a restore) ends the ease.
    XrQuaternionf lastOut;
    // No local drag carries the screen nearer the head than the stick can put
    // it, SCREEN_DIST_MIN_M. One picked up nearer than that (the head leant
    // in) starts with that distance as its floor, so the grab opens without a
    // jump, and the floor rises with the screen to SCREEN_DIST_MIN_M. offDir is
    // the way from the head the screen last sat clear of the floor.
    float floorM;
    int offDirValid;
    Vec3 offDir;
} ScreenLevel;

// The orientation a local drag squares the screen at pos up to
XrQuaternionf screenLevelTarget(Vec3 pos, Vec3 head, int mode, float heldPitch,
                                float fallbackYaw);
// The aim's turn since the grab as a turret: its change of heading about world
// up, then its change of elevation. The aim's twist about its own ray is left
// out, so rolling the wrist moves nothing. `over` reads the same aim as having
// gone on over (or under) the pole: heading turned round, elevation past 90 deg.
XrQuaternionf screenAimTurret(XrQuaternionf grabAim, XrQuaternionf curAim, int over);
// The turn a local drag gives the screen's offset this frame (see SCREEN_LEVEL_TURN_PULL).
// NULL state: the turret as it stands.
XrQuaternionf screenLevelTurn(ScreenLevel* s, XrQuaternionf grabAim, XrQuaternionf curAim);
// Starts a local drag of the screen at `screen`, the head at `head`
void screenLevelBegin(ScreenLevel* s, int mode, XrPosef screen, XrQuaternionf grabAim,
                      Vec3 head, int64_t nowNs);
// The orientation for a screen at pos this frame: the target with what is left
// of the grab's deviation on top
XrQuaternionf screenLevelOrient(ScreenLevel* s, Vec3 pos, Vec3 head, float fallbackYaw,
                                int64_t nowNs);
// The hand let go with the screen at `pose`, the head at `head`. Says whether
// the ease or the turn toward the head's bearing is still running and needs
// screenLevelSettle each frame (which says when it lands, to save that pose).
int screenLevelRelease(ScreenLevel* s, XrPosef pose, Vec3 head);
// Runs the rest of the ease after the release. Returns 1 on the frame it lands,
// when the pose is worth saving again.
int screenLevelSettle(ScreenLevel* s, XrPosef* ioPose, int64_t nowNs);
// Lands the ease at once, for a release nobody is watching (focus lost), or for
// anything that takes the screen over mid ease (hands locked, a room, recentre,
// a corner resize), which would otherwise keep that frame's roll and tilt
void screenLevelSnap(ScreenLevel* s, XrPosef* ioPose, Vec3 head);
// The pose an ease running on s would land on, leaving s as it is: what an undo
// snapshot should hold rather than one frame of the ease
XrPosef screenLevelLandedPose(const ScreenLevel* s, XrPosef pose, Vec3 head);
// Face viewer's reference point. A local drag squares the screen to the LIVE head, so once it
// has the screen in FACE mode the point the screen faces is that head, not the placement
// origin: cog Height, cog Tilt, the Tilt readout and the face toggle all work against it, so
// touching them after a drag turns nothing and the readout reads 0. A restore, recentre or
// reseed faces the origin again (the caller resets the reference to screenPlacementOrigin()).
Vec3 screenFaceRefAfterDrag(const ScreenLevel* level, Vec3 prevRef, Vec3 headNow);

// Holds a dragged screen's position *ioPos at least s->floorM from head. Inside
// the floor it keeps its offset across offDir and is pushed out along offDir,
// so it slides over the floor without a jump, and a hand that pulls it right
// through the head leaves it on the side it was on. Returns 1 when it moved
// the point.
int screenLevelHoldOffHead(ScreenLevel* s, Vec3* ioPos, Vec3 head);

// Local sphere drag: the screen orbits orbitCentre by the aim's turret turn at a
// constant distance, held off headNow (screenLevelHoldOffHead) and squared up to it
XrPosef screenSphereDragLevel(ScreenLevel* s, XrPosef grabScreen, XrPosef grabAim,
                              XrPosef curAim, Vec3 orbitCentre, Vec3 headNow, int64_t nowNs);
// A local drag whose aim dropped out this frame: the screen stays at pose's position (held
// off headNow) and keeps squaring up to headNow while the ease clock runs, so the frame the
// aim comes back continues the same ease instead of jumping by what it ran on meanwhile
XrPosef screenLevelHoldPose(ScreenLevel* s, XrPosef pose, Vec3 headNow, int64_t nowNs);
// Local bar drag: carried by the gaze hand, or riding on the aim by its turret
// turn, held off headNow (screenLevelHoldOffHead) and squared up to it
void screenGrabMoveStepLevel(ScreenLevel* s, int grabByGaze, XrPosef grabScreen,
                             XrPosef grabAim, XrPosef curAim, Vec3 carry, float grabScale,
                             Vec3 headNow, int64_t nowNs,
                             XrPosef* ioScreenPose, float* ioPlacedDistM);

// A7: Resolves which controller hand is holding trigger/grip on the picture so that
// the same controller's stick adjusts the screen and hosts the stick badge (-1 if none).
int screenResolveAdjustControllerHand(int prevHoldHand, int opHand,
                                      int adjustActive, int adjustByGrip, int adjustByHand,
                                      int gripState, int target,
                                      const int isController[2],
                                      const int triggerDown[2], const int triggerSwallowed[2],
                                      const int gripDown[2], int rayHand);

// G1: Stick badge 4-direction limit mask, fade/delay state machine, and controller-attached pose
// (ioShifted carries 2 cm hysteresis state across frames when non-NULL).
int screenComputeStickBadgeLimits(float fovDeg, float distM, int distLimitDir, int sizeLimitDir);
void screenStickBadgeReset(ScreenStickBadgeState* st);
void screenStickBadgeStep(ScreenStickBadgeState* st, int armed, float stickX, float stickY,
                          int limitMask, int64_t nowNs, int colorScaleSupported,
                          ScreenStickBadgeOut* out);
void screenComputeStickBadgePose(XrPosef aimPose, Vec3 headPos,
                                 Vec3 cursorWorld, int cursorValid, int isLeftHand,
                                 XrPosef* outPose, int* ioShifted);

// Screen-adjust rollback snapshot shared by B-undo and focus-loss releaseInput (M2)
typedef struct {
    int valid;
    XrPosef pose;
    float width;
    float radius;
    float placedDistM;
} ScreenAdjustSnapshot;

void screenAdjustSnapshotCapture(ScreenAdjustSnapshot* snap, XrPosef pose,
                                 float width, float radius, float placedDistM);
int screenAdjustSnapshotRestore(ScreenAdjustSnapshot* snap, XrPosef* outPose,
                                float* outWidth, float* outRadius, float* outPlacedDistM);

// ---- Shared xr_layers.c visibility predicates & §6.5 layer budget ----

int screenShowTransportLayer(int localMedia, int screenAdjustActive,
                             int transportVisible, int barArea, int hasContent);
int screenShowTransportLayerForSession(int sessionKind, int screenAdjustActive,
                                       int transportVisible, int barArea, int hasContent);
int screenShowBarArea(int localMedia, int screenAdjustActive,
                      int modalOrFading, int hoverInBarArea);
int screenShowReadoutLayer(int localMedia, int screenAdjustActive,
                           int toastArtReady, int toastDrawnKind);
int screenShowNoticeToastLayer(int localMedia, int screenAdjustActive,
                               int toastArtReady, int toastDrawnKind,
                               int noticeShowing, int noticeMatches);

#ifndef SRC_GAZE
#define SRC_GAZE 2
#endif

// Remote-desktop input routing helpers shared by xr_input.c and host unit tests:
// - Returns 1 iff the ray may drive remote-desktop pointer movement / mouse clicks.
//   When hasPalette == 0 (Moonlight), preserves main's exact behavior regardless of grabMode.
// - Returns the thumbstick hand index for mouse wheel scroll: -2 to suppress scroll,
//   0/1 (HAND_LEFT/HAND_RIGHT) to read only the operating hand while the palette is open,
//   or -1 to read either hand (Moonlight default).
int screenRemoteDesktopMouseAllowed(int hasPalette, int hoverKind, int hand, int rayHidden,
                                    int paletteBusy, int adjustActive, int grabMode);
int screenRemoteDesktopScrollHand(int hasPalette, int paletteOpen, int paletteOpHand,
                                  int hoverKind, int paletteBusy, int adjustActive);

int screenLayerBudgetCount(const LayerBudgetScene* scene);
int screenLayerBudgetOk(int count, int maxLimit);

// ---- Shared xr_input.c glue helpers (tested directly on host) ----

int screenClassifyLocalTarget(int modalOpen, int hoverKind, int transportVisible,
                              float hitU, float hitV, float videoAspect);
int screenClassifyLocalTargetWithPalette(int modalOpen, int hoverKind, int paletteRowAdjustable,
                                         int transportVisible, float hitU, float hitV,
                                         float videoAspect);
int screenClassifyLocalTargetWithPaletteYielded(int modalOpen, int hoverKind,
                                                int paletteRowAdjustable,
                                                int transportVisible, float hitU, float hitV,
                                                float videoAspect, float yieldVFrac);
int screenClassifyLocalTargetWithPaletteScaled(int modalOpen, int hoverKind,
                                               int paletteRowAdjustable,
                                               int transportVisible, float hitU, float hitV,
                                               float videoAspect, float yieldVFrac, float barScale);
int screenShouldSuppressLeft(const ScreenInputState* st, int externalGrabActive);
int screenAllowExternalGrab(int grabMode, const ScreenInputState* st);
int screenIsExternalGrabBusy(int grabMode);

// C3 / R3: Ground reference visibility/timing state machine & lightweight floor quad helpers
void screenGroundRefReset(ScreenGroundRefState* st);
void screenGroundRefStep(ScreenGroundRefState* st, int localMedia, int inRoom,
                         int passthrough, int adjusting, int64_t nowNs,
                         ScreenGroundRefOut* out);
float screenComputeGroundFloorY(int hasStageFloor, float stageFloorY, float headY);
void screenComputeGroundLine(XrPosef screenPose, float screenWidth, float screenHeight,
                             float screenRadius, int screenCurved, float floorY,
                             Vec3* outA, Vec3* outB, float* outHeightAboveFloor);
// R3: Computes flat floor grid quad + under-screen line/glow quad in localSpace (even when
// headLocked != 0, transforming screenPose through headWorldPose so the floor stays world-fixed).
// Returns 1 if contact geometry updated (first call or screen moved >= 1 cm), 0 if cached reused.
int screenComputeGroundQuads(ScreenGroundCache* cache,
                             XrPosef screenPose, int headLocked, XrPosef headWorldPose,
                             float screenWidth, float screenHeight,
                             float screenRadius, int screenCurved,
                             Vec3 viewerWorldPos, float floorY,
                             ScreenGroundQuads* out);

// ---- Pure local-playback input state machine ----

void screenInputInit(ScreenInputState* st);
void screenInputReset(ScreenInputState* st);
// Synchronizes prevTrigger / prevGrip / prevB / prevY and cancels active hold
// states to match current raw buttons while another modal mode (such as
// passthrough-window editing) owns the controller, so returning to normal
// playback never fires spurious rising edges or release actions (B3, L5).
void screenCtrlSyncButtons(ScreenInputState* st, int triggerDown, int gripDown,
                           int btnB, int btnY);
void screenInputStep(ScreenInputState* st, const ScreenInputFrame* in,
                     ScreenInputResult* out);
// The stick adjust is placing the screen: held (adjustActive) or let go and still gliding.
int screenInputAdjustHoldsScreen(const ScreenInputState* st);
// Something else has just set the screen's size, distance or place (the palette's numbers, the
// 巨幕 preset): a glide still running stops where it is, without the save it would have made on
// landing. Returns 1 if one was running.
int screenInputStopGlide(ScreenInputState* st);
// A recentre turning the screen round: a glide still running stops where it is, and the next
// step saves the screen as it reads then (adjustSavedInPlace; it is not placed again from the
// adjust's old bearing). Returns 1 if one was running.
int screenInputStopGlideSaveNext(ScreenInputState* st);
// Focus going: a glide still running lands where it is now, and *fovDeg / *distM are what to
// save (B can no longer undo it). Returns 1 if one was running, 0 (and nothing written) if not.
int screenInputLandGlide(ScreenInputState* st, float* fovDeg, float* distM);
// The nominal width the adjust holds (with screenInputLandGlide's fov / dist, what to save)
float screenInputNominalWidth(const ScreenInputState* st);
// A palette press or step while the glide runs (paletteGlueOutIsEdit): the next step lands it
// where it is and saves it there first (adjustSaved, on the press's own frame), so the press
// edits the screen where it came to rest. Returns 1 if one was running.
int screenInputRequestGlideCommit(ScreenInputState* st);

// The far 巨幕 placement: distM out on the bearing the screen is on now as seen from head
// (its own facing when it is straight above or below), raised elevDeg above the eye and turned
// to the head. With faceActive it is squared to the head (the cog Tilt offset read against
// faceRef, and the roll, kept); otherwise it keeps its own pitch and roll.
XrPosef screenGiantPose(XrPosef current, Vec3 head, Vec3 faceRef, float distM, float elevDeg,
                        int faceActive);

// The 巨幕 preset's way back: the pose (and face reference) it replaced, and the pose it put
// the screen at, which tells whether anything has moved the screen since
typedef struct {
    int valid;
    XrPosef pose;
    Vec3 faceRef;
    XrPosef appliedPose;
} ScreenGiantSnap;

// Within a millimetre and a hair of rotation: still where the preset put it
int screenPoseNear(XrPosef a, XrPosef b);

// The 巨幕 preset going on or off outside a room, distM the distance it asks for. On: the far
// giant pose; the pose it replaces is kept in snap, unless this is a repeat while the screen still
// sits where the last one put it (the first snapshot stays). Off: back to the kept pose when
// nothing has moved the screen since, otherwise level with the eye on the bearing it is on now;
// the snapshot is spent either way. *faceRef follows (the head, while faceActive turns it to it).
XrPosef screenGiantToggle(ScreenGiantSnap* snap, int on, XrPosef current, Vec3* faceRef,
                          Vec3 head, float distM, int faceActive);

// Two screen commands queued in one batch run in the order they were sent, from the sequence
// numbers given them when queued (wrapping): 1 when the 巨幕 one was sent before the dimensions
int screenLocalCmdGiantFirst(uint32_t dimsSeq, uint32_t giantSeq);

#endif
