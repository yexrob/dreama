// Host unit tests for xr_multiscreen.c:
// - Secondary virtual screen layout for 1..12 (and 16) total screens in flat and curved modes
// - 2 deg angular gap between adjacent screens on the same row and between rows
// - Alternating right / left placement on row 0 up to ~+/-100 deg, then row above (+1), then below (-1)
// - Same physical height as primary, same sphere radius, normals facing arc center, zero 3D overlap
// - Rigid follow when primary screen moves, rotates, resizes, or curves
// - Multi-screen controller ray picking across primary and secondaries (flat & curved)
// - Gaze-proximity submission priority ordering (hovered first, then closest to head forward)

#include "check.h"
#include "xr_multiscreen.h"
#include "xr_overlay.h"
#include "xr_screen_ctrl.h"

#include <float.h>
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static Vec3 vecAdd(Vec3 a, Vec3 b) {
    return (Vec3){ a.x + b.x, a.y + b.y, a.z + b.z };
}

static float vecLen(Vec3 v) {
    return sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
}

static Vec3 vecScale(Vec3 v, float s) {
    return (Vec3){ v.x * s, v.y * s, v.z * s };
}

static XrPosef identityPose(float x, float y, float z) {
    XrPosef p;
    memset(&p, 0, sizeof(p));
    p.orientation.w = 1.0f;
    p.position.x = x;
    p.position.y = y;
    p.position.z = z;
    return p;
}

static XrPosef aimFromToward(Vec3 origin, Vec3 target) {
    Vec3 dir = vecNorm(vecSub(target, origin));
    // Build orthonormal basis where -Z = dir, +X = right, +Y = up.
    Vec3 worldUp = { 0.0f, 1.0f, 0.0f };
    if (fabsf(vecDot(dir, worldUp)) > 0.99f) {
        worldUp = (Vec3){ 0.0f, 0.0f, 1.0f };
    }
    Vec3 right = vecNorm(vecCross(dir, worldUp));
    Vec3 up = vecNorm(vecCross(right, dir));
    Vec3 back = { -dir.x, -dir.y, -dir.z };

    // Convert 3x3 rotation matrix [right, up, back] to quaternion.
    float m00 = right.x, m01 = up.x, m02 = back.x;
    float m10 = right.y, m11 = up.y, m12 = back.y;
    float m20 = right.z, m21 = up.z, m22 = back.z;
    float tr = m00 + m11 + m22;
    XrQuaternionf q;
    if (tr > 0.0f) {
        float s = sqrtf(tr + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (m21 - m12) / s;
        q.y = (m02 - m20) / s;
        q.z = (m10 - m01) / s;
    }
    else if (m00 > m11 && m00 > m22) {
        float s = sqrtf(1.0f + m00 - m11 - m22) * 2.0f;
        q.w = (m21 - m12) / s;
        q.x = 0.25f * s;
        q.y = (m01 + m10) / s;
        q.z = (m02 + m20) / s;
    }
    else if (m11 > m22) {
        float s = sqrtf(1.0f + m11 - m00 - m22) * 2.0f;
        q.w = (m02 - m20) / s;
        q.x = (m01 + m10) / s;
        q.y = 0.25f * s;
        q.z = (m12 + m21) / s;
    }
    else {
        float s = sqrtf(1.0f + m22 - m00 - m11) * 2.0f;
        q.w = (m10 - m01) / s;
        q.x = (m02 + m20) / s;
        q.y = (m12 + m21) / s;
        q.z = 0.25f * s;
    }
    XrPosef p;
    p.position.x = origin.x;
    p.position.y = origin.y;
    p.position.z = origin.z;
    p.orientation = quatNorm(q);
    return p;
}

static void screenCenterAndNormal(XrPosef pose, Vec3* outPos, Vec3* outNorm) {
    *outPos = (Vec3){ pose.position.x, pose.position.y, pose.position.z };
    *outNorm = vecNorm(quatRotate(pose.orientation, (Vec3){ 0.0f, 0.0f, 1.0f }));
}

// Verify geometric invariants for any placed layout of totalScreens = 1 + extraCount.
static void verifyLayoutInvariants(XrPosef primaryPose, float primaryW, float primaryH,
                                   float arcR, float cylR, int curved,
                                   const XrMultiScreenPlacement* pl, int placed,
                                   float primaryHalfAzDeg) {
    Vec3 pPos = { primaryPose.position.x, primaryPose.position.y, primaryPose.position.z };
    Vec3 arcCenter = vecAdd(pPos, quatRotate(primaryPose.orientation, (Vec3){ 0.0f, 0.0f, arcR }));

    for (int i = 0; i < placed; i++) {
        const XrMultiScreenPlacement* a = &pl[i];
        // Same physical height as primary
        CHECK_NEAR(a->height, primaryH, 1e-4f);
        CHECK(a->width > 0.1f);
        CHECK(a->curved == (curved && cylR > 0.05f ? 1 : 0));
        if (a->curved) {
            CHECK_NEAR(a->radius, cylR, 1e-4f);
        }

        // Lies on exact sphere of radius arcR centered at arcCenter
        Vec3 posA, normA;
        screenCenterAndNormal(a->pose, &posA, &normA);
        Vec3 toCenter = vecSub(arcCenter, posA);
        float dist = vecLen(toCenter);
        CHECK_NEAR(dist, arcR, 1e-3f);

        // Local +Z normal faces the arc center
        Vec3 unitToCenter = vecScale(toCenter, 1.0f / dist);
        CHECK(vecDot(normA, unitToCenter) > 0.9995f);

        // No horizontal overlap with primary on row 0 (must clear primary + >= 2 deg gap)
        if (a->row == 0) {
            float sepFromPrimary = fabsf(a->azDeg) - (primaryHalfAzDeg + a->halfAzDeg);
            CHECK(sepFromPrimary >= XR_MULTI_SCREEN_GAP_DEG - 0.05f);
        }
        else {
            // Vertical separation from primary must be >= 2 deg gap
            float sepEl = fabsf(a->elDeg) - (2.0f * a->halfElDeg);
            CHECK(sepEl >= XR_MULTI_SCREEN_GAP_DEG - 0.05f);
        }

        // Pairwise non-overlap across all secondary screens
        for (int j = i + 1; j < placed; j++) {
            const XrMultiScreenPlacement* b = &pl[j];
            if (a->row == b->row) {
                // Same row: angular separation >= 2 deg gap (handling wrap around +/-180 deg)
                float dAz = fabsf(a->azDeg - b->azDeg);
                if (dAz > 180.0f) {
                    dAz = 360.0f - dAz;
                }
                float minSep = a->halfAzDeg + b->halfAzDeg + XR_MULTI_SCREEN_GAP_DEG - 0.05f;
                CHECK(dAz >= minSep);
            }
            else {
                // Different rows: vertical slabs strictly disjoint with >= 2 deg gap
                float dEl = fabsf(a->elDeg - b->elDeg);
                float minElSep = a->halfElDeg + b->halfElDeg + XR_MULTI_SCREEN_GAP_DEG - 0.05f;
                CHECK(dEl >= minElSep);
            }
        }
    }
}

static void testLayouts1To12And16Screens(void) {
    const float fovs[4] = { 35.0f, 50.0f, 55.0f, 70.0f };
    const float arcR = 3.0f;
    const float aspect = 16.0f / 9.0f;
    XrPosef primary = identityPose(0.0f, 0.0f, -arcR);

    for (int f = 0; f < 4; f++) {
        for (int curved = 0; curved <= 1; curved++) {
            float primaryW = 0.0f, cylR = 0.0f;
            float curve = curved ? 0.50f : 0.0f;
            screenPlacementForFov(fovs[f], arcR, curve, curved, &primaryW, &cylR);
            float primaryH = primaryW / aspect;
            float primaryHalfAzDeg = atanf((primaryW * 0.5f) / arcR) * (float)(180.0 / M_PI);
            if (curved && cylR > 0.05f) {
                float ht = cylinderAngle(primaryW, cylR) * 0.5f;
                float xc = cylR * sinf(ht);
                float zc = arcR - cylR * (1.0f - cosf(ht));
                float ch = atan2f(xc, zc) * (float)(180.0 / M_PI);
                if (ch > primaryHalfAzDeg) primaryHalfAzDeg = ch;
            }

            // Test every total screen count from 1..12 and max 16 (15 extra).
            int countsToTest[13] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 16 };
            for (int c = 0; c < 13; c++) {
                int total = countsToTest[c];
                int extraCount = total - 1;
                XrMultiScreenDesc descs[XR_MAX_EXTRA_SCREENS];
                for (int i = 0; i < extraCount; i++) {
                    descs[i].screenIndex = i + 1;
                    descs[i].aspect = aspect;
                }
                XrMultiScreenPlacement pl[XR_MAX_EXTRA_SCREENS];
                int placed = xrMultiScreenComputeLayout(
                        primary, primaryW, primaryH, arcR, cylR, curved,
                        descs, extraCount, pl, XR_MAX_EXTRA_SCREENS);
                if (fovs[f] <= 55.0f && total <= 12) {
                    // Standard desktop FOVs (35..55 deg) fit all 1..12 screens on the same radius.
                    CHECK(placed == extraCount);
                }
                else if (fovs[f] <= 50.0f) {
                    // Default 50 deg and narrow 35 deg fit the entire 16-screen budget cleanly.
                    CHECK(placed == extraCount);
                }
                else {
                    // Giant 70 deg screens cap naturally once the full 360 deg sphere saturates (~9 total).
                    int minExpected = extraCount < 8 ? extraCount : 8;
                    CHECK(placed >= minExpected);
                }
                verifyLayoutInvariants(primary, primaryW, primaryH, arcR, cylR, curved,
                                       pl, placed, primaryHalfAzDeg);

                // For total >= 3: screen 2 (index 1) must be right of primary, screen 3 (index 2) left.
                if (placed >= 1) {
                    CHECK(pl[0].screenIndex == 1);
                    CHECK(pl[0].row == 0);
                    CHECK(pl[0].azDeg > 0.0f);
                    CHECK_NEAR(pl[0].azDeg - pl[0].halfAzDeg - primaryHalfAzDeg,
                               XR_MULTI_SCREEN_GAP_DEG, 0.05f);
                }
                if (placed >= 2) {
                    CHECK(pl[1].screenIndex == 2);
                    CHECK(pl[1].row == 0);
                    CHECK(pl[1].azDeg < 0.0f);
                    CHECK_NEAR((-pl[1].azDeg) - pl[1].halfAzDeg - primaryHalfAzDeg,
                               XR_MULTI_SCREEN_GAP_DEG, 0.05f);
                }
            }
        }
    }
}

