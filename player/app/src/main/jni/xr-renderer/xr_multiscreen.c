// Pure-C multi-screen VR layout, per-screen placement overrides, ray-hit
// picking (with overlap and handles), back-to-front draw ordering, and
// visibility-priority ordering for Dreama Host virtual screens.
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

static float wrapDeg180(float deg) {
    if (!isfinite(deg)) {
        return 0.0f;
    }
    while (deg > 180.0f) {
        deg -= 360.0f;
    }
    while (deg <= -180.0f) {
        deg += 360.0f;
    }
    return deg;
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

// ============================================================================
// Per-screen placement override store
// ============================================================================

void xrMultiScreenStoreInit(XrMultiScreenPlacementStore* store) {
    if (store == NULL) {
        return;
    }
    memset(store, 0, sizeof(*store));
}

const XrMultiScreenOverride* xrMultiScreenStoreFind(const XrMultiScreenPlacementStore* store,
                                                    int screenIndex) {
    if (store == NULL || screenIndex <= 0 || screenIndex > 255) {
        return NULL;
    }
    for (int i = 0; i < store->count; i++) {
        if (store->items[i].screenIndex == screenIndex) {
            return &store->items[i];
        }
    }
    return NULL;
}

XrMultiScreenOverride* xrMultiScreenStoreFindMut(XrMultiScreenPlacementStore* store,
                                                 int screenIndex) {
    if (store == NULL || screenIndex <= 0 || screenIndex > 255) {
        return NULL;
    }
    for (int i = 0; i < store->count; i++) {
        if (store->items[i].screenIndex == screenIndex) {
            return &store->items[i];
        }
    }
    return NULL;
}

XrMultiScreenOverride* xrMultiScreenStoreSetPlaced(XrMultiScreenPlacementStore* store,
                                                   int screenIndex,
                                                   const XrMultiScreenOverride* value) {
    if (store == NULL || value == NULL || screenIndex <= 0 || screenIndex > 255) {
        return NULL;
    }
    XrMultiScreenOverride* dst = xrMultiScreenStoreFindMut(store, screenIndex);
    if (dst == NULL) {
        if (store->count >= XR_MAX_STORED_EXTRA_PLACEMENTS) {
            // Reuse any unplaced slot before giving up.
            for (int i = 0; i < store->count; i++) {
                if (!store->items[i].placed) {
                    dst = &store->items[i];
                    break;
                }
            }
            if (dst == NULL) {
                return NULL;
            }
        }
        else {
            dst = &store->items[store->count++];
        }
    }
    *dst = *value;
    dst->screenIndex = screenIndex;
    dst->placed = 1;
    dst->pose.orientation = quatNorm(dst->pose.orientation);
    return dst;
}

int xrMultiScreenStoreIsPlaced(const XrMultiScreenPlacementStore* store, int screenIndex) {
    const XrMultiScreenOverride* ov = xrMultiScreenStoreFind(store, screenIndex);
    return (ov != NULL && ov->placed) ? 1 : 0;
}

int xrMultiScreenStorePlacedCount(const XrMultiScreenPlacementStore* store) {
    if (store == NULL) {
        return 0;
    }
    int n = 0;
    for (int i = 0; i < store->count; i++) {
        if (store->items[i].placed) {
            n++;
        }
    }
    return n;
}

void xrMultiScreenStoreClear(XrMultiScreenPlacementStore* store, int screenIndex) {
    if (store == NULL || screenIndex <= 0) {
        return;
    }
    for (int i = 0; i < store->count; i++) {
        if (store->items[i].screenIndex == screenIndex) {
            for (int j = i + 1; j < store->count; j++) {
                store->items[j - 1] = store->items[j];
            }
            store->count--;
            memset(&store->items[store->count], 0, sizeof(store->items[0]));
            return;
        }
    }
}

void xrMultiScreenStoreClearAll(XrMultiScreenPlacementStore* store) {
    xrMultiScreenStoreInit(store);
}

// ============================================================================
// Relative azimuth / elevation and recentre
// ============================================================================

void xrMultiScreenRelativeAngles(XrPosef primaryPose, Vec3 viewerPos, XrPosef screenPose,
                                 float* outAzDeg, float* outElDeg) {
    Vec3 pVec = {
        primaryPose.position.x - viewerPos.x,
        primaryPose.position.y - viewerPos.y,
        primaryPose.position.z - viewerPos.z
    };
    Vec3 sVec = {
        screenPose.position.x - viewerPos.x,
        screenPose.position.y - viewerPos.y,
        screenPose.position.z - viewerPos.z
    };

    float pHoriz = sqrtf(pVec.x * pVec.x + pVec.z * pVec.z);
    float sHoriz = sqrtf(sVec.x * sVec.x + sVec.z * sVec.z);

    // Positive azimuth is viewer's right (+X when looking down -Z): atan2(x, -z).
    float yawP = (pHoriz > 1e-4f)
            ? atan2f(pVec.x, -pVec.z)
            : -screenPoseYaw(primaryPose.orientation);
    float yawS = (sHoriz > 1e-4f)
            ? atan2f(sVec.x, -sVec.z)
            : yawP;

    float elP = (pHoriz > 1e-4f || fabsf(pVec.y) > 1e-4f)
            ? atan2f(pVec.y, pHoriz) : 0.0f;
    float elS = (sHoriz > 1e-4f || fabsf(sVec.y) > 1e-4f)
            ? atan2f(sVec.y, sHoriz) : 0.0f;

    float azDeg = wrapDeg180((yawS - yawP) * RAD_TO_DEG);
    float elDeg = (elS - elP) * RAD_TO_DEG;
    if (elDeg > 90.0f) elDeg = 90.0f;
    if (elDeg < -90.0f) elDeg = -90.0f;

    if (outAzDeg != NULL) *outAzDeg = azDeg;
    if (outElDeg != NULL) *outElDeg = elDeg;
}

void xrMultiScreenAnglesToCentiDeg(float azDeg, float elDeg,
                                   int16_t* outAzCenti, int16_t* outElCenti) {
    float az = wrapDeg180(azDeg);
    float el = isfinite(elDeg) ? elDeg : 0.0f;
    if (el > 90.0f) el = 90.0f;
    if (el < -90.0f) el = -90.0f;

    int azI = (int)roundf(az * 100.0f);
    if (azI > 18000) azI = 18000;
    if (azI < -18000) azI = -18000;

    int elI = (int)roundf(el * 100.0f);
    if (elI > 9000) elI = 9000;
    if (elI < -9000) elI = -9000;

    if (outAzCenti != NULL) *outAzCenti = (int16_t)azI;
    if (outElCenti != NULL) *outElCenti = (int16_t)elI;
}

void xrMultiScreenRecentrePlaced(XrMultiScreenPlacementStore* store, XrPosef oldPrimaryPose,
                                 int faceActive) {
    if (store == NULL || store->count <= 0) {
        return;
    }
    // Primary recentre turns oldPrimaryPose around +Y through the origin until it
    // sits straight ahead on -Z. Apply that exact rigid yaw rotation to every placed
    // extra screen so the whole placed workspace stays locked relative to both the
    // user and the primary screen without piling screens on top of each other.
    float hLen = sqrtf(oldPrimaryPose.position.x * oldPrimaryPose.position.x
                       + oldPrimaryPose.position.z * oldPrimaryPose.position.z);
    float deltaYaw;
    if (hLen > 1e-4f) {
        deltaYaw = -atan2f(-oldPrimaryPose.position.x, -oldPrimaryPose.position.z);
    }
    else {
        deltaYaw = -screenPoseYaw(oldPrimaryPose.orientation);
    }
    Vec3 up = { 0.0f, 1.0f, 0.0f };
    XrQuaternionf qYaw = axisAngleQuat(up, deltaYaw);
    Vec3 origin = screenPlacementOrigin();

    for (int i = 0; i < store->count; i++) {
        XrMultiScreenOverride* ov = &store->items[i];
        if (!ov->placed) {
            continue;
        }
        Vec3 oldPos = { ov->pose.position.x, ov->pose.position.y, ov->pose.position.z };
        XrQuaternionf oldOri = ov->pose.orientation;
        Vec3 newPos = quatRotate(qYaw, oldPos);
        ov->pose.position.x = newPos.x;
        ov->pose.position.y = newPos.y;
        ov->pose.position.z = newPos.z;
        XrQuaternionf rotatedOri = quatNorm(quatMul(qYaw, oldOri));

        if (faceActive) {
            float tiltOffset = screenPosePitch(oldOri)
                    - screenAutoFacingPitch(oldPos, ov->faceRef);
            float roll = screenPoseRoll(oldOri);
            ov->pose.orientation = screenComputeFacingOrientation(
                    newPos, origin, tiltOffset, roll, screenPoseYaw(rotatedOri));
        }
        else {
            ov->pose.orientation = rotatedOri;
        }
        ov->faceRef = origin;
        ov->placedDistM = screenPlacedDistanceFromOrigin(ov->pose);
        ov->setDist.valid = 0;
    }
}

// ============================================================================
// Auto + Placed Layout
// ============================================================================

int xrMultiScreenComputeLayoutWithOverrides(XrPosef primaryPose, float primaryWidth,
                                            float primaryHeight, float arcRadiusM,
                                            float primaryRadius, int primaryCurved,
                                            float primaryCurve, int cylinderSupported,
                                            Vec3 viewerPos,
                                            const XrMultiScreenDesc* extras, int extraCount,
                                            const XrMultiScreenPlacementStore* store,
                                            XrMultiScreenPlacement* outPlacements, int maxOut) {
    if (extras == NULL || outPlacements == NULL || extraCount <= 0 || maxOut <= 0
            || primaryWidth <= 1e-4f || primaryHeight <= 1e-4f) {
        return 0;
    }

    float R = arcRadiusM >= 0.5f ? arcRadiusM : 0.5f;
    int curved = (primaryCurved && primaryRadius > 0.05f) ? 1 : 0;
    float cylR = curved ? primaryRadius : 0.0f;
    float effCurve = (primaryCurve > SCREEN_CURVE_EPS && cylinderSupported) ? primaryCurve : 0.0f;
    if (curved && effCurve <= SCREEN_CURVE_EPS && R > 0.05f && cylR > 0.05f) {
        // Fallback when caller passed primaryCurved=1, primaryRadius>0 without explicit curve.
        effCurve = R / cylR;
        if (effCurve > 1.0f) effCurve = 1.0f;
    }
    int cylForPlaced = (effCurve > SCREEN_CURVE_EPS && (cylinderSupported || curved)) ? 1 : 0;
    float primaryAspect = primaryWidth / primaryHeight;

    // Derive canonical auto-arc slots strictly from protocol screenIndex (1..maxIdx),
    // reserving slots for any missing/dropped or user-placed indices so remaining auto
    // screens never jump or swap sides when another screen is detached or removed.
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
        rows[r].nextSide = 1;
    }
    rows[0].valid = 1;
    rows[0].count = 1;
    rows[0].rightEdge = primaryHalfAz;
    rows[0].leftEdge = -primaryHalfAz;
    rows[0].nextSide = 1;

    int placedCount = 0;
    int emitted[256];
    memset(emitted, 0, sizeof(emitted));

    for (int s = 1; s <= maxIdx; s++) {
        float aspect = present[s] ? aspectByIdx[s] : gapAspect;
        float w = primaryHeight * aspect;
        float h = primaryHeight;

        const XrMultiScreenOverride* ov = present[s] ? xrMultiScreenStoreFind(store, s) : NULL;
        int isPlaced = (ov != NULL && ov->placed && ov->width > 1e-4f) ? 1 : 0;

        int chosenRow = -1;
        float chosenAz = 0.0f;
        float chosenHalfAz = 0.0f;

        // Always advance canonical auto-arc slot state for every s (including placed/dropped)
        // so auto slots stay fixed by screenIndex (gaps allowed).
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

        if (chosenRow >= 0) {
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
        }

        if (!present[s] || placedCount >= maxOut) {
            continue;
        }

        if (isPlaced) {
            XrMultiScreenPlacement* p = &outPlacements[placedCount++];
            emitted[s] = 1;
            float d = ov->placedDistM >= 0.25f
                    ? ov->placedDistM : screenPlacedDistanceFromOrigin(ov->pose);
            if (d < 0.25f) {
                d = R;
            }
            float pw = ov->width;
            float pr = 0.0f;
            if (fabsf(effCurve - ov->panelCurve) > 1e-3f) {
                int oldCurved = (ov->panelCurve > SCREEN_CURVE_EPS && ov->radius > 1e-4f) ? 1 : 0;
                float fovDeg = screenFovFromPlacement(ov->width, d, ov->radius, oldCurved);
                screenPlacementForLocal(fovDeg, d, effCurve, cylForPlaced, &pw, &pr);
                if (!cylForPlaced) {
                    pr = 0.0f;
                }
            }
            else if (cylForPlaced) {
                pr = ov->radius > 0.05f ? ov->radius : screenCurvatureRadius(d, effCurve);
            }
            float ph = pw / aspect;
            float relAz = 0.0f, relEl = 0.0f;
            xrMultiScreenRelativeAngles(primaryPose, viewerPos, ov->pose, &relAz, &relEl);

            p->screenIndex = s;
            p->row = 0;
            p->azDeg = relAz;
            p->elDeg = relEl;
            p->halfAzDeg = screenHalfAzRad(pw, d, 0.0f, pr, cylForPlaced) * RAD_TO_DEG;
            p->halfElDeg = atanf((ph * 0.5f) / d) * RAD_TO_DEG;
            p->pose = ov->pose;
            p->width = pw;
            p->height = ph;
            p->radius = cylForPlaced ? pr : 0.0f;
            p->curved = cylForPlaced;
            p->placed = 1;
        }
        else if (chosenRow >= 0) {
            RowState* rs = &rows[chosenRow];
            XrMultiScreenPlacement* p = &outPlacements[placedCount++];
            emitted[s] = 1;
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
            p->placed = 0;
        }
    }

    // Even if auto-arc saturated on extreme primary FOV, any remaining user-placed
    // screen still renders at its world-locked override pose.
    for (int s = 1; s <= maxIdx && placedCount < maxOut; s++) {
        if (!present[s] || emitted[s]) {
            continue;
        }
        const XrMultiScreenOverride* ov = xrMultiScreenStoreFind(store, s);
        if (ov == NULL || !ov->placed || !(ov->width > 1e-4f)) {
            continue;
        }
        float aspect = aspectByIdx[s];
        float d = ov->placedDistM >= 0.25f
                ? ov->placedDistM : screenPlacedDistanceFromOrigin(ov->pose);
        if (d < 0.25f) d = R;
        float pw = ov->width;
        float pr = 0.0f;
        if (fabsf(effCurve - ov->panelCurve) > 1e-3f) {
            int oldCurved = (ov->panelCurve > SCREEN_CURVE_EPS && ov->radius > 1e-4f) ? 1 : 0;
            float fovDeg = screenFovFromPlacement(ov->width, d, ov->radius, oldCurved);
            screenPlacementForLocal(fovDeg, d, effCurve, cylForPlaced, &pw, &pr);
            if (!cylForPlaced) pr = 0.0f;
        }
        else if (cylForPlaced) {
            pr = ov->radius > 0.05f ? ov->radius : screenCurvatureRadius(d, effCurve);
        }
        float ph = pw / aspect;
        float relAz = 0.0f, relEl = 0.0f;
        xrMultiScreenRelativeAngles(primaryPose, viewerPos, ov->pose, &relAz, &relEl);

        XrMultiScreenPlacement* p = &outPlacements[placedCount++];
        p->screenIndex = s;
        p->row = 0;
        p->azDeg = relAz;
        p->elDeg = relEl;
        p->halfAzDeg = screenHalfAzRad(pw, d, 0.0f, pr, cylForPlaced) * RAD_TO_DEG;
        p->halfElDeg = atanf((ph * 0.5f) / d) * RAD_TO_DEG;
        p->pose = ov->pose;
        p->width = pw;
        p->height = ph;
        p->radius = cylForPlaced ? pr : 0.0f;
        p->curved = cylForPlaced;
        p->placed = 1;
    }

    return placedCount;
}

