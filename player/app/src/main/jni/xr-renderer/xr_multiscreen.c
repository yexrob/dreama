// Pure-C multi-screen VR layout, ray-hit picking, and visibility-priority
// ordering for Dreama Host virtual screens.
#include "xr_multiscreen.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const float DEG_TO_RAD = (float)(M_PI / 180.0);
static const float RAD_TO_DEG = (float)(180.0 / M_PI);

// Row slots: 0 (middle), +1 (above), -1 (below), +2 (upper overflow), -2 (lower overflow)
#define MS_ROW_COUNT 5
static const int MS_ROW_SIGNED[MS_ROW_COUNT] = { 0, 1, -1, 2, -2 };

typedef struct {
    int count;
    int nextSide;     // +1 right, -1 left
    float rightEdge;  // rad (>= 0)
    float leftEdge;   // rad (<= 0)
    float elRad;
    int valid;
} RowState;

static float clampAspect(float aspect, float fallback) {
    if (!(aspect > 0.05f && aspect < 20.0f)) {
        return fallback > 0.05f ? fallback : (16.0f / 9.0f);
    }
    return aspect;
}

static float screenHalfAzRad(float width, float arcR, float elRad, float cylRadius, int curved) {
    float rRow = arcR * cosf(elRad);
    if (rRow < 0.05f) {
        rRow = 0.05f;
    }
    float flatHalf = atanf((width * 0.5f) / rRow);
    if (!curved || cylRadius <= 0.05f) {
        return flatHalf;
    }
    float theta = cylinderAngle(width, cylRadius);
    float halfTheta = theta * 0.5f;
    float xc = cylRadius * sinf(halfTheta);
    float zc = rRow - cylRadius * (1.0f - cosf(halfTheta));
    if (zc < 0.05f * rRow) {
        zc = 0.05f * rRow;
    }
    float cylHalf = atan2f(xc, zc);
    return cylHalf > flatHalf ? cylHalf : flatHalf;
}

static void candidateOnRow(const RowState* row, float halfAz, float gapRad,
                           float* outAz, float* outOuterAbsAz) {
    if (row->count == 0) {
        *outAz = 0.0f;
        *outOuterAbsAz = halfAz;
    }
    else if (row->nextSide > 0) {
        float az = row->rightEdge + gapRad + halfAz;
        *outAz = az;
        *outOuterAbsAz = az + halfAz;
    }
    else {
        float az = row->leftEdge - gapRad - halfAz;
        *outAz = az;
        *outOuterAbsAz = -az + halfAz;
    }
}

static XrPosef placementPoseOnSphere(XrPosef primaryPose, float arcR, float azRad, float elRad) {
    Vec3 yAxis = { 0.0f, 1.0f, 0.0f };
    Vec3 xAxis = { 1.0f, 0.0f, 0.0f };
    // Rotate by -az around +Y (moves -Z to +X = right, normal +Z faces center),
    // then +el around local +X (moves -Z to +Y = up, normal +Z tilts down toward center).
    XrQuaternionf qRel = quatNorm(quatMul(axisAngleQuat(yAxis, -azRad),
                                          axisAngleQuat(xAxis, elRad)));
    Vec3 back = { 0.0f, 0.0f, -arcR };
    Vec3 radialLocal = quatRotate(qRel, back);
    Vec3 posLocal = { radialLocal.x, radialLocal.y, arcR + radialLocal.z };
    Vec3 worldDelta = quatRotate(primaryPose.orientation, posLocal);

    XrPosef out;
    out.position.x = primaryPose.position.x + worldDelta.x;
    out.position.y = primaryPose.position.y + worldDelta.y;
    out.position.z = primaryPose.position.z + worldDelta.z;
    out.orientation = quatNorm(quatMul(primaryPose.orientation, qRel));
    return out;
}

int xrMultiScreenClampDim(int dim) {
    if (dim <= 0) {
        return 0;
    }
    if (dim > XR_MAX_EXTRA_SCREEN_DIM) {
        return XR_MAX_EXTRA_SCREEN_DIM;
    }
    return dim;
}