static void testRowWrapOrderPast100Deg(void) {
    // At 50 deg primary FOV, each screen is ~50 deg wide -> row 0 fits primary (0) +
    // screen 1 (+52 deg, outer ~77 deg) + screen 2 (-52 deg, outer ~77 deg).
    // Next candidate on row 0 would have outer edge ~129 deg > 100 deg -> wraps to row +1 (above),
    // then row -1 (below) once row +1 exceeds +/-100 deg!
    float arcR = 3.0f;
    float aspect = 16.0f / 9.0f;
    float primaryW = 0.0f, cylR = 0.0f;
    screenPlacementForFov(50.0f, arcR, 0.0f, 0, &primaryW, &cylR);
    float primaryH = primaryW / aspect;
    XrPosef primary = identityPose(0.0f, 0.0f, -arcR);

    XrMultiScreenDesc descs[11];
    for (int i = 0; i < 11; i++) {
        descs[i].screenIndex = i + 1;
        descs[i].aspect = aspect;
    }
    XrMultiScreenPlacement pl[11];
    int placed = xrMultiScreenComputeLayout(primary, primaryW, primaryH, arcR, 0.0f, 0,
                                            descs, 11, pl, 11);
    CHECK(placed == 11);

    // First 2 extras fill row 0 right/left within +/-100 deg.
    CHECK(pl[0].row == 0 && pl[0].azDeg > 0.0f);
    CHECK(pl[1].row == 0 && pl[1].azDeg < 0.0f);

    // Next screen starts row +1 (above, centered at az=0 deg).
    CHECK(pl[2].row == 1);
    CHECK_NEAR(pl[2].azDeg, 0.0f, 0.05f);
    CHECK(pl[2].elDeg > 0.0f);

    // Row +1 fills right then left within +/-100 deg before row -1 (below) begins.
    int firstBelow = -1;
    int aboveCountBeforeBelow = 0;
    for (int i = 2; i < placed; i++) {
        if (pl[i].row == -1) {
            firstBelow = i;
            break;
        }
        if (pl[i].row == 1) {
            aboveCountBeforeBelow++;
        }
    }
    CHECK(aboveCountBeforeBelow >= 3); // center + right + left on row +1
    CHECK(firstBelow >= 5);
    CHECK_NEAR(pl[firstBelow].azDeg, 0.0f, 0.05f);
    CHECK(pl[firstBelow].elDeg < 0.0f);
}