int xrMultiScreenComputeLayout(XrPosef primaryPose, float primaryWidth, float primaryHeight,
                               float arcRadiusM, float primaryRadius, int primaryCurved,
                               const XrMultiScreenDesc* extras, int extraCount,
                               XrMultiScreenPlacement* outPlacements, int maxOut) {
    Vec3 origin = { 0.0f, 0.0f, 0.0f };
    float curve = (primaryCurved && primaryRadius > 0.05f && arcRadiusM > 0.05f)
            ? (arcRadiusM / primaryRadius) : 0.0f;
    if (curve > 1.0f) curve = 1.0f;
    return xrMultiScreenComputeLayoutWithOverrides(
            primaryPose, primaryWidth, primaryHeight, arcRadiusM, primaryRadius, primaryCurved,
            curve, primaryCurved ? 1 : 0, origin, extras, extraCount, NULL,
            outPlacements, maxOut);
}

// ============================================================================
// Picking (surfaces + overlap + handles)
// ============================================================================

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
                if (dist > 0.0f && (dist < bestDist - 1e-4f
                        || (fabsf(dist - bestDist) <= 1e-4f && e->screenIndex > bestScreen))) {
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

static int hoverIsHandle(int hover) {
    return (hover == HOVER_CORNER || hover == HOVER_BAR) ? 1 : 0;
}

static int candidateWinsPick(float dist, int hover, int screenIdx,
                             float bestDist, int bestHover, int bestScreen) {
    if (bestScreen < 0) {
        return 1;
    }
    if (dist < bestDist - 1e-4f) {
        return 1;
    }
    if (fabsf(dist - bestDist) <= 1e-4f) {
        int candH = hoverIsHandle(hover);
        int bestH = hoverIsHandle(bestHover);
        if (candH != bestH) {
            return candH > bestH;
        }
        return screenIdx > bestScreen;
    }
    return 0;
}

int xrMultiScreenPickWithHandles(XrPosef aim, XrPosef primaryPose, float primaryWidth,
                                 float primaryHeight, float primaryRadius, int primaryCurved,
                                 float primaryCornerSide, int allowBar, int allowExtraCorners,
                                 const XrMultiScreenPlacement* extras, int extraCount,
                                 XrMultiScreenPickResult* out) {
    if (out == NULL) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    out->hoverKind = HOVER_NONE;

    XrMultiScreenPickResult bestDirect;
    memset(&bestDirect, 0, sizeof(bestDirect));
    bestDirect.screenIndex = -1;
    bestDirect.hoverKind = HOVER_NONE;
    bestDirect.dist = FLT_MAX;

    XrMultiScreenPickResult bestHalo;
    memset(&bestHalo, 0, sizeof(bestHalo));
    bestHalo.screenIndex = -1;
    bestHalo.hoverKind = HOVER_NONE;
    bestHalo.dist = FLT_MAX;

    // 1. Primary screen (screenIndex 0)
    float pu = 0.0f, pv = 0.0f;
    if (primaryWidth > 1e-4f && primaryHeight > 1e-4f
            && screenPick(aim, primaryPose, primaryWidth, primaryHeight,
                          primaryRadius, primaryCurved, &pu, &pv)) {
        int corner = 0;
        int hv = hostScreenHoverTest(pu, pv, primaryWidth, primaryHeight,
                                     primaryCornerSide, allowBar, &corner);
        if (hv != HOVER_NONE) {
            Vec3 pt = screenPoint(pu, pv, primaryPose, primaryWidth, primaryHeight,
                                  primaryRadius, primaryCurved);
            float dist = rayHitDistance(aim, pt);
            if (dist > 0.0f) {
                if (hv == HOVER_HALO) {
                    if (dist < bestHalo.dist) {
                        bestHalo.hit = 1;
                        bestHalo.screenIndex = 0;
                        bestHalo.hoverKind = HOVER_HALO;
                        bestHalo.u = pu;
                        bestHalo.v = pv;
                        bestHalo.dist = dist;
                    }
                }
                else if (candidateWinsPick(dist, hv, 0, bestDirect.dist,
                                           bestDirect.hoverKind, bestDirect.screenIndex)) {
                    bestDirect.hit = 1;
                    bestDirect.screenIndex = 0;
                    bestDirect.hoverKind = hv;
                    bestDirect.corner = corner;
                    bestDirect.u = pu;
                    bestDirect.v = pv;
                    bestDirect.dist = dist;
                }
            }
        }
    }

    // 2. All active extra screens (screenIndex >= 1)
    if (extras != NULL && extraCount > 0) {
        for (int i = 0; i < extraCount; i++) {
            const XrMultiScreenPlacement* e = &extras[i];
            if (e->width <= 1e-4f || e->height <= 1e-4f) {
                continue;
            }
            float su = 0.0f, sv = 0.0f;
            if (!screenPick(aim, e->pose, e->width, e->height, e->radius, e->curved, &su, &sv)) {
                continue;
            }
            float cSide = allowExtraCorners ? (e->width * CORNER_FRAC) : 0.0f;
            int corner = 0;
            int hv = hostScreenHoverTest(su, sv, e->width, e->height, cSide, allowBar, &corner);
            if (hv == HOVER_NONE) {
                continue;
            }
            Vec3 pt = screenPoint(su, sv, e->pose, e->width, e->height, e->radius, e->curved);
            float dist = rayHitDistance(aim, pt);
            if (!(dist > 0.0f)) {
                continue;
            }
            if (hv == HOVER_HALO) {
                if (dist < bestHalo.dist) {
                    bestHalo.hit = 1;
                    bestHalo.screenIndex = e->screenIndex;
                    bestHalo.hoverKind = HOVER_HALO;
                    bestHalo.u = su;
                    bestHalo.v = sv;
                    bestHalo.dist = dist;
                }
            }
            else if (candidateWinsPick(dist, hv, e->screenIndex, bestDirect.dist,
                                       bestDirect.hoverKind, bestDirect.screenIndex)) {
                bestDirect.hit = 1;
                bestDirect.screenIndex = e->screenIndex;
                bestDirect.hoverKind = hv;
                bestDirect.corner = corner;
                bestDirect.u = su;
                bestDirect.v = sv;
                bestDirect.dist = dist;
            }
        }
    }

    if (bestDirect.hit) {
        *out = bestDirect;
        return 1;
    }
    if (bestHalo.hit) {
        *out = bestHalo;
        return 1;
    }
    return 0;
}

// ============================================================================
// Gaze-priority sorting & back-to-front draw ordering
// ============================================================================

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

static float viewerCenterDistM(Vec3 headPos, XrPosef pose) {
    Vec3 p = { pose.position.x, pose.position.y, pose.position.z };
    Vec3 d = vecSub(p, headPos);
    return sqrtf(vecDot(d, d));
}

int xrMultiScreenOrderBackToFront(Vec3 headPos, Vec3 headForward,
                                  int hoveredScreenIndex, int activeScreenIndex,
                                  XrPosef primaryPose,
                                  const XrMultiScreenPlacement* placements, int count,
                                  XrMultiScreenDrawItem* outItems, int maxOut) {
    if (outItems == NULL || maxOut <= 0) {
        return 0;
    }
    int n = (placements != NULL && count > 0)
            ? (count > XR_MAX_EXTRA_SCREENS ? XR_MAX_EXTRA_SCREENS : count) : 0;

    // 1. Compute gaze-priority rank (0 = highest priority) for every extra screen.
    //    If an extra screen is actively grabbed/adjusted, treat it as #1 priority.
    int prioTarget = activeScreenIndex > 0 ? activeScreenIndex : hoveredScreenIndex;
    int prioOrder[XR_MAX_EXTRA_SCREENS];
    int prioRankByPlacement[XR_MAX_EXTRA_SCREENS];
    for (int i = 0; i < n; i++) {
        prioRankByPlacement[i] = i;
    }
    if (n > 0) {
        xrMultiScreenSortPriority(headPos, headForward, prioTarget, placements, n, prioOrder);
        for (int rank = 0; rank < n; rank++) {
            prioRankByPlacement[prioOrder[rank]] = rank;
        }
    }

    // 2. Assemble primary + all extra screens.
    XrMultiScreenDrawItem items[1 + XR_MAX_EXTRA_SCREENS];
    int total = 0;
    items[total].isPrimary = 1;
    items[total].placementIndex = -1;
    items[total].screenIndex = 0;
    items[total].distM = viewerCenterDistM(headPos, primaryPose);
    items[total].gazePriority = -1;
    total++;

    for (int i = 0; i < n; i++) {
        items[total].isPrimary = 0;
        items[total].placementIndex = i;
        items[total].screenIndex = placements[i].screenIndex;
        items[total].distM = viewerCenterDistM(headPos, placements[i].pose);
        items[total].gazePriority = prioRankByPlacement[i];
        total++;
    }

    // 3. Insertion sort descending by distM (back-to-front: farthest first, nearest last).
    //    Tie-break within 1e-4 m: primary first (0), then ascending screenIndex (so higher
    //    screenIndex is drawn later/on top, matching xrMultiScreenPickWithHandles tie-break).
    for (int i = 1; i < total; i++) {
        XrMultiScreenDrawItem key = items[i];
        int j = i - 1;
        while (j >= 0) {
            const XrMultiScreenDrawItem* prev = &items[j];
            int keyEarlier = (key.distM > prev->distM + 1e-4f)
                    || (fabsf(key.distM - prev->distM) <= 1e-4f
                        && key.screenIndex < prev->screenIndex);
            if (!keyEarlier) {
                break;
            }
            items[j + 1] = items[j];
            j--;
        }
        items[j + 1] = key;
    }

    int emit = total < maxOut ? total : maxOut;
    memcpy(outItems, items, (size_t)emit * sizeof(outItems[0]));
    return emit;
}

// ============================================================================
// Procedural thin hover outline & default move-bar fallback art (premultiplied)
// ============================================================================

static float clamp01f(float v) {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

void xrMultiScreenBuildHoverOutlineRGBA(unsigned char* outRgba, int width, int height) {
    if (outRgba == NULL || width <= 8 || height <= 8) {
        return;
    }
    memset(outRgba, 0, (size_t)width * (size_t)height * 4);

    // Thin, quiet cool-white hairline border matching the primary screen's restrained
    // visual language: ~1.8 px crisp inner hairline (~38% alpha) with a delicate dark
    // outer contrast rim (~26% alpha) so it stays subtle on dark desktops and cleanly
    // legible on bright white pages without dominating the view.
    const float margin = 2.5f;
    const float radius = 4.0f;
    const float halfW = (float)width * 0.5f - margin;
    const float halfH = (float)height * 0.5f - margin;
    const float cx = (float)width * 0.5f;
    const float cy = (float)height * 0.5f;
    const float strokeHalf = 0.9f;  // ~1.8 px crisp hairline
    const float feather = 0.9f;
    const float peakAlpha = 0.38f;  // Subtle, never bright opaque white

    for (int y = 0; y < height; y++) {
        float py = (float)y + 0.5f;
        float qy = fabsf(py - cy) - (halfH - radius);
        float my = qy > 0.0f ? qy : 0.0f;
        for (int x = 0; x < width; x++) {
            float px = (float)x + 0.5f;
            float qx = fabsf(px - cx) - (halfW - radius);
            float mx = qx > 0.0f ? qx : 0.0f;
            float outside = sqrtf(mx * mx + my * my);
            float inside = qx > qy ? qx : qy;
            if (inside > 0.0f) inside = 0.0f;
            float sdf = outside + inside - radius; // 0 right on rounded rect perimeter
            float dist = fabsf(sdf);

            // Crisp cool-white hairline core centered at sdf == 0
            float core = clamp01f((strokeHalf - dist) / feather + 0.5f);
            float whiteA = core * peakAlpha;

            // Whisper-subtle dark outer contrast rim (centered ~1.4 px outside core)
            float darkDist = fabsf(sdf - 1.4f);
            float darkCov = clamp01f((0.75f - darkDist) / 0.85f + 0.5f);
            float darkA = darkCov * 0.26f * (1.0f - core);

            // Porter-Duff composite white core over dark contrast rim (premultiplied RGBA8)
            float outA = whiteA + darkA * (1.0f - whiteA);
            outA = clamp01f(outA);
            float pr = 236.0f * whiteA + 10.0f * darkA * (1.0f - whiteA);
            float pg = 240.0f * whiteA + 13.0f * darkA * (1.0f - whiteA);
            float pb = 246.0f * whiteA + 20.0f * darkA * (1.0f - whiteA);

            unsigned char* p = outRgba + ((size_t)y * (size_t)width + (size_t)x) * 4;
            p[0] = (unsigned char)roundf(pr < 0.0f ? 0.0f : (pr > 255.0f ? 255.0f : pr));
            p[1] = (unsigned char)roundf(pg < 0.0f ? 0.0f : (pg > 255.0f ? 255.0f : pg));
            p[2] = (unsigned char)roundf(pb < 0.0f ? 0.0f : (pb > 255.0f ? 255.0f : pb));
            p[3] = (unsigned char)roundf(255.0f * outA);
        }
    }
}

void xrMultiScreenBuildDefaultMoveBarRGBA(unsigned char* outRgba, int width, int height) {
    if (outRgba == NULL || width <= 16 || height <= 16) {
        return;
    }
    memset(outRgba, 0, (size_t)width * (size_t)height * 4);

    // Subtle frosted dark pill with hairline rim and centered grip bar, matching Palette surface.
    const float padX = 24.0f;
    const float padY = 12.0f;
    const float halfW = (float)width * 0.5f - padX;
    const float halfH = (float)height * 0.5f - padY;
    const float radius = halfH;
    const float cx = (float)width * 0.5f;
    const float cy = (float)height * 0.5f;

    const float gripHalfW = 48.0f;
    const float gripHalfH = 4.0f;

    for (int y = 0; y < height; y++) {
        float py = (float)y + 0.5f;
        float qy = fabsf(py - cy) - (halfH - radius);
        float my = qy > 0.0f ? qy : 0.0f;
        for (int x = 0; x < width; x++) {
            float px = (float)x + 0.5f;
            float qx = fabsf(px - cx) - (halfW - radius);
            float mx = qx > 0.0f ? qx : 0.0f;
            float outside = sqrtf(mx * mx + my * my);
            float inside = qx > qy ? qx : qy;
            if (inside > 0.0f) inside = 0.0f;
            float sdf = outside + inside - radius;

            float fillCov = clamp01f(0.5f - sdf);
            float rimCov = clamp01f(1.25f - fabsf(sdf + 0.75f));

            // Base pill #161A22 at 82% alpha
            float r = 22.0f, g = 26.0f, b = 34.0f, a = 0.82f * fillCov;
            // Subtle white rim
            float rimA = 0.24f * rimCov;
            r = r * (1.0f - rimA) + 236.0f * rimA;
            g = g * (1.0f - rimA) + 240.0f * rimA;
            b = b * (1.0f - rimA) + 246.0f * rimA;
            a = a + rimA * (1.0f - a);

            // Centered grip pill
            float gx = fabsf(px - cx) - (gripHalfW - gripHalfH);
            float gy = fabsf(py - cy);
            float gmx = gx > 0.0f ? gx : 0.0f;
            float gSdf = sqrtf(gmx * gmx + gy * gy) - gripHalfH;
            float gripCov = clamp01f(0.5f - gSdf);
            if (gripCov > 0.0f) {
                float ga = 0.65f * gripCov;
                r = r * (1.0f - ga) + 236.0f * ga;
                g = g * (1.0f - ga) + 240.0f * ga;
                b = b * (1.0f - ga) + 246.0f * ga;
                a = a + ga * (1.0f - a);
            }

            a = clamp01f(a);
            unsigned char* p = outRgba + ((size_t)y * (size_t)width + (size_t)x) * 4;
            p[0] = (unsigned char)roundf(r * a);
            p[1] = (unsigned char)roundf(g * a);
            p[2] = (unsigned char)roundf(b * a);
            p[3] = (unsigned char)roundf(255.0f * a);
        }
    }
}
