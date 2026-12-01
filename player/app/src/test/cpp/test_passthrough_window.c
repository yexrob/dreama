// Pure-C unit tests for the world-locked passthrough window geometry,
// feather alpha, default head placement, two-corner & drag placement,
// grip-move, corner-resize, and recentre re-anchoring.

#include <math.h>
#include <string.h>

#include "check.h"
#include "xr_passthrough_window.h"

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
    ptWinRecentreSchedule(&clock, 1000, 0, dummy, 1, oldStage);

    // Before changeTime: must not fire yet
    PtWinRect rStage = r;
    CHECK(ptWinRecentreTick(&clock, 900, 1, newStage, &rStage, NULL) == 0);
    CHECK_NEAR(rStage.center.x, r.center.x, 1e-5f);

    // At changeTime: fires using stage delta and matches direct poseValid path identically!
    CHECK(ptWinRecentreTick(&clock, 1000, 1, newStage, &rStage, NULL) == 1);
    CHECK_NEAR(rStage.center.x, rCombined.center.x, 1e-4f);
    CHECK_NEAR(rStage.center.y, rCombined.center.y, 1e-4f);
    CHECK_NEAR(rStage.center.z, rCombined.center.z, 1e-4f);
    CHECK_NEAR(rStage.yaw, rCombined.yaw, 1e-4f);
    // Does not fire twice
    CHECK(ptWinRecentreTick(&clock, 1100, 1, newStage, &rStage, NULL) == 0);
}

int main(void) {
    test_rounded_rect_point_inside_and_sdf();
    test_feather_alpha();
    test_default_from_head();
    test_two_corner_placement_and_ray_plane();
    test_corner_resize_and_edit_flows();
    test_reanchor_on_recentre();
    return checksDone("passthrough_window");
}