static void testFollowPrimaryTransformAndSorting(void) {
    float arcR = 2.6f;
    float primaryW = 2.4f;
    float primaryH = 1.35f;

    // Reference layout at canonical origin
    XrPosef refPrimary = identityPose(0.0f, 0.0f, -arcR);
    // Out-of-order descriptors must still sort deterministically by screenIndex.
    XrMultiScreenDesc descs[4] = {
        { 4, 16.0f / 9.0f },
        { 2, 16.0f / 10.0f },
        { 1, 16.0f / 9.0f },
        { 3, 21.0f / 9.0f }
    };
    XrMultiScreenPlacement refPl[4];
    CHECK(xrMultiScreenComputeLayout(refPrimary, primaryW, primaryH, arcR, 0.0f, 0,
                                     descs, 4, refPl, 4) == 4);
    for (int i = 0; i < 4; i++) {
        CHECK(refPl[i].screenIndex == i + 1);
    }

    // Apply an arbitrary rigid move + rotation (yaw +40 deg, pitch -12 deg, translated)
    XrQuaternionf qMove = quatNorm(quatMul(
            axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, 40.0f * (float)(M_PI / 180.0)),
            axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, -12.0f * (float)(M_PI / 180.0))));
    Vec3 shift = { 1.25f, 0.85f, -0.60f };
    XrPosef movedPrimary;
    Vec3 basePos = { refPrimary.position.x, refPrimary.position.y, refPrimary.position.z };
    Vec3 rotBase = vecAdd(quatRotate(qMove, basePos), shift);
    movedPrimary.position.x = rotBase.x;
    movedPrimary.position.y = rotBase.y;
    movedPrimary.position.z = rotBase.z;
    movedPrimary.orientation = qMove;

    XrMultiScreenPlacement movedPl[4];
    CHECK(xrMultiScreenComputeLayout(movedPrimary, primaryW, primaryH, arcR, 0.0f, 0,
                                     descs, 4, movedPl, 4) == 4);

    // Every secondary screen's pose must equal qMove * refPos + shift and qMove * refOri!
    for (int i = 0; i < 4; i++) {
        Vec3 rp = { refPl[i].pose.position.x, refPl[i].pose.position.y, refPl[i].pose.position.z };
        Vec3 expectedP = vecAdd(quatRotate(qMove, rp), shift);
        CHECK_NEAR(movedPl[i].pose.position.x, expectedP.x, 1e-4f);
        CHECK_NEAR(movedPl[i].pose.position.y, expectedP.y, 1e-4f);
        CHECK_NEAR(movedPl[i].pose.position.z, expectedP.z, 1e-4f);

        XrQuaternionf expectedQ = quatNorm(quatMul(qMove, refPl[i].pose.orientation));
        float qDot = fabsf(movedPl[i].pose.orientation.x * expectedQ.x
                           + movedPl[i].pose.orientation.y * expectedQ.y
                           + movedPl[i].pose.orientation.z * expectedQ.z
                           + movedPl[i].pose.orientation.w * expectedQ.w);
        CHECK_NEAR(qDot, 1.0f, 1e-4f);
    }

    // Resizing primary scales all secondaries proportionally with exact height match.
    XrMultiScreenPlacement bigPl[4];
    CHECK(xrMultiScreenComputeLayout(refPrimary, primaryW * 1.4f, primaryH * 1.4f, arcR, 0.0f, 0,
                                     descs, 4, bigPl, 4) == 4);
    for (int i = 0; i < 4; i++) {
        CHECK_NEAR(bigPl[i].height, primaryH * 1.4f, 1e-4f);
        CHECK_NEAR(bigPl[i].width, refPl[i].width * 1.4f, 1e-4f);
    }
}

static void testMultiScreenRayPickingFlatAndCurved(void) {
    float arcR = 3.0f;
    float aspect = 16.0f / 9.0f;
    XrPosef primary = identityPose(0.0f, 0.0f, -arcR);
    Vec3 origin = { 0.0f, 0.0f, 0.0f };

    for (int curved = 0; curved <= 1; curved++) {
        float primaryW = 0.0f, cylR = 0.0f;
        screenPlacementForFov(45.0f, arcR, curved ? 0.55f : 0.0f, curved, &primaryW, &cylR);
        float primaryH = primaryW / aspect;

        XrMultiScreenDesc descs[11];
        for (int i = 0; i < 11; i++) {
            descs[i].screenIndex = i + 1;
            descs[i].aspect = aspect;
        }
        XrMultiScreenPlacement pl[11];
        int placed = xrMultiScreenComputeLayout(primary, primaryW, primaryH, arcR, cylR, curved,
                                                descs, 11, pl, 11);
        CHECK(placed == 11);

        // Aim at primary center and sample points
        const float testUV[3][2] = { { 0.5f, 0.5f }, { 0.25f, 0.30f }, { 0.78f, 0.72f } };
        for (int s = 0; s < 3; s++) {
            Vec3 target = screenPoint(testUV[s][0], testUV[s][1], primary, primaryW, primaryH,
                                      cylR, curved);
            XrPosef aim = aimFromToward(origin, target);
            int hitIdx = -1;
            float hu = -1.0f, hv = -1.0f;
            CHECK(xrMultiScreenPick(aim, primary, primaryW, primaryH, cylR, curved,
                                    pl, placed, &hitIdx, &hu, &hv) == 1);
            CHECK(hitIdx == 0);
            CHECK_NEAR(hu, testUV[s][0], 1e-3f);
            CHECK_NEAR(hv, testUV[s][1], 1e-3f);
        }

        // Aim at EVERY secondary screen (1..11) at center and off-center UV points
        for (int i = 0; i < placed; i++) {
            for (int s = 0; s < 3; s++) {
                Vec3 target = screenPoint(testUV[s][0], testUV[s][1],
                                          pl[i].pose, pl[i].width, pl[i].height,
                                          pl[i].radius, pl[i].curved);
                XrPosef aim = aimFromToward(origin, target);
                int hitIdx = -1;
                float hu = -1.0f, hv = -1.0f;
                CHECK(xrMultiScreenPick(aim, primary, primaryW, primaryH, cylR, curved,
                                        pl, placed, &hitIdx, &hu, &hv) == 1);
                CHECK(hitIdx == pl[i].screenIndex);
                CHECK_NEAR(hu, testUV[s][0], 1e-3f);
                CHECK_NEAR(hv, testUV[s][1], 1e-3f);
            }
        }

        // Aim squarely into the 2 deg gap between primary and screen 1 -> must miss (return 0)
        float primaryRightAz = (pl[0].azDeg - pl[0].halfAzDeg) - XR_MULTI_SCREEN_GAP_DEG * 0.5f;
        float gapRad = primaryRightAz * (float)(M_PI / 180.0);
        Vec3 gapPt = { sinf(gapRad) * arcR, 0.0f, -cosf(gapRad) * arcR };
        XrPosef gapAim = aimFromToward(origin, gapPt);
        int hitIdx = -1;
        float hu = 0.0f, hv = 0.0f;
        CHECK(xrMultiScreenPick(gapAim, primary, primaryW, primaryH, cylR, curved,
                                pl, placed, &hitIdx, &hu, &hv) == 0);
    }
}

static void testGazePrioritySorting(void) {
    float arcR = 3.0f;
    float primaryW = 2.4f;
    float primaryH = 1.35f;
    XrPosef primary = identityPose(0.0f, 0.0f, -arcR);
    XrMultiScreenDesc descs[5];
    for (int i = 0; i < 5; i++) {
        descs[i].screenIndex = i + 1;
        descs[i].aspect = 16.0f / 9.0f;
    }
    XrMultiScreenPlacement pl[5];
    int placed = xrMultiScreenComputeLayout(primary, primaryW, primaryH, arcR, 0.0f, 0,
                                            descs, 5, pl, 5);
    CHECK(placed == 5);

    // Looking right (+X, -Z): screen 1 (+az right on row 0) should beat screen 2 (-az left on row 0).
    Vec3 headPos = { 0.0f, 0.0f, 0.0f };
    Vec3 lookRight = vecNorm((Vec3){ 0.85f, 0.0f, -0.52f });
    int order[5];
    xrMultiScreenSortPriority(headPos, lookRight, -1, pl, placed, order);
    CHECK(pl[order[0]].azDeg > 0.0f);

    // Even while looking right, if user's pointer hovers screen 2 (on the left), screen 2 ranks #1.
    xrMultiScreenSortPriority(headPos, lookRight, 2, pl, placed, order);
    CHECK(pl[order[0]].screenIndex == 2);
}