int xrMultiScreenComputeLayout(XrPosef primaryPose, float primaryWidth, float primaryHeight,
                               float arcRadiusM, float primaryRadius, int primaryCurved,
                               const XrMultiScreenDesc* extras, int extraCount,
                               XrMultiScreenPlacement* outPlacements, int maxOut) {
    if (extras == NULL || outPlacements == NULL || extraCount <= 0 || maxOut <= 0
            || primaryWidth <= 1e-4f || primaryHeight <= 1e-4f) {
        return 0;
    }

    float R = arcRadiusM >= 0.5f ? arcRadiusM : 0.5f;
    int curved = (primaryCurved && primaryRadius > 0.05f) ? 1 : 0;
    float cylR = curved ? primaryRadius : 0.0f;
    float primaryAspect = primaryWidth / primaryHeight;

    // Derive side and row strictly from protocol screenIndex (1..maxIdx), reserving
    // canonical slots for any missing/dropped indices so remaining screens keep their
    // exact pose and never swap sides versus the macOS display arrangement.
    int present[256];
    float aspectByIdx[256];
    memset(present, 0, sizeof(present));
    int maxIdx = 0;
    int validCount = 0;
    for (int i = 0; i < extraCount; i++) {
        int idx = extras[i].screenIndex;
        if (idx <= 0 || idx > 255 || present[idx]) {
            continue;
        }
        present[idx] = 1;
        aspectByIdx[idx] = clampAspect(extras[i].aspect, primaryAspect);
        if (idx > maxIdx) {
            maxIdx = idx;
        }
        validCount++;
        if (validCount >= XR_MAX_EXTRA_SCREENS) {
            break;
        }
    }
    if (validCount <= 0 || maxIdx <= 0) {
        return 0;
    }
    // Order-independent aspect for dropped-slot gaps (matches sibling virtual screens).
    float gapAspect = primaryAspect;
    for (int s = 1; s <= maxIdx; s++) {
        if (present[s]) {
            gapAspect = aspectByIdx[s];
            break;
        }
    }

    float gapRad = XR_MULTI_SCREEN_GAP_DEG * DEG_TO_RAD;
    float rowLimitRad = XR_MULTI_SCREEN_ROW_LIMIT_DEG * DEG_TO_RAD;
    float maxAzRad = XR_MULTI_SCREEN_MAX_AZ_DEG * DEG_TO_RAD;
    float maxElRad = XR_MULTI_SCREEN_MAX_EL_DEG * DEG_TO_RAD;

    float halfEl = atanf((primaryHeight * 0.5f) / R);
    float rowStepRad = 2.0f * halfEl + gapRad;
    float primaryHalfAz = screenHalfAzRad(primaryWidth, R, 0.0f, cylR, curved);

    RowState rows[MS_ROW_COUNT];
    for (int r = 0; r < MS_ROW_COUNT; r++) {
        memset(&rows[r], 0, sizeof(rows[r]));
        rows[r].elRad = (float)MS_ROW_SIGNED[r] * rowStepRad;
        rows[r].valid = (fabsf(rows[r].elRad) + halfEl <= maxElRad) ? 1 : 0;
        rows[r].nextSide = 1; // Always try right first after center
    }
    // Primary occupies center of row 0.
    rows[0].valid = 1;
    rows[0].count = 1;
    rows[0].rightEdge = primaryHalfAz;
    rows[0].leftEdge = -primaryHalfAz;
    rows[0].nextSide = 1;

    int placed = 0;
    for (int s = 1; s <= maxIdx; s++) {
        float aspect = present[s] ? aspectByIdx[s] : gapAspect;
        float w = primaryHeight * aspect;
        float h = primaryHeight;

        int chosenRow = -1;
        float chosenAz = 0.0f;
        float chosenHalfAz = 0.0f;

        // Pass 1: comfort arc within +/-100 deg center azimuth across rows 0, +1 (above), -1 (below).
        // Checking center azimuth (with outer <= maxAzRad) ensures screen 2 (right) and screen 3
        // (left) stay flanking the primary even on wide 60-70 deg desktop screens before wrapping
        // to the upper and lower rows past ~+/-100 deg.
        for (int r = 0; r < 3; r++) {
            if (!rows[r].valid) {
                continue;
            }
            float hz = screenHalfAzRad(w, R, rows[r].elRad, cylR, curved);
            float az = 0.0f, outer = 0.0f;
            candidateOnRow(&rows[r], hz, gapRad, &az, &outer);
            if ((fabsf(az) <= rowLimitRad && outer <= maxAzRad)
                    || (rows[r].count == 0 && outer <= maxAzRad)) {
                chosenRow = r;
                chosenAz = az;
                chosenHalfAz = hz;
                break;
            }
        }

        // Pass 2: once rows 0, +1, -1 have filled +/-100 deg, extend them outward
        // in balanced order (smallest outer azimuth first) up to +/-178 deg.
        if (chosenRow < 0) {
            float bestOuter = FLT_MAX;
            for (int r = 0; r < 3; r++) {
                if (!rows[r].valid) {
                    continue;
                }
                float hz = screenHalfAzRad(w, R, rows[r].elRad, cylR, curved);
                float az = 0.0f, outer = 0.0f;
                candidateOnRow(&rows[r], hz, gapRad, &az, &outer);
                if (outer <= maxAzRad && outer < bestOuter) {
                    bestOuter = outer;
                    chosenRow = r;
                    chosenAz = az;
                    chosenHalfAz = hz;
                }
            }
        }

        // Pass 3: overflow to rows +2 / -2 if rows 0, +1, -1 are full up to +/-178 deg.
        if (chosenRow < 0) {
            for (int r = 3; r < MS_ROW_COUNT; r++) {
                if (!rows[r].valid) {
                    continue;
                }
                float hz = screenHalfAzRad(w, R, rows[r].elRad, cylR, curved);
                float az = 0.0f, outer = 0.0f;
                candidateOnRow(&rows[r], hz, gapRad, &az, &outer);
                if (outer <= maxAzRad) {
                    chosenRow = r;
                    chosenAz = az;
                    chosenHalfAz = hz;
                    break;
                }
            }
        }

        if (chosenRow < 0) {
            // Extreme geometry (e.g. huge 110 deg screen) cannot fit more without wrap overlap.
            break;
        }

        RowState* rs = &rows[chosenRow];
        if (rs->count == 0) {
            rs->leftEdge = -chosenHalfAz;
            rs->rightEdge = chosenHalfAz;
            rs->nextSide = 1;
        }
        else if (rs->nextSide > 0) {
            rs->rightEdge = chosenAz + chosenHalfAz;
            rs->nextSide = -1;
        }
        else {
            rs->leftEdge = chosenAz - chosenHalfAz;
            rs->nextSide = 1;
        }
        rs->count++;

        if (present[s] && placed < maxOut) {
            XrMultiScreenPlacement* p = &outPlacements[placed++];
            p->screenIndex = s;
            p->row = MS_ROW_SIGNED[chosenRow];
            p->azDeg = chosenAz * RAD_TO_DEG;
            p->elDeg = rs->elRad * RAD_TO_DEG;
            p->halfAzDeg = chosenHalfAz * RAD_TO_DEG;
            p->halfElDeg = halfEl * RAD_TO_DEG;
            p->pose = placementPoseOnSphere(primaryPose, R, chosenAz, rs->elRad);
            p->width = w;
            p->height = h;
            p->radius = cylR;
            p->curved = curved;
        }
    }

    return placed;
}

