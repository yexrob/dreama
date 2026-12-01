// Pure-C unit tests for the world-locked passthrough window geometry,
// feather alpha, default head placement, two-corner & drag placement,
// grip-move, corner-resize, and recentre re-anchoring.

#include <math.h>
#include <string.h>

#include "check.h"
#include "xr_passthrough_window.h"
#include "xr_screen_ctrl.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static XrPosef makePose(float x, float y, float z, float yawRad, float pitchRad) {
    XrQuaternionf qYaw = axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, yawRad);
    XrQuaternionf qPitch = axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, pitchRad);
    XrPosef p;
    p.position.x = x;
    p.position.y = y;
    p.position.z = z;
    p.orientation = quatNorm(quatMul(qYaw, qPitch));
    return p;
}

static void test_rounded_rect_point_inside_and_sdf(void) {
    PtWinRect r;
    ptWinInitDefault(&r);
    r.hasRegion = 1;
    r.center = (Vec3){ 0.0f, -0.35f, -0.45f };
    r.width = 0.60f;   // halfW = 0.30
    r.depth = 0.30f;   // halfD = 0.15
    r.yaw = 0.0f;
    r.cornerRadius = 0.04f;
    r.feather = PT_WIN_FEATHER_M;

    // Center is strictly inside with SDF == -min(halfW, halfD) == -0.15
    CHECK(ptWinPointInside(&r, (Vec3){ 0.0f, -0.35f, -0.45f }) == 1);
    CHECK_NEAR(ptWinPointSdf(&r, (Vec3){ 0.0f, -0.35f, -0.45f }), -0.15f, 1e-5f);

    // Mid-edges lie on boundary (SDF == 0)
    CHECK_NEAR(ptWinPointSdf(&r, (Vec3){ 0.30f, -0.35f, -0.45f }), 0.0f, 1e-5f);
    CHECK_NEAR(ptWinPointSdf(&r, (Vec3){ -0.30f, -0.35f, -0.45f }), 0.0f, 1e-5f);
    CHECK_NEAR(ptWinPointSdf(&r, (Vec3){ 0.0f, -0.35f, -0.30f }), 0.0f, 1e-5f);
    CHECK_NEAR(ptWinPointSdf(&r, (Vec3){ 0.0f, -0.35f, -0.60f }), 0.0f, 1e-5f);

    // Just outside straight edge
    CHECK(ptWinPointInside(&r, (Vec3){ 0.305f, -0.35f, -0.45f }) == 0);
    CHECK_NEAR(ptWinPointSdf(&r, (Vec3){ 0.315f, -0.35f, -0.45f }), 0.015f, 1e-5f);

    // Sharp bounding corner (+0.30, -0.45 + 0.15) is OUTSIDE the rounded corner arc!
    // Corner circle center is at (0.30 - 0.04, 0.15 - 0.04) = (0.26, 0.11); distance to
    // (0.30, 0.15) is 0.04 * sqrt(2), so SDF = 0.04 * (sqrt(2) - 1) > 0.
    float expectedCornerSdf = 0.04f * (sqrtf(2.0f) - 1.0f);
    CHECK(ptWinPointInside(&r, (Vec3){ 0.30f, -0.35f, -0.30f }) == 0);
    CHECK_NEAR(ptWinPointSdf(&r, (Vec3){ 0.30f, -0.35f, -0.30f }), expectedCornerSdf, 1e-5f);

    // Point on the rounded corner arc (45 degrees from circle center) has SDF == 0
    float arcOffset = 0.04f * sqrtf(0.5f);
    Vec3 onArc = { 0.26f + arcOffset, -0.35f, -0.45f + 0.11f + arcOffset };
    CHECK_NEAR(ptWinPointSdf(&r, onArc), 0.0f, 1e-5f);

    // Slightly inside the rounded arc is inside
    Vec3 inArc = { 0.26f + arcOffset * 0.9f, -0.35f, -0.45f + 0.11f + arcOffset * 0.9f };
    CHECK(ptWinPointInside(&r, inArc) == 1);

    // Rotated by 90 degrees left (yaw = +pi/2): local right is (0, 0, -1), local back is (1, 0, 0)
    r.yaw = (float)M_PI * 0.5f;
    // 25 cm along new width (which lies along -Z) should be inside (halfW = 0.30)
    CHECK(ptWinPointInside(&r, (Vec3){ 0.0f, -0.35f, -0.45f - 0.25f }) == 1);
    // 25 cm along new depth (which lies along +X) should be outside (halfD = 0.15)
    CHECK(ptWinPointInside(&r, (Vec3){ 0.25f, -0.35f, -0.45f }) == 0);

    // World <-> Local XZ round-trip at arbitrary yaw
    r.yaw = 0.73f;
    Vec3 probe = ptWinLocalXZToWorld(&r, 0.17f, -0.09f);
    float lx = 0.0f, lz = 0.0f;
    ptWinWorldToLocalXZ(&r, probe, &lx, &lz);
    CHECK_NEAR(lx, 0.17f, 1e-5f);
    CHECK_NEAR(lz, -0.09f, 1e-5f);
    CHECK_NEAR(probe.y, r.center.y, 1e-6f);
}

static void test_feather_alpha(void) {
    const float f = PT_WIN_FEATHER_M; // 0.015 m (1.5 cm)
    CHECK_NEAR(f, 0.015f, 1e-6f);

    // Strictly 0 anywhere inside or on nominal boundary
    CHECK_NEAR(ptWinFeatherKeepAlpha(-0.10f, f), 0.0f, 1e-6f);
    CHECK_NEAR(ptWinFeatherKeepAlpha(-0.001f, f), 0.0f, 1e-6f);
    CHECK_NEAR(ptWinFeatherKeepAlpha(0.0f, f), 0.0f, 1e-6f);

    // Strictly 1 at or beyond 1.5 cm outside boundary
    CHECK_NEAR(ptWinFeatherKeepAlpha(f, f), 1.0f, 1e-6f);
    CHECK_NEAR(ptWinFeatherKeepAlpha(0.05f, f), 1.0f, 1e-6f);

    // Exact Hermite smoothstep values inside [0, 0.015]
    CHECK_NEAR(ptWinFeatherKeepAlpha(0.25f * f, f), 0.15625f, 1e-5f);
    CHECK_NEAR(ptWinFeatherKeepAlpha(0.50f * f, f), 0.50000f, 1e-5f);
    CHECK_NEAR(ptWinFeatherKeepAlpha(0.75f * f, f), 0.84375f, 1e-5f);

    // Strictly monotonic across feather band
    float prev = -1.0f;
    for (int i = 0; i <= 30; i++) {
        float sdf = (float)i / 30.0f * f;
        float a = ptWinFeatherKeepAlpha(sdf, f);
        CHECK(a >= prev);
        prev = a;
    }
}