static void testDropPreservesScreenIndexSidesAndLeavesGaps(void) {
    // M5: Layout derives side and row strictly from screenIndex, so dropping screen 1 (right)
    // leaves a gap on the right while screen 2 stays on the left and screens 3..5 keep their
    // exact original row, azimuth, elevation, and 3D pose (matching macOS display arrangement).
    float arcR = 3.0f;
    float primaryW = 0.0f, cylR = 0.0f;
    screenPlacementForFov(50.0f, arcR, 0.0f, 0, &primaryW, &cylR);
    // Deliberately use 16:10 MacBook primary with 16:9 virtual secondary screens.
    float primaryH = primaryW / (16.0f / 10.0f);
    XrPosef primary = identityPose(0.0f, 0.0f, -arcR);

    XrMultiScreenDesc full[5];
    for (int i = 0; i < 5; i++) {
        full[i].screenIndex = i + 1;
        full[i].aspect = 16.0f / 9.0f;
    }
    XrMultiScreenPlacement fullPl[5];
    CHECK(xrMultiScreenComputeLayout(primary, primaryW, primaryH, arcR, 0.0f, 0,
                                     full, 5, fullPl, 5) == 5);
    CHECK(fullPl[0].screenIndex == 1 && fullPl[0].row == 0 && fullPl[0].azDeg > 0.0f);
    CHECK(fullPl[1].screenIndex == 2 && fullPl[1].row == 0 && fullPl[1].azDeg < 0.0f);
    CHECK(fullPl[2].screenIndex == 3 && fullPl[2].row == 1);

    // Drop screen 1 (right) -> remaining {2, 3, 4, 5} must NOT shift or swap sides!
    XrMultiScreenDesc afterDrop1[4] = {
        { 2, 16.0f / 9.0f },
        { 3, 16.0f / 9.0f },
        { 4, 16.0f / 9.0f },
        { 5, 16.0f / 9.0f }
    };
    XrMultiScreenPlacement drop1Pl[4];
    CHECK(xrMultiScreenComputeLayout(primary, primaryW, primaryH, arcR, 0.0f, 0,
                                     afterDrop1, 4, drop1Pl, 4) == 4);
    for (int i = 0; i < 4; i++) {
        const XrMultiScreenPlacement* orig = &fullPl[i + 1];
        const XrMultiScreenPlacement* now = &drop1Pl[i];
        CHECK(now->screenIndex == orig->screenIndex);
        CHECK(now->row == orig->row);
        CHECK_NEAR(now->azDeg, orig->azDeg, 1e-4f);
        CHECK_NEAR(now->elDeg, orig->elDeg, 1e-4f);
        CHECK_NEAR(now->pose.position.x, orig->pose.position.x, 1e-4f);
        CHECK_NEAR(now->pose.position.y, orig->pose.position.y, 1e-4f);
        CHECK_NEAR(now->pose.position.z, orig->pose.position.z, 1e-4f);
    }
    // Screen 2 specifically stays on the LEFT (negative azimuth) even when alone in row 0!
    CHECK(drop1Pl[0].screenIndex == 2 && drop1Pl[0].row == 0 && drop1Pl[0].azDeg < 0.0f);

    // Drop screens 1 and 3 -> remaining {2, 4, 5} still keep their exact original slots.
    XrMultiScreenDesc afterDrop13[3] = {
        { 5, 16.0f / 9.0f },
        { 2, 16.0f / 9.0f },
        { 4, 16.0f / 9.0f }
    };
    XrMultiScreenPlacement drop13Pl[3];
    CHECK(xrMultiScreenComputeLayout(primary, primaryW, primaryH, arcR, 0.0f, 0,
                                     afterDrop13, 3, drop13Pl, 3) == 3);
    int expectedIndices[3] = { 2, 4, 5 };
    for (int i = 0; i < 3; i++) {
        const XrMultiScreenPlacement* orig = &fullPl[expectedIndices[i] - 1];
        const XrMultiScreenPlacement* now = &drop13Pl[i];
        CHECK(now->screenIndex == orig->screenIndex);
        CHECK(now->row == orig->row);
        CHECK_NEAR(now->azDeg, orig->azDeg, 1e-4f);
        CHECK_NEAR(now->elDeg, orig->elDeg, 1e-4f);
    }

    // Duplicate screenIndex entries must be deduplicated cleanly.
    XrMultiScreenDesc dupes[3] = {
        { 2, 16.0f / 9.0f },
        { 2, 16.0f / 9.0f },
        { 0, 16.0f / 9.0f }
    };
    XrMultiScreenPlacement dupePl[3];
    CHECK(xrMultiScreenComputeLayout(primary, primaryW, primaryH, arcR, 0.0f, 0,
                                     dupes, 3, dupePl, 3) == 1);
    CHECK(dupePl[0].screenIndex == 2 && dupePl[0].azDeg < 0.0f);
}

static void testExtraScreenDimClamp(void) {
    CHECK(xrMultiScreenClampDim(-100) == 0);
    CHECK(xrMultiScreenClampDim(0) == 0);
    CHECK(xrMultiScreenClampDim(1920) == 1920);
    CHECK(xrMultiScreenClampDim(4096) == 4096);
    CHECK(xrMultiScreenClampDim(8192) == XR_MAX_EXTRA_SCREEN_DIM);
    CHECK(xrMultiScreenClampDim(65535) == XR_MAX_EXTRA_SCREEN_DIM);
}

static XrMultiScreenOverride makeOverride(XrPosef pose, float width, float radius,
                                          float panelCurve, Vec3 faceRef) {
    XrMultiScreenOverride ov;
    memset(&ov, 0, sizeof(ov));
    ov.placed = 1;
    ov.pose = pose;
    ov.width = width;
    ov.radius = radius;
    ov.panelCurve = panelCurve;
    ov.placedDistM = screenPlacedDistanceFromOrigin(pose);
    ov.nominalWidthM = width;
    ov.faceRef = faceRef;
    ov.hasExplicitPitch = 1;
    return ov;
}

static void testPerScreenPlacementStore(void) {
    XrMultiScreenPlacementStore store;
    xrMultiScreenStoreInit(&store);
    CHECK(xrMultiScreenStorePlacedCount(&store) == 0);
    CHECK(xrMultiScreenStoreIsPlaced(&store, 1) == 0);
    CHECK(xrMultiScreenStoreFind(&store, 1) == NULL);

    Vec3 origin = { 0.0f, 0.0f, 0.0f };
    XrMultiScreenOverride ov1 = makeOverride(identityPose(1.5f, 0.4f, -2.2f), 2.1f, 0.0f, 0.0f, origin);
    XrMultiScreenOverride ov3 = makeOverride(identityPose(-1.8f, -0.3f, -2.5f), 2.6f, 0.0f, 0.0f, origin);
    CHECK(xrMultiScreenStoreSetPlaced(&store, 1, &ov1) != NULL);
    CHECK(xrMultiScreenStoreSetPlaced(&store, 3, &ov3) != NULL);
    CHECK(xrMultiScreenStorePlacedCount(&store) == 2);
    CHECK(xrMultiScreenStoreIsPlaced(&store, 1) == 1);
    CHECK(xrMultiScreenStoreIsPlaced(&store, 2) == 0);
    CHECK(xrMultiScreenStoreIsPlaced(&store, 3) == 1);

    // Updating an existing screenIndex overwrites in place without duplicating.
    ov1.width = 2.8f;
    CHECK(xrMultiScreenStoreSetPlaced(&store, 1, &ov1) != NULL);
    CHECK(xrMultiScreenStorePlacedCount(&store) == 2);
    const XrMultiScreenOverride* f1 = xrMultiScreenStoreFind(&store, 1);
    CHECK(f1 != NULL);
    CHECK_NEAR(f1->width, 2.8f, 1e-4f);

    // Clearing one entry leaves others intact; clearAll resets all.
    xrMultiScreenStoreClear(&store, 1);
    CHECK(xrMultiScreenStoreIsPlaced(&store, 1) == 0);
    CHECK(xrMultiScreenStoreIsPlaced(&store, 3) == 1);
    CHECK(xrMultiScreenStorePlacedCount(&store) == 1);

    xrMultiScreenStoreClearAll(&store);
    CHECK(xrMultiScreenStorePlacedCount(&store) == 0);
    CHECK(xrMultiScreenStoreFind(&store, 3) == NULL);
}