static float rayHitDistance(XrPosef aim, Vec3 hitPt) {
    Vec3 fwd = quatRotate(aim.orientation, (Vec3){ 0.0f, 0.0f, -1.0f });
    Vec3 start = {
        aim.position.x - fwd.x * SCREEN_PICK_BACK_M,
        aim.position.y - fwd.y * SCREEN_PICK_BACK_M,
        aim.position.z - fwd.z * SCREEN_PICK_BACK_M
    };
    Vec3 d = vecSub(hitPt, start);
    return vecDot(d, fwd);
}

int xrMultiScreenPick(XrPosef aim, XrPosef primaryPose, float primaryWidth, float primaryHeight,
                      float primaryRadius, int primaryCurved,
                      const XrMultiScreenPlacement* extras, int extraCount,
                      int* outScreenIndex, float* outU, float* outV) {
    int bestScreen = -1;
    float bestU = 0.0f;
    float bestV = 0.0f;
    float bestDist = FLT_MAX;

    // Test primary screen (index 0)
    float pu = 0.0f, pv = 0.0f;
    if (screenPick(aim, primaryPose, primaryWidth, primaryHeight, primaryRadius, primaryCurved,
                   &pu, &pv)
            && pu >= 0.0f && pu <= 1.0f && pv >= 0.0f && pv <= 1.0f) {
        Vec3 pt = screenPoint(pu, pv, primaryPose, primaryWidth, primaryHeight,
                              primaryRadius, primaryCurved);
        float dist = rayHitDistance(aim, pt);
        if (dist > 0.0f && dist < bestDist) {
            bestDist = dist;
            bestScreen = 0;
            bestU = pu;
            bestV = pv;
        }
    }

    // Test all secondary screens
    if (extras != NULL && extraCount > 0) {
        for (int i = 0; i < extraCount; i++) {
            const XrMultiScreenPlacement* e = &extras[i];
            if (e->width <= 1e-4f || e->height <= 1e-4f) {
                continue;
            }
            float su = 0.0f, sv = 0.0f;
            if (screenPick(aim, e->pose, e->width, e->height, e->radius, e->curved, &su, &sv)
                    && su >= 0.0f && su <= 1.0f && sv >= 0.0f && sv <= 1.0f) {
                Vec3 pt = screenPoint(su, sv, e->pose, e->width, e->height, e->radius, e->curved);
                float dist = rayHitDistance(aim, pt);
                if (dist > 0.0f && dist < bestDist) {
                    bestDist = dist;
                    bestScreen = e->screenIndex;
                    bestU = su;
                    bestV = sv;
                }
            }
        }
    }

    if (bestScreen < 0) {
        return 0;
    }
    if (outScreenIndex != NULL) *outScreenIndex = bestScreen;
    if (outU != NULL) *outU = bestU;
    if (outV != NULL) *outV = bestV;
    return 1;
}