static void test_default_from_head(void) {
    // Facing -Z at origin
    XrPosef head0 = makePose(0.0f, 1.20f, 0.0f, 0.0f, 0.0f);
    PtWinRect r;
    ptWinInitDefault(&r);
    ptWinDefaultFromHead(head0, &r);
    CHECK(r.hasRegion == 1);
    CHECK_NEAR(r.width, 0.60f, 1e-5f);
    CHECK_NEAR(r.depth, 0.30f, 1e-5f);
    CHECK_NEAR(r.center.x, 0.0f, 1e-5f);
    CHECK_NEAR(r.center.y, 1.20f - 0.35f, 1e-5f);
    CHECK_NEAR(r.center.z, -0.45f, 1e-5f);
    CHECK_NEAR(r.yaw, 0.0f, 1e-5f);
    CHECK_NEAR(r.feather, 0.015f, 1e-6f);

    // Turned 90 deg left (facing -X) and pitched down 25 deg: horizontal offset still 45 cm along -X
    XrPosef headLeft = makePose(1.0f, 1.50f, -2.0f, (float)M_PI * 0.5f, -0.43f);
    ptWinDefaultFromHead(headLeft, &r);
    CHECK_NEAR(r.center.x, 1.0f - 0.45f, 1e-4f);
    CHECK_NEAR(r.center.y, 1.50f - 0.35f, 1e-4f);
    CHECK_NEAR(r.center.z, -2.0f, 1e-4f);
    CHECK_NEAR(r.yaw, (float)M_PI * 0.5f, 1e-4f);
}

static void test_two_corner_placement_and_ray_plane(void) {
    // Ray from above pointing down at 45 deg toward planeY = -0.35
    XrPosef ray = makePose(0.10f, 0.15f, 0.0f, 0.0f, -(float)M_PI * 0.25f);
    Vec3 hit;
    float t = 0.0f;
    CHECK(ptWinRayIntersectPlane(ray, -0.35f, &hit, &t) == 1);
    // Drop is 0.50 m at 45 deg -> forward along -Z is 0.50 m
    CHECK_NEAR(hit.x, 0.10f, 1e-4f);
    CHECK_NEAR(hit.y, -0.35f, 1e-5f);
    CHECK_NEAR(hit.z, -0.50f, 1e-4f);
    CHECK_NEAR(t, 0.50f * sqrtf(2.0f), 1e-4f);

    // Ray pointing upward misses plane below
    XrPosef rayUp = makePose(0.0f, 0.15f, 0.0f, 0.0f, 0.3f);
    CHECK(ptWinRayIntersectPlane(rayUp, -0.35f, &hit, &t) == 0);

    // Two opposite corners with yaw = 0, desk height taken from cornerA.y
    Vec3 a = { -0.35f, -0.42f, -0.60f };
    Vec3 b = {  0.25f, -0.10f, -0.20f }; // b.y ignored: plane height comes from cornerA.y
    PtWinRect r;
    ptWinInitDefault(&r);
    ptWinFromTwoCorners(a, b, 0.0f, &r);
    CHECK(r.hasRegion == 1);
    CHECK_NEAR(r.center.x, -0.05f, 1e-5f);
    CHECK_NEAR(r.center.y, -0.42f, 1e-5f);
    CHECK_NEAR(r.center.z, -0.40f, 1e-5f);
    CHECK_NEAR(r.width, 0.60f, 1e-5f);
    CHECK_NEAR(r.depth, 0.40f, 1e-5f);

    // Swapped corners give identical rect (at a2.y = -0.42)
    Vec3 a2 = { 0.25f, -0.42f, -0.20f };
    Vec3 b2 = { -0.35f, -0.42f, -0.60f };
    PtWinRect r2;
    ptWinFromTwoCorners(a2, b2, 0.0f, &r2);
    CHECK_NEAR(r2.center.x, r.center.x, 1e-5f);
    CHECK_NEAR(r2.center.z, r.center.z, 1e-5f);
    CHECK_NEAR(r2.width, r.width, 1e-5f);
    CHECK_NEAR(r2.depth, r.depth, 1e-5f);

    // Arbitrary yaw: build corners in rotated local space and verify exact recovery
    float yaw = -0.65f;
    PtWinRect ref;
    ptWinInitDefault(&ref);
    ref.hasRegion = 1;
    ref.center = (Vec3){ 0.40f, -0.30f, -0.70f };
    ref.width = 0.72f;
    ref.depth = 0.34f;
    ref.yaw = yaw;
    Vec3 c0 = ptWinCornerWorld(&ref, 0);
    Vec3 c2 = ptWinCornerWorld(&ref, 2);
    PtWinRect rebuilt;
    ptWinFromTwoCorners(c0, c2, yaw, &rebuilt);
    CHECK_NEAR(rebuilt.center.x, ref.center.x, 1e-4f);
    CHECK_NEAR(rebuilt.center.y, ref.center.y, 1e-4f);
    CHECK_NEAR(rebuilt.center.z, ref.center.z, 1e-4f);
    CHECK_NEAR(rebuilt.width, ref.width, 1e-4f);
    CHECK_NEAR(rebuilt.depth, ref.depth, 1e-4f);
    CHECK_NEAR(rebuilt.yaw, yaw, 1e-5f);

    // Tiny two-corner span clamps to minimum dimensions while pinning cornerA
    Vec3 tinyA = { 0.0f, -0.35f, -0.50f };
    Vec3 tinyB = { 0.02f, -0.35f, -0.48f };
    PtWinRect clamped;
    ptWinFromTwoCorners(tinyA, tinyB, 0.0f, &clamped);
    CHECK_NEAR(clamped.width, PT_WIN_MIN_WIDTH_M, 1e-5f);
    CHECK_NEAR(clamped.depth, PT_WIN_MIN_DEPTH_M, 1e-5f);
    // corner 0 of clamped rect must still sit on tinyA
    Vec3 clampedC0 = ptWinCornerWorld(&clamped, 0);
    CHECK_NEAR(clampedC0.x, tinyA.x, 1e-5f);
    CHECK_NEAR(clampedC0.z, tinyA.z, 1e-5f);
}