static void testAutoVsPlacedLayoutAndCurvatureFollow(void) {
    float arcR = 3.0f;
    float aspect = 16.0f / 9.0f;
    float primaryW = 0.0f, cylR = 0.0f;
    screenPlacementForFov(50.0f, arcR, 0.0f, 0, &primaryW, &cylR);
    float primaryH = primaryW / aspect;
    XrPosef primary0 = identityPose(0.0f, 0.0f, -arcR);
    Vec3 origin = { 0.0f, 0.0f, 0.0f };

    XrMultiScreenDesc descs[3] = {
        { 1, aspect },
        { 2, aspect },
        { 3, aspect }
    };

    // Baseline auto layout for all 3 screens
    XrMultiScreenPlacement autoPl[3];
    CHECK(xrMultiScreenComputeLayoutWithOverrides(
            primary0, primaryW, primaryH, arcR, 0.0f, 0, 0.0f, 1, origin,
            descs, 3, NULL, autoPl, 3) == 3);
    CHECK(autoPl[0].placed == 0 && autoPl[1].placed == 0 && autoPl[2].placed == 0);

    // Place screen 1 freely above-right and closer; leave screens 2 & 3 on auto arc.
    XrMultiScreenPlacementStore store;
    xrMultiScreenStoreInit(&store);
    XrPosef custom1 = identityPose(1.6f, 0.9f, -1.8f);
    custom1.orientation = screenOrientFaceViewer(
            (Vec3){ custom1.position.x, custom1.position.y, custom1.position.z }, origin, 0.0f);
    XrMultiScreenOverride ov1 = makeOverride(custom1, 1.9f, 0.0f, 0.0f, origin);
    xrMultiScreenStoreSetPlaced(&store, 1, &ov1);

    XrMultiScreenPlacement mixedPl[3];
    CHECK(xrMultiScreenComputeLayoutWithOverrides(
            primary0, primaryW, primaryH, arcR, 0.0f, 0, 0.0f, 1, origin,
            descs, 3, &store, mixedPl, 3) == 3);

    // Screen 1 uses its world-locked placed pose; screens 2 & 3 keep their exact canonical auto slots!
    CHECK(mixedPl[0].screenIndex == 1 && mixedPl[0].placed == 1);
    CHECK_NEAR(mixedPl[0].pose.position.x, 1.6f, 1e-4f);
    CHECK_NEAR(mixedPl[0].pose.position.y, 0.9f, 1e-4f);
    CHECK_NEAR(mixedPl[0].pose.position.z, -1.8f, 1e-4f);
    CHECK_NEAR(mixedPl[0].width, 1.9f, 1e-4f);
    CHECK_NEAR(mixedPl[0].height, 1.9f / aspect, 1e-4f);
    // Relative direction of placed screen 1 is right (+az) and above (+el) primary.
    CHECK(mixedPl[0].azDeg > 30.0f && mixedPl[0].azDeg < 55.0f);
    CHECK(mixedPl[0].elDeg > 15.0f && mixedPl[0].elDeg < 35.0f);

    // Auto screens 2 & 3 keep exact canonical auto slots (gap allowed for screen 1).
    for (int i = 1; i <= 2; i++) {
        CHECK(mixedPl[i].placed == 0);
        CHECK(mixedPl[i].screenIndex == autoPl[i].screenIndex);
        CHECK_NEAR(mixedPl[i].pose.position.x, autoPl[i].pose.position.x, 1e-4f);
        CHECK_NEAR(mixedPl[i].pose.position.y, autoPl[i].pose.position.y, 1e-4f);
        CHECK_NEAR(mixedPl[i].pose.position.z, autoPl[i].pose.position.z, 1e-4f);
    }

    // Move & rotate primary -> ONLY auto screens (2 & 3) move; placed screen 1 stays world-locked!
    XrPosef movedPrimary = identityPose(-1.2f, 0.5f, -2.5f);
    movedPrimary.orientation = quatNorm(axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, 0.4f));
    XrMultiScreenPlacement afterMove[3];
    CHECK(xrMultiScreenComputeLayoutWithOverrides(
            movedPrimary, primaryW, primaryH, arcR, 0.0f, 0, 0.0f, 1, origin,
            descs, 3, &store, afterMove, 3) == 3);
    CHECK_NEAR(afterMove[0].pose.position.x, 1.6f, 1e-4f);
    CHECK_NEAR(afterMove[0].pose.position.y, 0.9f, 1e-4f);
    CHECK_NEAR(afterMove[0].pose.position.z, -1.8f, 1e-4f);
    CHECK(fabsf(afterMove[1].pose.position.x - mixedPl[1].pose.position.x) > 0.3f);
    CHECK(fabsf(afterMove[2].pose.position.x - mixedPl[2].pose.position.x) > 0.3f);

    // Turning primary curvature ON makes placed screen 1 curved too (preserving angular FOV).
    float curvedW = 0.0f, curvedR = 0.0f;
    screenPlacementForLocal(50.0f, arcR, 0.60f, 1, &curvedW, &curvedR);
    XrMultiScreenPlacement curvedPl[3];
    CHECK(xrMultiScreenComputeLayoutWithOverrides(
            primary0, curvedW, curvedW / aspect, arcR, curvedR, 1, 0.60f, 1, origin,
            descs, 3, &store, curvedPl, 3) == 3);
    CHECK(curvedPl[0].placed == 1 && curvedPl[0].curved == 1);
    CHECK(curvedPl[0].radius > 1.0f);
    float flatFov1 = screenFovFromPlacement(1.9f, ov1.placedDistM, 0.0f, 0);
    float curvedFov1 = screenFovFromPlacement(curvedPl[0].width, ov1.placedDistM,
                                              curvedPl[0].radius, 1);
    CHECK_NEAR(curvedFov1, flatFov1, 0.5f);

    // Shrinking active count to 1 extra screen and growing back to 3 restores screen 1's placement!
    XrMultiScreenDesc shrinkDesc[1] = { { 2, aspect } };
    XrMultiScreenPlacement shrinkPl[1];
    CHECK(xrMultiScreenComputeLayoutWithOverrides(
            primary0, primaryW, primaryH, arcR, 0.0f, 0, 0.0f, 1, origin,
            shrinkDesc, 1, &store, shrinkPl, 1) == 1);
    CHECK(shrinkPl[0].screenIndex == 2 && shrinkPl[0].placed == 0);
    CHECK(xrMultiScreenStoreIsPlaced(&store, 1) == 1); // still kept in store!

    XrMultiScreenPlacement regrownPl[3];
    CHECK(xrMultiScreenComputeLayoutWithOverrides(
            primary0, primaryW, primaryH, arcR, 0.0f, 0, 0.0f, 1, origin,
            descs, 3, &store, regrownPl, 3) == 3);
    CHECK(regrownPl[0].screenIndex == 1 && regrownPl[0].placed == 1);
    CHECK_NEAR(regrownPl[0].pose.position.x, 1.6f, 1e-4f);

    // Centi-degree clamping & quantization
    int16_t azC = 0, elC = 0;
    xrMultiScreenAnglesToCentiDeg(45.256f, -12.344f, &azC, &elC);
    CHECK(azC == 4526);
    CHECK(elC == -1234);
    xrMultiScreenAnglesToCentiDeg(200.0f, 120.0f, &azC, &elC);
    CHECK(azC == -16000);
    CHECK(elC == 9000);
}