void xrMultiScreenSortPriority(Vec3 headPos, Vec3 headForward, int hoveredScreenIndex,
                               const XrMultiScreenPlacement* placements, int count,
                               int* outOrder) {
    if (placements == NULL || outOrder == NULL || count <= 0) {
        return;
    }
    Vec3 fwd = vecNorm(headForward);
    float scores[XR_MAX_EXTRA_SCREENS];
    int n = count > XR_MAX_EXTRA_SCREENS ? XR_MAX_EXTRA_SCREENS : count;
    for (int i = 0; i < n; i++) {
        outOrder[i] = i;
        if (placements[i].screenIndex == hoveredScreenIndex) {
            scores[i] = 10.0f; // Hovered screen always strictly highest priority
        }
        else {
            Vec3 pos = {
                placements[i].pose.position.x,
                placements[i].pose.position.y,
                placements[i].pose.position.z
            };
            Vec3 dir = vecNorm(vecSub(pos, headPos));
            scores[i] = vecDot(dir, fwd);
        }
    }
    // Insertion sort descending by score, tie-breaking by ascending screenIndex.
    for (int i = 1; i < n; i++) {
        int idx = outOrder[i];
        float sc = scores[idx];
        int sIdx = placements[idx].screenIndex;
        int j = i - 1;
        while (j >= 0) {
            int prev = outOrder[j];
            float psc = scores[prev];
            int psIdx = placements[prev].screenIndex;
            int better = (sc > psc + 1e-4f) || (fabsf(sc - psc) <= 1e-4f && sIdx < psIdx);
            if (!better) {
                break;
            }
            outOrder[j + 1] = prev;
            j--;
        }
        outOrder[j + 1] = idx;
    }
}