static void test_corner_resize_and_edit_flows(void) {
    // 1. Corner resize keeps opposite corner anchored and prevents inversion
    PtWinRect base;
    ptWinInitDefault(&base);
    base.hasRegion = 1;
    base.center = (Vec3){ 0.0f, -0.35f, -0.45f };
    base.width = 0.60f;
    base.depth = 0.30f;
    base.yaw = 0.35f;

    Vec3 oppBefore = ptWinCornerWorld(&base, 0); // opposite of corner 2
    Vec3 newC2 = ptWinLocalXZToWorld(&base, 0.45f, 0.25f); // expand width +15 cm, depth +10 cm
    PtWinRect resized;
    ptWinResizeFromCorner(&base, 2, newC2, &resized);
    Vec3 oppAfter = ptWinCornerWorld(&resized, 0);
    Vec3 c2After = ptWinCornerWorld(&resized, 2);
    CHECK_NEAR(oppAfter.x, oppBefore.x, 1e-4f);
    CHECK_NEAR(oppAfter.z, oppBefore.z, 1e-4f);
    CHECK_NEAR(c2After.x, newC2.x, 1e-4f);
    CHECK_NEAR(c2After.z, newC2.z, 1e-4f);
    CHECK_NEAR(resized.width, 0.75f, 1e-4f);
    CHECK_NEAR(resized.depth, 0.40f, 1e-4f);

    // Dragging corner 2 past opposite corner 0 clamps to min dimensions without flipping
    Vec3 inverted = ptWinLocalXZToWorld(&base, -0.50f, -0.50f);
    ptWinResizeFromCorner(&base, 2, inverted, &resized);
    CHECK_NEAR(resized.width, PT_WIN_MIN_WIDTH_M, 1e-4f);
    CHECK_NEAR(resized.depth, PT_WIN_MIN_DEPTH_M, 1e-4f);
    Vec3 oppAfterClamp = ptWinCornerWorld(&resized, 0);
    CHECK_NEAR(oppAfterClamp.x, oppBefore.x, 1e-4f);
    CHECK_NEAR(oppAfterClamp.z, oppBefore.z, 1e-4f);

    // 2. Interactive edit: controller-on-desk press & drag commits on release
    PtWinRect r;
    PtWinEditState edit;
    ptWinInitDefault(&r);
    ptWinEditInit(&edit);
    XrPosef head = makePose(0.0f, 1.0f, 0.0f, 0.0f, 0.0f);
    ptWinEditBegin(&edit, &r, 1, head);
    CHECK(edit.mode == PT_EDIT_READY);
    CHECK(r.hasRegion == 1);
    CHECK_NEAR(r.width, 0.60f, 1e-5f);

    // Press trigger with controller resting on desk at (-0.30, -0.40, -0.60)
    PtWinEditInput in;
    PtWinEditResult res;
    memset(&in, 0, sizeof(in));
    in.headValid = 1;
    in.headPose = head;
    in.aimValid = 1;
    in.aimPose = makePose(-0.30f, -0.40f, -0.60f, 0.0f, 0.0f);
    in.triggerDown = 1;
    in.triggerEdge = 1;
    ptWinEditStep(&edit, &r, &in, &res);
    CHECK(edit.mode == PT_EDIT_PLACE_DRAG);
    CHECK_NEAR(edit.planeY, -0.40f, 1e-5f);

    // Slide controller across desk to (+0.20, -0.39, -0.25) while holding trigger
    in.triggerEdge = 0;
    in.aimPose = makePose(0.20f, -0.39f, -0.25f, 0.0f, 0.0f);
    ptWinEditStep(&edit, &r, &in, &res);
    CHECK(edit.mode == PT_EDIT_PLACE_DRAG);
    CHECK(res.rectChanged == 1);
    CHECK_NEAR(r.center.y, -0.40f, 1e-5f);
    CHECK_NEAR(r.width, 0.50f, 1e-4f);
    CHECK_NEAR(r.depth, 0.35f, 1e-4f);

    // Release trigger -> commits since drag > 6 cm
    in.triggerDown = 0;
    ptWinEditStep(&edit, &r, &in, &res);
    CHECK(edit.mode == PT_EDIT_OFF);
    CHECK(res.committed == 1);
    CHECK_NEAR(r.width, 0.50f, 1e-4f);
    CHECK_NEAR(r.depth, 0.35f, 1e-4f);

    // 3. Interactive edit: two-click corner 1 -> corner 2 flow
    ptWinEditBegin(&edit, &r, 1, head);
    memset(&in, 0, sizeof(in));
    in.headValid = 1;
    in.headPose = head;
    in.aimValid = 1;
    // Quick click at (-0.40, -0.38, -0.65) (outside existing corners)
    in.aimPose = makePose(-0.40f, -0.38f, -0.65f, 0.0f, 0.0f);
    in.triggerDown = 1;
    in.triggerEdge = 1;
    ptWinEditStep(&edit, &r, &in, &res);
    CHECK(edit.mode == PT_EDIT_PLACE_DRAG);
    in.triggerDown = 0;
    in.triggerEdge = 0;
    ptWinEditStep(&edit, &r, &in, &res);
    CHECK(edit.mode == PT_EDIT_PLACE_CORNER2);

    // Lift controller above desk and aim down at (+0.30, -0.38, -0.25):
    // from (0.30, +0.12, +0.25) pitched down 45 deg, ray hits y=-0.38 at z = 0.25 - 0.50 = -0.25!
    in.aimPose = makePose(0.30f, 0.12f, 0.25f, 0.0f, -(float)M_PI * 0.25f);
    ptWinEditStep(&edit, &r, &in, &res);
    CHECK(edit.mode == PT_EDIT_PLACE_CORNER2);
    CHECK_NEAR(r.width, 0.70f, 1e-4f);
    CHECK_NEAR(r.depth, 0.40f, 1e-4f);

    // Second trigger pull commits!
    in.triggerDown = 1;
    in.triggerEdge = 1;
    ptWinEditStep(&edit, &r, &in, &res);
    CHECK(edit.mode == PT_EDIT_OFF);
    CHECK(res.committed == 1);
    CHECK_NEAR(r.center.y, -0.38f, 1e-4f);

    // 4. Grip grab-move translates window in 3D and B commits
    ptWinEditBegin(&edit, &r, 1, head);
    Vec3 origCenter = r.center;
    memset(&in, 0, sizeof(in));
    in.headValid = 1;
    in.headPose = head;
    in.gripValid = 1;
    in.gripPose = makePose(0.10f, 0.0f, -0.20f, 0.0f, 0.0f);
    in.gripDown = 1;
    in.gripEdge = 1;
    ptWinEditStep(&edit, &r, &in, &res);
    CHECK(edit.mode == PT_EDIT_GRAB_MOVE);

    in.gripEdge = 0;
    in.gripPose = makePose(0.25f, -0.05f, -0.30f, 0.0f, 0.0f);
    ptWinEditStep(&edit, &r, &in, &res);
    CHECK_NEAR(r.center.x, origCenter.x + 0.15f, 1e-4f);
    CHECK_NEAR(r.center.y, origCenter.y - 0.05f, 1e-4f);
    CHECK_NEAR(r.center.z, origCenter.z - 0.10f, 1e-4f);

    in.gripDown = 0;
    ptWinEditStep(&edit, &r, &in, &res);
    CHECK(edit.mode == PT_EDIT_READY);

    in.commitEdge = 1;
    ptWinEditStep(&edit, &r, &in, &res);
    CHECK(edit.mode == PT_EDIT_OFF);
    CHECK(res.committed == 1);
}