static void testRecentreKeepsPlacedScreensRelativeToViewerAndPrimary(void) {
    Vec3 origin = { 0.0f, 0.0f, 0.0f };

    // Case 1: Primary turned 35 deg left of -Z at 3 m, height +0.2 m;
    // Screen 1 placed 40 deg right of primary (+5 deg from -Z) at 2.4 m, height +0.6 m;
    // Screen 2 placed 35 deg left of primary (-70 deg from -Z) at 3.5 m, height -0.3 m.
    float pAngle = 35.0f * (float)(M_PI / 180.0);
    XrPosef oldPrimary = identityPose(-3.0f * sinf(pAngle), 0.2f, -3.0f * cosf(pAngle));
    oldPrimary.orientation = screenOrientFaceViewer(
            (Vec3){ oldPrimary.position.x, oldPrimary.position.y, oldPrimary.position.z }, origin, 0.0f);

    float s1Angle = -5.0f * (float)(M_PI / 180.0); // 5 deg right of -Z
    XrPosef s1Pose = identityPose(-2.4f * sinf(s1Angle), 0.6f, -2.4f * cosf(s1Angle));
    s1Pose.orientation = screenOrientFaceViewer(
            (Vec3){ s1Pose.position.x, s1Pose.position.y, s1Pose.position.z }, origin, 0.0f);

    float s2Angle = 70.0f * (float)(M_PI / 180.0); // 70 deg left of -Z
    XrPosef s2Pose = identityPose(-3.5f * sinf(s2Angle), -0.3f, -3.5f * cosf(s2Angle));
    s2Pose.orientation = screenOrientFaceViewer(
            (Vec3){ s2Pose.position.x, s2Pose.position.y, s2Pose.position.z }, origin, 0.0f);

    float az1Before = 0.0f, el1Before = 0.0f;
    float az2Before = 0.0f, el2Before = 0.0f;
    xrMultiScreenRelativeAngles(oldPrimary, origin, s1Pose, &az1Before, &el1Before);
    xrMultiScreenRelativeAngles(oldPrimary, origin, s2Pose, &az2Before, &el2Before);

    XrMultiScreenPlacementStore store;
    xrMultiScreenStoreInit(&store);
    XrMultiScreenOverride ov1 = makeOverride(s1Pose, 2.0f, 0.0f, 0.0f, origin);
    XrMultiScreenOverride ov2 = makeOverride(s2Pose, 2.8f, 0.0f, 0.0f, origin);
    xrMultiScreenStoreSetPlaced(&store, 1, &ov1);
    xrMultiScreenStoreSetPlaced(&store, 2, &ov2);

    // Recentre primary and placed extra screens together
    XrPosef newPrimary = screenRecentrePoseFrom(oldPrimary, 1, origin);
    xrMultiScreenRecentrePlaced(&store, oldPrimary, 1);

    const XrMultiScreenOverride* r1 = xrMultiScreenStoreFind(&store, 1);
    const XrMultiScreenOverride* r2 = xrMultiScreenStoreFind(&store, 2);
    CHECK(r1 != NULL && r2 != NULL);

    // Distances and heights are strictly preserved
    CHECK_NEAR(screenPlacedDistanceFromOrigin(r1->pose),
               screenPlacedDistanceFromOrigin(s1Pose), 1e-3f);
    CHECK_NEAR(r1->pose.position.y, 0.6f, 1e-4f);
    CHECK_NEAR(screenPlacedDistanceFromOrigin(r2->pose),
               screenPlacedDistanceFromOrigin(s2Pose), 1e-3f);
    CHECK_NEAR(r2->pose.position.y, -0.3f, 1e-4f);

    // Relative azimuth & elevation vs primary are strictly preserved (no pile-up!)
    float az1After = 0.0f, el1After = 0.0f;
    float az2After = 0.0f, el2After = 0.0f;
    xrMultiScreenRelativeAngles(newPrimary, origin, r1->pose, &az1After, &el1After);
    xrMultiScreenRelativeAngles(newPrimary, origin, r2->pose, &az2After, &el2After);
    CHECK_NEAR(az1After, az1Before, 0.1f);
    CHECK_NEAR(el1After, el1Before, 0.1f);
    CHECK_NEAR(az2After, az2Before, 0.1f);
    CHECK_NEAR(el2After, el2Before, 0.1f);

    // Both placed screens still face the viewer (origin) with zero roll!
    CHECK_NEAR(screenPoseRoll(r1->pose.orientation), 0.0f, 1e-3f);
    CHECK_NEAR(screenPoseRoll(r2->pose.orientation), 0.0f, 1e-3f);
    Vec3 p1, n1, p2, n2;
    screenCenterAndNormal(r1->pose, &p1, &n1);
    screenCenterAndNormal(r2->pose, &p2, &n2);
    CHECK(vecDot(n1, vecNorm(vecSub(origin, p1))) > 0.999f);
    CHECK(vecDot(n2, vecNorm(vecSub(origin, p2))) > 0.999f);
}

