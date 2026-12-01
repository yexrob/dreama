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
#include "xr_screen_ctrl.h"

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

int main(void) {
    testLayouts1To12And16Screens();
    testRowWrapOrderPast100Deg();
    testFollowPrimaryTransformAndSorting();
    testMultiScreenRayPickingFlatAndCurved();
    testGazePrioritySorting();
    testDropPreservesScreenIndexSidesAndLeavesGaps();
    testExtraScreenDimClamp();
    return checksDone("xr_multiscreen");
}