static void test_reanchor_on_recentre(void) {
    // Physical desk rect in old LOCAL space
    PtWinRect r;
    ptWinInitDefault(&r);
    r.enabled = 1;
    r.hasRegion = 1;
    r.center = (Vec3){ 0.0f, -0.35f, -0.45f };
    r.width = 0.60f;
    r.depth = 0.30f;
    r.yaw = 0.0f;

    // 1. Pure yaw recentre: user turns 90 deg left (new LOCAL faces old -X)
    // Desk which was straight ahead (-Z) must now be at +X (user's right), facing +X (yaw = -pi/2)
    XrPosef newInOldYaw = makePose(0.0f, 0.0f, 0.0f, (float)M_PI * 0.5f, 0.0f);
    PtWinRect rYaw = r;
    ptWinReanchorOnRecentre(&rYaw, newInOldYaw);
    CHECK_NEAR(rYaw.center.x, 0.45f, 1e-4f);
    CHECK_NEAR(rYaw.center.y, -0.35f, 1e-4f);
    CHECK_NEAR(rYaw.center.z, 0.0f, 1e-4f);
    CHECK_NEAR(rYaw.yaw, -(float)M_PI * 0.5f, 1e-4f);

    // 2. Combined translation + yaw recentre: physical invariance of all 4 corners
    XrPosef newInOld = makePose(0.80f, 0.12f, -1.10f, -0.62f, 0.0f);
    Vec3 oldCorners[4];
    for (int i = 0; i < 4; i++) {
        oldCorners[i] = ptWinCornerWorld(&r, i);
    }
    PtWinRect rCombined = r;
    ptWinReanchorOnRecentre(&rCombined, newInOld);
    for (int i = 0; i < 4; i++) {
        // Re-map new corner back into old LOCAL space via newInOld:
        // p_old = R_delta * p_new + t_delta must recover exact original physical corner!
        Vec3 cNew = ptWinCornerWorld(&rCombined, i);
        Vec3 rot = quatRotate(newInOld.orientation, cNew);
        Vec3 backOld = {
            rot.x + newInOld.position.x,
            rot.y + newInOld.position.y,
            rot.z + newInOld.position.z
        };
        CHECK_NEAR(backOld.x, oldCorners[i].x, 1e-4f);
        CHECK_NEAR(backOld.y, oldCorners[i].y, 1e-4f);
        CHECK_NEAR(backOld.z, oldCorners[i].z, 1e-4f);
    }

    // 3. Stage-space fallback when poseValid == 0:
    // Suppose STAGE sits at fixed physical pose; compute newStageInLocal from oldStageInLocal
    // under the exact same newInOld transform and verify ptWinComposePoseDeltaFromStage recovers it.
    XrPosef oldStage = makePose(-0.50f, -1.25f, 0.30f, 0.40f, 0.0f);
    XrQuaternionf invDeltaQ = quatConj(newInOld.orientation);
    XrPosef newStage;
    newStage.orientation = quatNorm(quatMul(invDeltaQ, oldStage.orientation));
    Vec3 stageDiff = {
        oldStage.position.x - newInOld.position.x,
        oldStage.position.y - newInOld.position.y,
        oldStage.position.z - newInOld.position.z
    };
    Vec3 newStagePos = quatRotate(invDeltaQ, stageDiff);
    newStage.position.x = newStagePos.x;
    newStage.position.y = newStagePos.y;
    newStage.position.z = newStagePos.z;

    PtWinRecentreClock clock;
    ptWinRecentreReset(&clock);
    XrPosef dummy = makePose(0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    // Schedule at displayTime = 500 with 100 ms hold -> holdTime = 500 + 100ms,
    // changeTime = 500 + 150ms > holdTime -> must wait until changeTime.
    const int64_t t0 = 1000000000LL;
    const int64_t hold = t0 + PT_WIN_RECENTRE_HOLD_NS;
    const int64_t change = t0 + 150000000LL;
    ptWinRecentreSchedule(&clock, change, hold, 0, dummy, 1, oldStage);

    // Before changeTime: must not fire yet
    PtWinRect rStage = r;
    CHECK(ptWinRecentreTick(&clock, hold, 1, newStage, &rStage, NULL) == 0);
    CHECK(clock.pending == 1);
    CHECK_NEAR(rStage.center.x, r.center.x, 1e-5f);

    // At changeTime with STALE oldStage (delta == identity): must NOT clear pending!
    for (int f = 0; f < 10; f++) {
        CHECK(ptWinRecentreTick(&clock, change + f * 11000000LL, 1, oldStage, &rStage, NULL) == 0);
        CHECK(clock.pending == 1);
    }
    CHECK_NEAR(rStage.center.x, r.center.x, 1e-5f);

    // Once real shifted newStage arrives: fires using stage delta and matches direct path!
    CHECK(ptWinRecentreTick(&clock, change + 120000000LL, 1, newStage, &rStage, NULL) == 1);
    CHECK(clock.pending == 0);
    CHECK_NEAR(rStage.center.x, rCombined.center.x, 1e-4f);
    CHECK_NEAR(rStage.center.y, rCombined.center.y, 1e-4f);
    CHECK_NEAR(rStage.center.z, rCombined.center.z, 1e-4f);
    CHECK_NEAR(rStage.yaw, rCombined.yaw, 1e-4f);
    // Does not fire twice
    CHECK(ptWinRecentreTick(&clock, change + 200000000LL, 1, newStage, &rStage, NULL) == 0);

    // 4. No-STAGE fallback with changeTime == 0: must honor the 100 ms hold!
    ptWinRecentreReset(&clock);
    ptWinRecentreSchedule(&clock, 0, t0 + PT_WIN_RECENTRE_HOLD_NS, 1, newInOld, 0, dummy);
    PtWinRect rHold = r;
    CHECK(ptWinRecentreTick(&clock, t0 + 50000000LL, 0, dummy, &rHold, NULL) == 0);
    CHECK(clock.pending == 1);
    CHECK_NEAR(rHold.center.x, r.center.x, 1e-5f);
    CHECK(ptWinRecentreTick(&clock, t0 + PT_WIN_RECENTRE_HOLD_NS - 1, 0, dummy, &rHold, NULL) == 0);
    CHECK(clock.pending == 1);
    CHECK(ptWinRecentreTick(&clock, t0 + PT_WIN_RECENTRE_HOLD_NS, 0, dummy, &rHold, NULL) == 1);
    CHECK(clock.pending == 0);
    CHECK_NEAR(rHold.center.x, rCombined.center.x, 1e-4f);
    CHECK_NEAR(rHold.center.z, rCombined.center.z, 1e-4f);
}

static void test_stage_canonical_storage_and_reboot_persistence(void) {
    // Desk rect created in session 1's LOCAL space.
    PtWinRect local1;
    ptWinInitDefault(&local1);
    local1.enabled = 1;
    local1.hasRegion = 1;
    local1.center = (Vec3){ 0.15f, -0.34f, -0.48f };
    local1.width = 0.64f;
    local1.depth = 0.32f;
    local1.yaw = 0.25f;

    // Session 1 STAGE-in-LOCAL pose.
    XrPosef stageInLocal1 = makePose(-0.40f, -1.18f, 0.60f, -0.35f, 0.0f);

    // Store canonically in STAGE space (persisted across recentres & reboots).
    PtWinRect canonicalStage;
    ptWinLocalToStage(&local1, stageInLocal1, &canonicalStage);
    CHECK(canonicalStage.frameKind == PT_WIN_FRAME_STAGE);
    CHECK(canonicalStage.hasRegion == 1);
    CHECK(canonicalStage.enabled == 1);

    // Round-trip back into session 1's LOCAL space matches exact original rect.
    PtWinRect roundTrip;
    ptWinStageToLocal(&canonicalStage, stageInLocal1, &roundTrip);
    CHECK(roundTrip.frameKind == PT_WIN_FRAME_LOCAL);
    CHECK(ptWinRectPoseDiffers(&local1, &roundTrip, 1e-4f, 1e-4f) == 0);

    // Simulate a headset recentre / reboot / out-of-app recentre where LOCAL moves
    // by delta = newLocalInOldLocal: newStageInLocal = inv(delta) * oldStageInLocal.
    XrPosef delta = makePose(1.10f, 0.08f, -0.75f, 1.05f, 0.0f);
    XrQuaternionf invDeltaQ = quatConj(delta.orientation);
    XrPosef stageInLocal2;
    stageInLocal2.orientation = quatNorm(quatMul(invDeltaQ, stageInLocal1.orientation));
    Vec3 diff = {
        stageInLocal1.position.x - delta.position.x,
        stageInLocal1.position.y - delta.position.y,
        stageInLocal1.position.z - delta.position.z
    };
    Vec3 p2 = quatRotate(invDeltaQ, diff);
    stageInLocal2.position.x = p2.x;
    stageInLocal2.position.y = p2.y;
    stageInLocal2.position.z = p2.z;

    // Convert persisted STAGE rect into session 2's LOCAL space and compare against
    // analytical re-anchoring of local1 by delta: must match to sub-millimetre accuracy!
    PtWinRect local2FromStage;
    ptWinStageToLocal(&canonicalStage, stageInLocal2, &local2FromStage);
    PtWinRect expectedLocal2 = local1;
    ptWinReanchorOnRecentre(&expectedLocal2, delta);
    CHECK(ptWinRectPoseDiffers(&local2FromStage, &expectedLocal2, 1e-4f, 1e-4f) == 0);

    // Pose near-identity helper checks
    XrPosef id = makePose(0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    CHECK(ptWinPoseIsNearIdentity(id, 1e-3f, 1e-3f) == 1);
    CHECK(ptWinPoseIsNearIdentity(makePose(0.005f, 0.0f, 0.0f, 0.0f, 0.0f), 1e-3f, 1e-3f) == 0);
    CHECK(ptWinPoseIsNearIdentity(makePose(0.0f, 0.0f, 0.0f, 0.02f, 0.0f), 1e-3f, 1e-3f) == 0);
}

static void test_alpha_blend_decision_b2(void) {
    // Unsupported, unfocused, or splash up: always OPAQUE (0).
    CHECK(ptWinShouldRequestAlphaBlend(0, 10, 0, 1, 1, 1) == 0);
    CHECK(ptWinShouldRequestAlphaBlend(1, 0, 0, 1, 1, 1) == 0);
    CHECK(ptWinShouldRequestAlphaBlend(1, 10, 1, 1, 1, 1) == 0);

    // Full passthrough / dim environment (envPassthrough == 1): ALPHA_BLEND regardless of window.
    CHECK(ptWinShouldRequestAlphaBlend(1, 5, 0, 1, 0, 0) == 1);
    CHECK(ptWinShouldRequestAlphaBlend(1, 5, 0, 1, 1, 0) == 1);
    CHECK(ptWinShouldRequestAlphaBlend(1, 5, 0, 1, 1, 1) == 1);

    // Opaque environment (Void or 3D Room): NEVER request ALPHA_BLEND unless the
    // cutout layer was actually submitted on this frame!
    CHECK(ptWinShouldRequestAlphaBlend(1, 5, 0, 0, 0, 0) == 0);
    CHECK(ptWinShouldRequestAlphaBlend(1, 5, 0, 0, 0, 1) == 0);
    CHECK(ptWinShouldRequestAlphaBlend(1, 5, 0, 0, 1, 0) == 0); // critical B2 guard!
    CHECK(ptWinShouldRequestAlphaBlend(1, 5, 0, 0, 1, 1) == 1);
}

static void test_linear_light_srgb_feather_l1(void) {
    const float f = PT_WIN_FEATHER_M;
    CHECK_NEAR(ptWinFeatherSrgbColorFactor(0.0f), 0.0f, 1e-6f);
    CHECK_NEAR(ptWinFeatherSrgbColorFactor(1.0f), 1.0f, 1e-6f);
    CHECK_NEAR(ptWinFeatherSrgbColorFactor(-0.2f), 0.0f, 1e-6f);
    CHECK_NEAR(ptWinFeatherSrgbColorFactor(1.5f), 1.0f, 1e-6f);

    // Mid-feather k = 0.5 -> sRGB multiplier is 0.5^(1/2.2) ≈ 0.72974, which decodes
    // back to exact linear radiance factor 0.5 (preventing dark sRGB fringe in rooms).
    float mid = ptWinFeatherSrgbColorFactor(0.5f);
    CHECK_NEAR(mid, powf(0.5f, 1.0f / 2.2f), 1e-5f);
    CHECK(mid > 0.5f);
    CHECK_NEAR(powf(mid, 2.2f), 0.5f, 1e-5f);

    // Across the entire 1.5 cm feather band, pow(srgbFactor(k), 2.2) == k.
    for (int i = 0; i <= 30; i++) {
        float sdf = (float)i / 30.0f * f;
        float k = ptWinFeatherKeepAlpha(sdf, f);
        float c = ptWinFeatherSrgbColorFactor(k);
        CHECK_NEAR(powf(c, 2.2f), k, 1e-4f);
    }
}

static void test_post_commit_swallow_and_screen_ctrl_b3_l5(void) {
    // Verify holding B, left Y, trigger, or grip across edit commit and
    // releasing them afterwards NEVER closes the palette, toggles danmaku,
    // arms double-B exit, fires play/pause, or starts screen adjust / sphere drag.
    ScreenInputState sc;
    screenInputInit(&sc);
    PtWinSwallowState sw;
    ptWinSwallowReset(&sw);

    ScreenInputFrame f;
    memset(&f, 0, sizeof(f));
    f.dt = 1.0f / 72.0f;
    f.target = SCREEN_TARGET_SCREEN;
    f.paletteOpen = 1;
    f.paletteOnHand = 0;
    f.triggerAdjustEnabled = 1;
    f.curFovDeg = 50.0f;
    f.curDistM = 3.0f;
    f.aimDir = (Vec3){ 0.0f, 0.0f, -1.0f };
    f.headRight = (Vec3){ 1.0f, 0.0f, 0.0f };
    f.headForward = (Vec3){ 0.0f, 0.0f, -1.0f };
    ScreenInputResult out;

    // 1. B pressed to commit edit: latch B and sync screenCtrl.
    ptWinSwallowLatch(&sw, 0, 0, 1, 0);
    screenCtrlSyncButtons(&sc, 0, 0, 1, 0);

    // Next frame: B is STILL held down -> swallowed, no palette close or exit prompt.
    int mTrig = 0, mGrip = 0, mB = 0, mY = 0;
    CHECK(ptWinSwallowStep(&sw, 0, 0, 1, 0, &mTrig, &mGrip, &mB, &mY) == 1);
    CHECK(mB == 0);
    f.nowNs = 100000000LL;
    f.btnB = mB;
    screenInputStep(&sc, &f, &out);
    CHECK(out.bAction == SCREEN_B_NONE);

    // Release B -> swallow clears cleanly, still no B action.
    CHECK(ptWinSwallowStep(&sw, 0, 0, 0, 0, &mTrig, &mGrip, &mB, &mY) == 0);
    CHECK(mB == 0);
    f.nowNs += 14000000LL;
    f.btnB = mB;
    screenInputStep(&sc, &f, &out);
    CHECK(out.bAction == SCREEN_B_NONE);

    // Fresh B press after release -> closes palette normally!
    CHECK(ptWinSwallowStep(&sw, 0, 0, 1, 0, &mTrig, &mGrip, &mB, &mY) == 0);
    CHECK(mB == 1);
    f.nowNs += 14000000LL;
    f.btnB = mB;
    screenInputStep(&sc, &f, &out);
    CHECK(out.bAction == SCREEN_B_CLOSE_PALETTE);

    // Release B before next test
    f.nowNs += 14000000LL;
    f.btnB = 0;
    screenInputStep(&sc, &f, &out);

    // 2. Left Y pressed to commit edit (L5): latch Y and sync screenCtrl prevY.
    ptWinSwallowLatch(&sw, 0, 0, 0, 1);
    screenCtrlSyncButtons(&sc, 0, 0, 0, 1);

    // Next frame: Y still held -> swallowed, must NOT toggle danmaku.
    CHECK(ptWinSwallowStep(&sw, 0, 0, 0, 1, &mTrig, &mGrip, &mB, &mY) == 1);
    CHECK(mY == 0);
    f.nowNs += 14000000LL;
    f.btnY = mY;
    screenInputStep(&sc, &f, &out);
    CHECK(out.yToggleDanmaku == 0);

    // Even a direct unmasked raw Y=1 frame right after screenCtrlSyncButtons fires nothing.
    screenCtrlSyncButtons(&sc, 0, 0, 0, 1);
    f.nowNs += 14000000LL;
    f.btnY = 1;
    screenInputStep(&sc, &f, &out);
    CHECK(out.yToggleDanmaku == 0);

    // Release Y -> swallow clears cleanly, still no danmaku toggle.
    CHECK(ptWinSwallowStep(&sw, 0, 0, 0, 0, &mTrig, &mGrip, &mB, &mY) == 0);
    CHECK(mY == 0);
    f.nowNs += 14000000LL;
    f.btnY = 0;
    screenInputStep(&sc, &f, &out);
    CHECK(out.yToggleDanmaku == 0);

    // Fresh left Y press after release -> toggles danmaku normally!
    CHECK(ptWinSwallowStep(&sw, 0, 0, 0, 1, &mTrig, &mGrip, &mB, &mY) == 0);
    CHECK(mY == 1);
    f.nowNs += 14000000LL;
    f.btnY = mY;
    screenInputStep(&sc, &f, &out);
    CHECK(out.yToggleDanmaku == 1);

    // Release Y before next test
    f.nowNs += 14000000LL;
    f.btnY = 0;
    screenInputStep(&sc, &f, &out);

    // 3. Trigger held across corner-2 commit + stick deflected: must NOT start adjust
    // and releasing trigger must NOT fire play/pause!
    ptWinSwallowLatch(&sw, 1, 0, 0, 0);
    screenCtrlSyncButtons(&sc, 1, 0, 0, 0);
    CHECK(ptWinSwallowStep(&sw, 1, 0, 0, 0, &mTrig, &mGrip, &mB, &mY) == 1);
    CHECK(mTrig == 0);
    f.nowNs += 14000000LL;
    f.triggerDown = mTrig;
    f.rStickX = 0.9f;
    screenInputStep(&sc, &f, &out);
    CHECK(out.adjustActive == 0);
    CHECK(out.playPause == 0);

    // Also test direct raw-button call right after screenCtrlSyncButtons (even without mask):
    screenCtrlSyncButtons(&sc, 1, 1, 1, 1);
    f.nowNs += 14000000LL;
    f.triggerDown = 1;
    f.gripDown = 1;
    f.btnB = 1;
    f.btnY = 1;
    f.rStickX = 0.9f;
    screenInputStep(&sc, &f, &out);
    CHECK(out.bAction == SCREEN_B_NONE);
    CHECK(out.yToggleDanmaku == 0);
    CHECK(out.adjustActive == 0);
    CHECK(out.sphereDragActive == 0);
    CHECK(out.playPause == 0);
    // Releasing all four on the next frame fires NOTHING:
    f.nowNs += 14000000LL;
    f.triggerDown = 0;
    f.gripDown = 0;
    f.btnB = 0;
    f.btnY = 0;
    f.rStickX = 0.0f;
    screenInputStep(&sc, &f, &out);
    CHECK(out.bAction == SCREEN_B_NONE);
    CHECK(out.yToggleDanmaku == 0);
    CHECK(out.adjustActive == 0);
    CHECK(out.sphereDragActive == 0);
    CHECK(out.playPause == 0);

    // Release trigger swallow latch cleanly
    CHECK(ptWinSwallowStep(&sw, 0, 0, 0, 0, &mTrig, &mGrip, &mB, &mY) == 0);

    // 4. Grip held across commit: swallowed until release, no sphere drag / adjust.
    ptWinSwallowLatch(&sw, 0, 1, 0, 0);
    screenCtrlSyncButtons(&sc, 0, 1, 0, 0);
    CHECK(ptWinSwallowStep(&sw, 0, 1, 0, 0, &mTrig, &mGrip, &mB, &mY) == 1);
    CHECK(mGrip == 0);
    f.nowNs += 14000000LL;
    f.gripDown = mGrip;
    f.rStickY = 0.8f;
    screenInputStep(&sc, &f, &out);
    CHECK(out.sphereDragActive == 0);
    CHECK(out.adjustActive == 0);
    // Release grip -> swallow clears
    CHECK(ptWinSwallowStep(&sw, 0, 0, 0, 0, &mTrig, &mGrip, &mB, &mY) == 0);
    f.nowNs += 14000000LL;
    f.gripDown = 0;
    f.rStickY = 0.0f;
    screenInputStep(&sc, &f, &out);
    // Fresh grip press -> starts sphere drag normally
    CHECK(ptWinSwallowStep(&sw, 0, 1, 0, 0, &mTrig, &mGrip, &mB, &mY) == 0);
    CHECK(mGrip == 1);
    f.nowNs += 14000000LL;
    f.gripDown = mGrip;
    screenInputStep(&sc, &f, &out);
    CHECK(out.sphereDragActive == 1);
}

static void test_room_parallax_refresh_m_a(void) {
    XrPosef lastHead = makePose(0.0f, 1.50f, 0.0f, 0.0f, 0.0f);
    int64_t t0 = 1000000000LL;
    int64_t tAfter30Hz = t0 + PT_WIN_ROOM_PARALLAX_MIN_INTERVAL_NS;
    int64_t tBefore30Hz = t0 + PT_WIN_ROOM_PARALLAX_MIN_INTERVAL_NS - 1000000LL;

    // 1. Video already rendered room this frame -> never refresh even on huge head jump.
    XrPosef bigMove = makePose(0.20f, 1.50f, 0.0f, 0.50f, 0.0f);
    CHECK(ptWinRoomNeedsParallaxRefresh(1, 1, lastHead, 1, bigMove, t0, tAfter30Hz) == 0);

    // 2. Invalid current head pose -> no refresh.
    CHECK(ptWinRoomNeedsParallaxRefresh(0, 1, lastHead, 0, bigMove, t0, tAfter30Hz) == 0);

    // 3. First pose capture (hasLastHead == 0) after 30 Hz interval -> refresh.
    CHECK(ptWinRoomNeedsParallaxRefresh(0, 0, lastHead, 1, lastHead, t0, tAfter30Hz) == 1);
    CHECK(ptWinRoomNeedsParallaxRefresh(0, 0, lastHead, 1, lastHead, t0, tBefore30Hz) == 0);

    // 4. Still head or motion below thresholds (< 1 cm and < 0.5 deg) -> no refresh.
    CHECK(ptWinRoomNeedsParallaxRefresh(0, 1, lastHead, 1, lastHead, t0, tAfter30Hz) == 0);
    XrPosef subMove = makePose(0.008f, 1.50f, 0.0f, 0.3f * (float)M_PI / 180.0f, 0.0f);
    CHECK(ptWinRoomNeedsParallaxRefresh(0, 1, lastHead, 1, subMove, t0, tAfter30Hz) == 0);

    // 5. Antipodal quaternion (-q) represents identical orientation -> no false refresh.
    XrPosef flippedQ = lastHead;
    flippedQ.orientation.x = -flippedQ.orientation.x;
    flippedQ.orientation.y = -flippedQ.orientation.y;
    flippedQ.orientation.z = -flippedQ.orientation.z;
    flippedQ.orientation.w = -flippedQ.orientation.w;
    CHECK(ptWinRoomNeedsParallaxRefresh(0, 1, lastHead, 1, flippedQ, t0, tAfter30Hz) == 0);

    // 6. Translation > 1 cm -> refreshes at/after 30 Hz cap, blocked before 30 Hz cap.
    XrPosef posOver = makePose(0.012f, 1.50f, 0.0f, 0.0f, 0.0f);
    CHECK(ptWinRoomNeedsParallaxRefresh(0, 1, lastHead, 1, posOver, t0, tBefore30Hz) == 0);
    CHECK(ptWinRoomNeedsParallaxRefresh(0, 1, lastHead, 1, posOver, t0, tAfter30Hz) == 1);

    // 7. Rotation > 0.5 deg (yaw or pitch) -> refreshes at/after 30 Hz cap, blocked before.
    XrPosef yawOver = makePose(0.0f, 1.50f, 0.0f, 0.6f * (float)M_PI / 180.0f, 0.0f);
    CHECK(ptWinRoomNeedsParallaxRefresh(0, 1, lastHead, 1, yawOver, t0, tBefore30Hz) == 0);
    CHECK(ptWinRoomNeedsParallaxRefresh(0, 1, lastHead, 1, yawOver, t0, tAfter30Hz) == 1);
    XrPosef pitchOver = makePose(0.0f, 1.50f, 0.0f, 0.0f, 0.6f * (float)M_PI / 180.0f);
    CHECK(ptWinRoomNeedsParallaxRefresh(0, 1, lastHead, 1, pitchOver, t0, tAfter30Hz) == 1);
}

static void test_stage_preserved_when_stage_unavailable_l1(void) {
    XrPosef stageInLocal = makePose(-0.40f, -1.18f, 0.60f, -0.35f, 0.0f);
    XrPosef head = makePose(0.0f, 1.0f, 0.0f, 0.2f, 0.0f);

    // Saved persisted STAGE rect from a prior session.
    PtWinRect savedStage;
    ptWinInitDefault(&savedStage);
    savedStage.enabled = 1;
    savedStage.hasRegion = 1;
    savedStage.frameKind = PT_WIN_FRAME_STAGE;
    savedStage.center = (Vec3){ 0.42f, 0.74f, -0.88f };
    savedStage.width = 0.68f;
    savedStage.depth = 0.34f;
    savedStage.yaw = 0.55f;

    // Session starts with STAGE unavailable: canonical holds savedStage, liveLocal has no region.
    PtWinRect canonical = savedStage;
    PtWinRect liveLocal = savedStage;
    liveLocal.frameKind = PT_WIN_FRAME_LOCAL;
    liveLocal.hasRegion = 0;

    // 1. User taps 「重新划定」 while STAGE is unavailable -> seeds temporary LOCAL rect.
    PtWinEditState edit;
    ptWinEditInit(&edit);
    ptWinEditBegin(&edit, &liveLocal, 1, head);
    CHECK(liveLocal.hasRegion == 1);

    int shouldPersist = -1;
    int tempLocal = ptWinSyncCanonicalAfterLocalChange(&canonical, &liveLocal,
                                                       0, stageInLocal, &shouldPersist);
    CHECK(tempLocal == 1);
    CHECK(shouldPersist == 0);
    // Saved STAGE canonical rect MUST remain byte-for-byte intact!
    CHECK(canonical.frameKind == PT_WIN_FRAME_STAGE);
    CHECK(ptWinRectPoseDiffers(&canonical, &savedStage, 1e-6f, 1e-6f) == 0);

    // 2. User cancels edit -> restores liveLocal.hasRegion == 0, saved STAGE STILL intact!
    ptWinEditStop(&edit, &liveLocal, 0);
    CHECK(liveLocal.hasRegion == 0);
    shouldPersist = -1;
    tempLocal = ptWinSyncCanonicalAfterLocalChange(&canonical, &liveLocal,
                                                   0, stageInLocal, &shouldPersist);
    CHECK(tempLocal == 0);
    CHECK(shouldPersist == 0);
    CHECK(canonical.frameKind == PT_WIN_FRAME_STAGE);
    CHECK(ptWinRectPoseDiffers(&canonical, &savedStage, 1e-6f, 1e-6f) == 0);

    // 3. User re-delineates and commits a temporary LOCAL rect -> active for this session only,
    //    never persists over saved STAGE!
    ptWinEditBegin(&edit, &liveLocal, 1, head);
    liveLocal.center = (Vec3){ 0.05f, -0.35f, -0.50f };
    liveLocal.width = 0.52f;
    liveLocal.depth = 0.26f;
    ptWinEditStop(&edit, &liveLocal, 1);
    shouldPersist = -1;
    tempLocal = ptWinSyncCanonicalAfterLocalChange(&canonical, &liveLocal,
                                                   0, stageInLocal, &shouldPersist);
    CHECK(tempLocal == 1);
    CHECK(shouldPersist == 0);
    CHECK(canonical.frameKind == PT_WIN_FRAME_STAGE);
    CHECK(ptWinRectPoseDiffers(&canonical, &savedStage, 1e-6f, 1e-6f) == 0);

    // 4. When STAGE IS available, edits DO update canonical STAGE and set shouldPersist == 1.
    shouldPersist = -1;
    tempLocal = ptWinSyncCanonicalAfterLocalChange(&canonical, &liveLocal,
                                                   1, stageInLocal, &shouldPersist);
    CHECK(tempLocal == 0);
    CHECK(shouldPersist == 1);
    CHECK(canonical.frameKind == PT_WIN_FRAME_STAGE);
    CHECK(ptWinRectPoseDiffers(&canonical, &savedStage, 1e-3f, 1e-3f) == 1);

    // 5. When canonical was LOCAL (not STAGE) and STAGE is unavailable, edits persist in LOCAL.
    PtWinRect localCanon;
    ptWinInitDefault(&localCanon);
    localCanon.frameKind = PT_WIN_FRAME_LOCAL;
    shouldPersist = -1;
    tempLocal = ptWinSyncCanonicalAfterLocalChange(&localCanon, &liveLocal,
                                                   0, stageInLocal, &shouldPersist);
    CHECK(tempLocal == 0);
    CHECK(shouldPersist == 1);
    CHECK(localCanon.frameKind == PT_WIN_FRAME_LOCAL);
    CHECK(ptWinRectPoseDiffers(&localCanon, &liveLocal, 1e-6f, 1e-6f) == 0);
}

static void test_stage_in_local_jitter_threshold_l2(void) {
    PtWinRect base;
    ptWinInitDefault(&base);
    base.enabled = 1;
    base.hasRegion = 1;
    base.center = (Vec3){ 0.10f, -0.35f, -0.45f };
    base.width = 0.60f;
    base.depth = 0.30f;
    base.yaw = 0.25f;

    // Sub-1 mm position jitter and sub-0.1 deg yaw jitter MUST NOT count as changed.
    PtWinRect jitter = base;
    jitter.center.x += 0.0007f; // 0.7 mm < 1 mm
    jitter.center.y -= 0.0005f;
    jitter.center.z += 0.0008f;
    jitter.yaw += 0.06f * (float)M_PI / 180.0f; // 0.06 deg < 0.1 deg
    CHECK(ptWinRectPoseDiffers(&jitter, &base,
                               PT_WIN_STAGE_CHANGE_POS_M,
                               PT_WIN_STAGE_CHANGE_YAW_RAD) == 0);

    // Exceeding 1 mm position change MUST trigger update.
    PtWinRect posMove = base;
    posMove.center.x += 0.0015f; // 1.5 mm > 1 mm
    CHECK(ptWinRectPoseDiffers(&posMove, &base,
                               PT_WIN_STAGE_CHANGE_POS_M,
                               PT_WIN_STAGE_CHANGE_YAW_RAD) == 1);

    // Exceeding 0.1 deg yaw change MUST trigger update.
    PtWinRect yawMove = base;
    yawMove.yaw += 0.15f * (float)M_PI / 180.0f; // 0.15 deg > 0.1 deg
    CHECK(ptWinRectPoseDiffers(&yawMove, &base,
                               PT_WIN_STAGE_CHANGE_POS_M,
                               PT_WIN_STAGE_CHANGE_YAW_RAD) == 1);
}

static void test_edit_cancel_restores_start_rect_l3(void) {
    XrPosef head = makePose(0.0f, 1.0f, 0.0f, 0.0f, 0.0f);

    // 1. Existing region -> grab-move + release (updates baseRect) -> cancel:
    // must restore exact rect from when edit STARTED, not last sub-drag!
    PtWinRect orig;
    ptWinInitDefault(&orig);
    orig.enabled = 1;
    orig.hasRegion = 1;
    orig.center = (Vec3){ -0.10f, -0.32f, -0.50f };
    orig.width = 0.55f;
    orig.depth = 0.28f;
    orig.yaw = 0.20f;

    PtWinRect r = orig;
    PtWinEditState edit;
    ptWinEditInit(&edit);
    ptWinEditBegin(&edit, &r, 1, head);

    PtWinEditInput in;
    PtWinEditResult res;
    memset(&in, 0, sizeof(in));
    in.headValid = 1;
    in.headPose = head;
    in.gripValid = 1;
    in.gripPose = makePose(0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    in.gripDown = 1;
    in.gripEdge = 1;
    ptWinEditStep(&edit, &r, &in, &res);
    in.gripEdge = 0;
    in.gripPose = makePose(0.30f, -0.10f, -0.20f, 0.0f, 0.0f);
    ptWinEditStep(&edit, &r, &in, &res);
    in.gripDown = 0;
    ptWinEditStep(&edit, &r, &in, &res);
    CHECK(ptWinRectPoseDiffers(&r, &orig, 1e-3f, 1e-3f) == 1);

    // Cancel edit -> exact pre-edit rect restored!
    ptWinEditStop(&edit, &r, 0);
    CHECK(edit.mode == PT_EDIT_OFF);
    CHECK(ptWinRectPoseDiffers(&r, &orig, 1e-5f, 1e-5f) == 0);

    // 2. Starting edit from NO region (hasRegion == 0, enabled == 0) -> cancel:
    // must restore hasRegion == 0 and enabled == 0!
    PtWinRect empty;
    ptWinInitDefault(&empty);
    CHECK(empty.hasRegion == 0 && empty.enabled == 0);
    ptWinEditBegin(&edit, &empty, 1, head);
    CHECK(empty.hasRegion == 1 && empty.enabled == 1);
    ptWinEditStop(&edit, &empty, 0);
    CHECK(edit.mode == PT_EDIT_OFF);
    CHECK(empty.hasRegion == 0 && empty.enabled == 0);
}

int main(void) {
    test_rounded_rect_point_inside_and_sdf();
    test_feather_alpha();
    test_default_from_head();
    test_two_corner_placement_and_ray_plane();
    test_corner_resize_and_edit_flows();
    test_reanchor_on_recentre();
    test_stage_canonical_storage_and_reboot_persistence();
    test_alpha_blend_decision_b2();
    test_linear_light_srgb_feather_l1();
    test_post_commit_swallow_and_screen_ctrl_b3_l5();
    test_room_parallax_refresh_m_a();
    test_stage_preserved_when_stage_unavailable_l1();
    test_stage_in_local_jitter_threshold_l2();
    test_edit_cancel_restores_start_rect_l3();
    return checksDone("passthrough_window");
}