static void testPickingWithOverlapAndHandles(void) {
    Vec3 origin = { 0.0f, 0.0f, 0.0f };
    float w = 2.0f;
    float h = 1.125f; // 16:9
    XrPosef primary = identityPose(0.0f, 0.0f, -3.0f);

    // Screen 1 overlaps directly in FRONT of primary at z = -2.0 m.
    // Screen 2 overlaps directly BEHIND primary at z = -4.2 m.
    XrMultiScreenPlacement extras[2];
    memset(extras, 0, sizeof(extras));
    extras[0].screenIndex = 1;
    extras[0].pose = identityPose(0.0f, 0.0f, -2.0f);
    extras[0].width = w;
    extras[0].height = h;
    extras[0].placed = 1;

    extras[1].screenIndex = 2;
    extras[1].pose = identityPose(0.0f, 0.0f, -4.2f);
    extras[1].width = w;
    extras[1].height = h;
    extras[1].placed = 1;

    // 1. Ray dead center hits nearest overlapping screen (screen 1 at 2.0 m, NOT primary at 3.0 m or screen 2 at 4.2 m).
    XrPosef aimCenter = aimFromToward(origin, (Vec3){ 0.0f, 0.0f, -2.0f });
    XrMultiScreenPickResult pick;
    CHECK(xrMultiScreenPickWithHandles(aimCenter, primary, w, h, 0.0f, 0,
                                       w * CORNER_FRAC, 1, 1, extras, 2, &pick) == 1);
    CHECK(pick.screenIndex == 1 && pick.hoverKind == HOVER_SCREEN);
    CHECK_NEAR(pick.u, 0.5f, 0.02f);
    CHECK_NEAR(pick.v, 0.5f, 0.02f);

    // 2. Shift screen 1 off to the right so center ray passes straight through primary into screen 2 -> primary (3.0 m) beats screen 2 (4.2 m).
    extras[0].pose = identityPose(3.0f, 0.0f, -2.0f);
    CHECK(xrMultiScreenPickWithHandles(aimCenter, primary, w, h, 0.0f, 0,
                                       w * CORNER_FRAC, 1, 1, extras, 2, &pick) == 1);
    CHECK(pick.screenIndex == 0 && pick.hoverKind == HOVER_SCREEN);

    // 3. Aim at screen 1's move bar (centered below screen 1's bottom edge) -> HOVER_BAR on screen 1!
    Vec3 barPt1 = { 3.0f, -(h * 0.5f + w * HOST_BAR_DROP_FRAC), -2.0f };
    XrPosef aimBar1 = aimFromToward(origin, barPt1);
    CHECK(xrMultiScreenPickWithHandles(aimBar1, primary, w, h, 0.0f, 0,
                                       w * CORNER_FRAC, 1, 1, extras, 2, &pick) == 1);
    CHECK(pick.screenIndex == 1 && pick.hoverKind == HOVER_BAR);

    // 4. Aim at screen 1's top-right corner bracket -> HOVER_CORNER (corner 1) on screen 1!
    float cSide1 = w * CORNER_FRAC;
    Vec3 cornerPt1 = { 3.0f + (w + cSide1) * 0.5f, (h + cSide1) * 0.5f, -2.0f };
    XrPosef aimCorner1 = aimFromToward(origin, cornerPt1);
    CHECK(xrMultiScreenPickWithHandles(aimCorner1, primary, w, h, 0.0f, 0,
                                       w * CORNER_FRAC, 1, 1, extras, 2, &pick) == 1);
    CHECK(pick.screenIndex == 1 && pick.hoverKind == HOVER_CORNER && pick.corner == 1);

    // 5. Overlap guard: screen 1 sits directly in front of screen 2's move bar -> front screen 1's
    //    surface MUST block the hidden back screen 2's move bar!
    extras[0].pose = identityPose(0.0f, -(h * 0.5f + w * HOST_BAR_DROP_FRAC) * 0.5f, -2.0f);
    Vec3 barPt2 = { 0.0f, -(h * 0.5f + w * HOST_BAR_DROP_FRAC), -4.2f };
    XrPosef aimBlockedBar = aimFromToward(origin, barPt2);
    CHECK(xrMultiScreenPickWithHandles(aimBlockedBar, primary, w, h, 0.0f, 0,
                                       w * CORNER_FRAC, 1, 1, extras, 2, &pick) == 1);
    CHECK(pick.screenIndex == 1 && pick.hoverKind == HOVER_SCREEN);
}

static void testBackToFrontLayerOrder(void) {
    Vec3 head = { 0.0f, 0.0f, 0.0f };
    Vec3 headFwd = { 0.0f, 0.0f, -1.0f };
    XrPosef primary = identityPose(0.0f, 0.0f, -3.0f);

    XrMultiScreenPlacement extras[4];
    memset(extras, 0, sizeof(extras));
    // Screen 1: closer than primary (1.6 m)
    extras[0].screenIndex = 1;
    extras[0].pose = identityPose(0.5f, 0.0f, -1.52f); // dist ~ 1.60 m
    extras[0].placed = 1;
    // Screen 2: farther than primary (4.8 m)
    extras[1].screenIndex = 2;
    extras[1].pose = identityPose(-0.4f, 0.0f, -4.78f); // dist ~ 4.80 m
    extras[1].placed = 1;
    // Screen 3: between primary and screen 1 (2.2 m)
    extras[2].screenIndex = 3;
    extras[2].pose = identityPose(0.0f, 0.3f, -2.18f); // dist ~ 2.20 m
    extras[2].placed = 1;
    // Screen 4: farthest (6.0 m)
    extras[3].screenIndex = 4;
    extras[3].pose = identityPose(0.0f, 0.0f, -6.0f);
    extras[3].placed = 1;

    XrMultiScreenDrawItem draw[5];
    int n = xrMultiScreenOrderBackToFront(head, headFwd, 3 /* hovered */, 0,
                                          primary, extras, 4, draw, 5);
    CHECK(n == 5);
    // Strict back-to-front distance order: screen 4 (6.0) -> screen 2 (4.8) -> primary (3.0)
    // -> screen 3 (2.2) -> screen 1 (1.6)!
    CHECK(draw[0].screenIndex == 4 && draw[0].isPrimary == 0);
    CHECK(draw[1].screenIndex == 2 && draw[1].isPrimary == 0);
    CHECK(draw[2].screenIndex == 0 && draw[2].isPrimary == 1);
    CHECK(draw[3].screenIndex == 3 && draw[3].isPrimary == 0);
    CHECK(draw[4].screenIndex == 1 && draw[4].isPrimary == 0);
    for (int i = 1; i < n; i++) {
        CHECK(draw[i - 1].distM >= draw[i].distM - 1e-4f);
    }
    // Hovered screen 3 still carries gaze priority 0 even though it is drawn in distance order!
    CHECK(draw[3].gazePriority == 0);
}

static void testLayerBudgetWith15PlacedScreensPlusToast(void) {
    Vec3 head = { 0.0f, 0.0f, 0.0f };
    Vec3 headFwd = { 0.0f, 0.0f, -1.0f };
    XrPosef primary = identityPose(0.0f, 0.0f, -3.0f);

    // 15 placed extra screens spread across azimuths 0..170 deg at varied distances (1.2 m..8.0 m).
    // Deliberately put the NEAREST screen (screen 15, 1.2 m) BEHIND the viewer (low gaze priority)
    // and put a FAR screen (screen 7, 7.5 m) HOVERED directly ahead (highest gaze priority)!
    XrMultiScreenPlacement placed[XR_MAX_EXTRA_SCREENS];
    memset(placed, 0, sizeof(placed));
    for (int i = 0; i < XR_MAX_EXTRA_SCREENS; i++) {
        int sIdx = i + 1;
        placed[i].screenIndex = sIdx;
        placed[i].placed = 1;
        placed[i].width = 2.0f;
        placed[i].height = 1.125f;
        float azDeg = (sIdx == 7) ? 2.0f : (sIdx == 15 ? 175.0f : (float)(i * 11 + 8));
        float dist = (sIdx == 7) ? 7.5f : (sIdx == 15 ? 1.2f : (1.8f + 0.35f * (float)i));
        float azRad = azDeg * (float)(M_PI / 180.0);
        placed[i].pose = identityPose(dist * sinf(azRad), 0.0f, -dist * cosf(azRad));
    }

    XrMultiScreenDrawItem draw[1 + XR_MAX_EXTRA_SCREENS];
    int drawCount = xrMultiScreenOrderBackToFront(
            head, headFwd, 7 /* hovered */, 0, primary, placed, XR_MAX_EXTRA_SCREENS,
            draw, 1 + XR_MAX_EXTRA_SCREENS);
    CHECK(drawCount == 16);

    // Assemble a realistic worst-case Dreama Host layer list:
    //   dimmer (1) + 15 placed screens + primary stereo (2) + hover outline (1) +
    //   move bar handle (1) + models-with-pointer (1) + toast (1) = 22 layers!
    int slotKinds[32];
    int slotPrio[32];
    int layerScreen[32];
    int count = 0;

    slotKinds[count] = OVERLAY_SLOT_OTHER; slotPrio[count] = -1; layerScreen[count] = -1; count++; // dimmer
    for (int i = 0; i < drawCount; i++) {
        if (draw[i].isPrimary) {
            // Stereo primary (2 eye layers)
            slotKinds[count] = OVERLAY_SLOT_OTHER; slotPrio[count] = -1; layerScreen[count] = 0; count++;
            slotKinds[count] = OVERLAY_SLOT_OTHER; slotPrio[count] = -1; layerScreen[count] = 0; count++;
        }
        else {
            slotKinds[count] = OVERLAY_SLOT_EXTRA_SCREEN;
            slotPrio[count] = draw[i].gazePriority;
            layerScreen[count] = draw[i].screenIndex;
            count++;
            if (draw[i].screenIndex == 7) {
                slotKinds[count] = OVERLAY_SLOT_EXTRA_OUTLINE;
                slotPrio[count] = -1;
                layerScreen[count] = 7;
                count++;
            }
        }
    }
    int handleIdx = count;
    slotKinds[count] = OVERLAY_SLOT_OTHER; slotPrio[count] = -1; layerScreen[count] = -1; count++; // move bar
    int modelsIdx = count;
    slotKinds[count] = OVERLAY_SLOT_MODELS_POINTER; slotPrio[count] = -1; layerScreen[count] = -1; count++;
    int toastIdx = count;
    slotKinds[count] = OVERLAY_SLOT_TOAST; slotPrio[count] = -1; layerScreen[count] = -1; count++;
    CHECK(count == 22);

    int keep[32];
    int kept = overlayApplyLayerBudgetWithPriority(slotKinds, slotPrio, count,
                                                   OVERLAY_HARD_MAX_LAYERS, keep);
    CHECK(kept == OVERLAY_HARD_MAX_LAYERS);
    CHECK(kept <= 16);

    // Toast, primary, handle, and models-with-pointer MUST all survive!
    CHECK(keep[toastIdx] == 1);
    CHECK(keep[modelsIdx] == 1);
    CHECK(keep[handleIdx] == 1);

    // Hover outline dropped first, then the 5 lowest-gaze-priority placed screens (ranks 10..14),
    // leaving 10 highest-gaze-priority placed screens + 6 fixed layers = 16!
    int keptExtra = 0;
    int keptScreen7 = 0;
    int keptScreen15 = 0;
    float prevDist = FLT_MAX;
    for (int i = 0; i < count; i++) {
        if (!keep[i]) {
            continue;
        }
        if (slotKinds[i] == OVERLAY_SLOT_EXTRA_OUTLINE) {
            CHECK(0); // extra outline must have been dropped first
        }
        if (slotKinds[i] == OVERLAY_SLOT_EXTRA_SCREEN) {
            keptExtra++;
            CHECK(slotPrio[i] < 10); // only top 10 gaze-priority placed screens kept!
            if (layerScreen[i] == 7) keptScreen7 = 1;
            if (layerScreen[i] == 15) keptScreen15 = 1;
        }
        // Check surviving screens stay strictly back-to-front!
        if (layerScreen[i] >= 0) {
            float d = (layerScreen[i] == 0) ? 3.0f : 0.0f;
            if (layerScreen[i] > 0) {
                for (int k = 0; k < XR_MAX_EXTRA_SCREENS; k++) {
                    if (placed[k].screenIndex == layerScreen[i]) {
                        d = screenPlacedDistanceFromOrigin(placed[k].pose);
                        break;
                    }
                }
            }
            CHECK(d <= prevDist + 1e-4f);
            prevDist = d;
        }
    }
    CHECK(keptExtra == 10);
    CHECK(keptScreen7 == 1);  // Hovered far screen 7 SURVIVED!
    CHECK(keptScreen15 == 0); // Nearest screen 15 behind head was TRIMMED by gaze priority!
}

static void testSubtleHoverOutlineAndMoveBarArt(void) {
    unsigned char outline[HOST_OUTLINE_TEX_W * HOST_OUTLINE_TEX_H * 4];
    xrMultiScreenBuildHoverOutlineRGBA(outline, HOST_OUTLINE_TEX_W, HOST_OUTLINE_TEX_H);

    // Center of screen must be 100% transparent
    int midIdx = ((HOST_OUTLINE_TEX_H / 2) * HOST_OUTLINE_TEX_W + (HOST_OUTLINE_TEX_W / 2)) * 4;
    CHECK(outline[midIdx + 3] == 0);

    // Border must be present, thin, and subtle (never bright opaque alpha=255!)
    int maxAlpha = 0;
    int borderPixels = 0;
    for (int i = 0; i < HOST_OUTLINE_TEX_W * HOST_OUTLINE_TEX_H; i++) {
        int a = outline[i * 4 + 3];
        if (a > maxAlpha) maxAlpha = a;
        if (a > 20) borderPixels++;
    }
    CHECK(maxAlpha >= 60 && maxAlpha <= 115); // ~24..45% subtle opacity
    CHECK(borderPixels > 2000 && borderPixels < 12000); // thin hairline, not thick slab

    unsigned char bar[HOST_BAR_TEX_W * HOST_BAR_TEX_H * 4];
    xrMultiScreenBuildDefaultMoveBarRGBA(bar, HOST_BAR_TEX_W, HOST_BAR_TEX_H);
    int barCenter = ((HOST_BAR_TEX_H / 2) * HOST_BAR_TEX_W + (HOST_BAR_TEX_W / 2)) * 4;
    CHECK(bar[barCenter + 3] > 180); // visible pill center
    CHECK(bar[3] == 0);              // transparent outer corners
}

int main(void) {
    testLayouts1To12And16Screens();
    testRowWrapOrderPast100Deg();
    testFollowPrimaryTransformAndSorting();
    testMultiScreenRayPickingFlatAndCurved();
    testGazePrioritySorting();
    testDropPreservesScreenIndexSidesAndLeavesGaps();
    testExtraScreenDimClamp();
    testPerScreenPlacementStore();
    testAutoVsPlacedLayoutAndCurvatureFollow();
    testRecentreKeepsPlacedScreensRelativeToViewerAndPrimary();
    testPickingWithOverlapAndHandles();
    testBackToFrontLayerOrder();
    testLayerBudgetWith15PlacedScreensPlusToast();
    testSubtleHoverOutlineAndMoveBarArt();
    return checksDone("xr_multiscreen");
}
