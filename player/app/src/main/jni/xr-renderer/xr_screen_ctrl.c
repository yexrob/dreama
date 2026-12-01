// Screen manipulation, continuous curvature geometry, layer-budget predicates,
// and local-playback input decision state machine (ux-spec.md §6.4, §6.5, §6.12).
#include "xr_screen_ctrl.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

const float SCREEN_FOV_DETENTS[SCREEN_FOV_DETENT_COUNT] = { 40.0f, 50.0f, 62.0f, 80.0f };
const float SCREEN_DIST_DETENTS[SCREEN_DIST_DETENT_COUNT] = { SCREEN_DIST_COMFORT_M, 2.0f, 3.0f, 5.0f };

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

float screenClampFov(float fovDeg) {
    return clampf(fovDeg, SCREEN_FOV_MIN_DEG, SCREEN_FOV_MAX_DEG);
}

float screenClampDistFov(float fovDeg) {
    return clampf(fovDeg, SCREEN_DIST_FOV_MIN_DEG, SCREEN_DIST_FOV_MAX_DEG);
}

float screenClampDist(float distM) {
    return clampf(distM, SCREEN_DIST_MIN_M, SCREEN_DIST_MAX_M);
}

float screenStreamClampDist(float distM) {
    return clampf(distM, SCREEN_STREAM_DIST_MIN_M, SCREEN_STREAM_DIST_MAX_M);
}

float screenStreamClampFov(float fovDeg) {
    return clampf(fovDeg, SCREEN_STREAM_FOV_MIN_DEG, SCREEN_STREAM_FOV_MAX_DEG);
}

float screenStreamClampWidth(float widthM) {
    return clampf(widthM, SCREEN_STREAM_MIN_WIDTH, SCREEN_STREAM_MAX_WIDTH);
}

float screenClampLocalSizeTarget(float startFovDeg, float rawTargetFovDeg) {
    float s = screenClampDistFov(startFovDeg);
    float lo = s < SCREEN_FOV_MIN_DEG ? s : SCREEN_FOV_MIN_DEG;
    float hi = s > SCREEN_FOV_MAX_DEG ? s : SCREEN_FOV_MAX_DEG;
    return clampf(rawTargetFovDeg, lo, hi);
}

float screenSizeSliderTargetFov(float startFovDeg, float startNorm, float curNorm, int localMedia) {
    float t = clampf(curNorm, 0.0f, 1.0f);
    if (!localMedia) {
        return SCREEN_STREAM_FOV_MIN_DEG
                + t * (SCREEN_STREAM_FOV_MAX_DEG - SCREEN_STREAM_FOV_MIN_DEG);
    }
    float s = screenClampDistFov(startFovDeg);
    if (s < SCREEN_FOV_MIN_DEG - 0.05f || s > SCREEN_FOV_MAX_DEG + 0.05f) {
        float dt = t - clampf(startNorm, 0.0f, 1.0f);
        float raw = s + dt * (SCREEN_FOV_MAX_DEG - SCREEN_FOV_MIN_DEG);
        return screenClampLocalSizeTarget(s, raw);
    }
    return SCREEN_FOV_MIN_DEG + t * (SCREEN_FOV_MAX_DEG - SCREEN_FOV_MIN_DEG);
}

float screenFlatWidth(float fovDeg, float distM) {
    float fov = clampf(fovDeg, 1.0f, 170.0f);
    float d = distM > 0.05f ? distM : 0.05f;
    float halfRad = fov * (float)M_PI / 360.0f;
    return 2.0f * d * tanf(halfRad);
}

float screenFovFromFlatWidth(float flatW, float distM) {
    if (flatW <= 1e-4f || distM <= 1e-4f) {
        return SCREEN_FOV_DEFAULT_DEG;
    }
    return 2.0f * atan2f(flatW * 0.5f, distM) * 180.0f / (float)M_PI;
}

float screenPhysicalRefFovDeg(float fovDeg, float distM) {
    float flatW = screenFlatWidth(fovDeg, distM);
    return screenClampDistFov(screenFovFromFlatWidth(flatW, SCREEN_DIST_DEFAULT_M));
}

float screenTransportScaleForDistance(float screenWidth, float distM) {
    if (screenWidth <= 1e-4f || distM <= 1e-4f) {
        return 1.0f;
    }
    float normalW = screenWidth * (1.0f - 2.0f * TRANSPORT_MARGIN_FRAC);
    float normalH = normalW * ((float)TRANSPORT_HEIGHT / (float)TRANSPORT_WIDTH);
    float minH = 2.0f * distM * tanf(TRANSPORT_MIN_ANGULAR_H_DEG * ((float)M_PI / 360.0f));
    if (normalH <= 1e-4f || minH <= normalH) {
        return 1.0f;
    }
    float scale = minH / normalH;
    return scale > TRANSPORT_MAX_DIST_SCALE ? TRANSPORT_MAX_DIST_SCALE : scale;
}

float screenHeadUiDistM(float baseM, float screenViewerDistM) {
    if (!(screenViewerDistM > 0.0f)) {
        return baseM;
    }
    float inFront = SCREEN_HEAD_UI_NEAR_FRAC * screenViewerDistM;
    if (inFront >= baseM) {
        return baseM;
    }
    return inFront > SCREEN_HEAD_UI_MIN_M ? inFront : SCREEN_HEAD_UI_MIN_M;
}

float screenSubtitlePhysicalScale(float curFovDeg, float distM) {
    if (curFovDeg <= 1e-3f || distM <= 1e-3f) {
        return 1.0f;
    }
    float refFov = screenPhysicalRefFovDeg(curFovDeg, distM);
    if (refFov <= 1e-3f) {
        return 1.0f;
    }
    float ratio = curFovDeg / refFov;
    if (ratio >= SUBTITLE_MIN_ANGULAR_FRAC) {
        return 1.0f;
    }
    float scale = SUBTITLE_MIN_ANGULAR_FRAC / (ratio > 1e-3f ? ratio : 1e-3f);
    return scale > SUBTITLE_MAX_DIST_SCALE ? SUBTITLE_MAX_DIST_SCALE : scale;
}

float screenNominalWidthFor(float keptW, float fovDeg, float distM) {
    float d = screenClampDist(distM);
    float f = screenClampDistFov(fovDeg);
    float shown = clampf(screenFlatWidth(f, d), SCREEN_NOMINAL_MIN_W, SCREEN_NOMINAL_MAX_W);
    if (!isfinite(keptW) || keptW <= 0.0f) {
        return shown;
    }
    float w = clampf(keptW, SCREEN_NOMINAL_MIN_W, SCREEN_NOMINAL_MAX_W);
    if (f <= SCREEN_DIST_FOV_MIN_DEG + SCREEN_NOMINAL_EDGE_TOL_DEG
            && w <= shown * (1.0f + SCREEN_NOMINAL_WIDTH_TOL)) {
        return w;
    }
    if (f >= SCREEN_DIST_FOV_MAX_DEG - SCREEN_NOMINAL_EDGE_TOL_DEG
            && w >= shown * (1.0f - SCREEN_NOMINAL_WIDTH_TOL)) {
        return w;
    }
    if (fabsf(w - shown) <= shown * SCREEN_NOMINAL_WIDTH_TOL) {
        return w;
    }
    return shown;
}

float screenKeptNominalWidth(float keptW, float fovDeg, float distM) {
    if (isfinite(keptW) && keptW > 0.0f) {
        return clampf(keptW, SCREEN_NOMINAL_MIN_W, SCREEN_NOMINAL_MAX_W);
    }
    return clampf(screenFlatWidth(screenClampDistFov(fovDeg), screenClampDist(distM)),
                  SCREEN_NOMINAL_MIN_W, SCREEN_NOMINAL_MAX_W);
}

float screenNominalWidthForPlacement(float keptW, float width, float placedDistM, float radius,
                                     int curved) {
    float d = screenClampDist(placedDistM);
    return screenNominalWidthFor(keptW, screenFovFromPlacement(width, d, radius, curved), d);
}

float screenNominalWidthAfterMove(float keptW, XrPosef screenPose, Vec3 head, float width,
                                  float radius, int curved) {
    return screenNominalWidthForPlacement(keptW, width, screenDistanceFrom(screenPose, head),
                                          radius, curved);
}

float screenFovForNominalWidth(float nominalW, float distM) {
    return screenClampDistFov(screenFovFromFlatWidth(nominalW, screenClampDist(distM)));
}

int screenApplyDistanceNominal(float nominalW, float curDistM, float targetDistM,
                               float* outFovDeg, float* outDistM) {
    float d0 = screenClampDist(curDistM);
    // The distance's own ends, 0.5 and 40 m, are the only limits: every screen reaches both
    // whatever its size, so "as far as it goes" is one place and resizing never moves it. The
    // nominal width is kept and shown at the angle it makes there, held to 12..110 deg (pushed
    // on out past 12 deg the screen grows to stay 12 deg wide, pulled on in past 110 it shrinks
    // to stay 110), so the distance never sticks and coming back puts back the angle it had.
    // Before, the 12 / 110 deg ends stopped the distance where they fell (a 50 deg screen at
    // 3 m could go no further than 13.3 m), and enlarging it then moved that far end.
    float target = isfinite(targetDistM) ? targetDistM : d0;
    float w = (isfinite(nominalW) && nominalW > 0.0f)
            ? clampf(nominalW, SCREEN_NOMINAL_MIN_W, SCREEN_NOMINAL_MAX_W)
            : screenFlatWidth(SCREEN_FOV_DEFAULT_DEG, d0);
    int hitLimit = 0;
    float dNew;
    if (target > d0 + 1e-6f && target >= SCREEN_DIST_MAX_M - 1e-4f) {
        dNew = SCREEN_DIST_MAX_M;
        hitLimit = 1;
    }
    else if (target < d0 - 1e-6f && target <= SCREEN_DIST_MIN_M + 1e-4f) {
        dNew = SCREEN_DIST_MIN_M;
        hitLimit = 1;
    }
    else {
        dNew = screenClampDist(target);
    }
    if (outFovDeg != NULL) {
        *outFovDeg = screenFovForNominalWidth(w, dNew);
    }
    if (outDistM != NULL) {
        *outDistM = dNew;
    }
    return hitLimit;
}

int screenApplyDistanceKeepingPhysicalWidth(float curFovDeg, float curDistM,
                                            float targetDistM,
                                            float* outFovDeg, float* outDistM) {
    float d0 = screenClampDist(curDistM);
    return screenApplyDistanceNominal(screenFlatWidth(screenClampDistFov(curFovDeg), d0), d0,
                                      targetDistM, outFovDeg, outDistM);
}

int screenDiagonalInches(float fovDeg, float distM) {
    float flatW = screenFlatWidth(fovDeg, distM);
    float diagM = flatW / SCREEN_DIAG_WIDTH_RATIO;
    return (int)roundf(diagM / SCREEN_METRES_PER_INCH);
}

int screenSizePresetIndex(float fovDeg) {
    for (int i = 0; i < SCREEN_FOV_DETENT_COUNT; i++) {
        if (fabsf(fovDeg - SCREEN_FOV_DETENTS[i]) <= 0.55f) {
            return i;
        }
    }
    return SCREEN_PRESET_NONE;
}

float screenSizeNorm(float fovDeg) {
    return clampf((fovDeg - SCREEN_FOV_MIN_DEG) / (SCREEN_FOV_MAX_DEG - SCREEN_FOV_MIN_DEG),
                  0.0f, 1.0f);
}

float screenDistNorm(float distM) {
    float d = screenClampDist(distM);
    return clampf(logf(d / SCREEN_DIST_MIN_M) / logf(SCREEN_DIST_MAX_M / SCREEN_DIST_MIN_M),
                  0.0f, 1.0f);
}

float screenDistanceFrom(XrPosef screenPose, Vec3 refPos) {
    Vec3 sp = { screenPose.position.x, screenPose.position.y, screenPose.position.z };
    Vec3 diff = vecSub(sp, refPos);
    float d = sqrtf(vecDot(diff, diff));
    return d >= 0.1f ? d : SCREEN_DIST_DEFAULT_M;
}

float screenPlacedDistanceFromOrigin(XrPosef screenPose) {
    Vec3 origin = { 0.0f, 0.0f, 0.0f };
    return screenDistanceFrom(screenPose, origin);
}

float screenViewDistStep(ScreenViewDist* s, XrPosef screenPose, Vec3 viewer) {
    Vec3 sp = { screenPose.position.x, screenPose.position.y, screenPose.position.z };
    Vec3 off = vecSub(sp, viewer);
    float d = sqrtf(vecDot(off, off));
    if (s == NULL) {
        return isfinite(d) && d > SCREEN_VIEW_DIST_MIN_M ? d : SCREEN_VIEW_DIST_MIN_M;
    }
    if (!isfinite(d)) {
        return s->valid ? s->heldM : SCREEN_DIST_DEFAULT_M;
    }
    if (d < SCREEN_VIEW_DIST_MIN_M) {
        d = SCREEN_VIEW_DIST_MIN_M;
    }
    if (!s->valid || !isfinite(s->heldM)) {
        s->screenPos = sp;
        s->heldM = d;
        s->valid = 1;
        return d;
    }
    float band = SCREEN_VIEW_DIST_BAND_FRAC * s->heldM;
    if (band < SCREEN_VIEW_DIST_BAND_MIN_M) {
        band = SCREEN_VIEW_DIST_BAND_MIN_M;
    }
    if (memcmp(&s->screenPos, &sp, sizeof(sp)) != 0) {
        Vec3 step = vecSub(sp, s->screenPos);
        float stepLen = sqrtf(vecDot(step, step));
        if (!(stepLen <= band)) {
            // Put somewhere else: the head's distance to it, exactly
            s->screenPos = sp;
            s->heldM = d;
            return d;
        }
        // Nudged: what is held moves by as much as the screen's own move changed the
        // distance from where the head is, so a stick push follows it exactly and a 1 mm
        // nudge never snaps it to the head's live distance
        Vec3 offOld = vecSub(s->screenPos, viewer);
        float dOld = sqrtf(vecDot(offOld, offOld));
        if (dOld < SCREEN_VIEW_DIST_MIN_M) {
            dOld = SCREEN_VIEW_DIST_MIN_M;
        }
        s->screenPos = sp;
        if (isfinite(dOld)) {
            s->heldM += d - dOld;
        }
        if (s->heldM < SCREEN_VIEW_DIST_MIN_M) {
            s->heldM = SCREEN_VIEW_DIST_MIN_M;
        }
    }
    if (d > s->heldM + band) {
        s->heldM = d - band;
    }
    else if (d < s->heldM - band) {
        s->heldM = d + band;
    }
    return s->heldM;
}

void screenSetDistStamp(ScreenSetDist* s, XrPosef screenPose, float distM) {
    if (s == NULL) {
        return;
    }
    if (!isfinite(distM) || distM <= 0.0f) {
        s->valid = 0;
        return;
    }
    s->screenPos = (Vec3){ screenPose.position.x, screenPose.position.y, screenPose.position.z };
    s->distM = distM;
    s->valid = 1;
}

float screenSetDistRead(const ScreenSetDist* s, XrPosef screenPose) {
    Vec3 sp = { screenPose.position.x, screenPose.position.y, screenPose.position.z };
    if (s != NULL && s->valid && memcmp(&s->screenPos, &sp, sizeof(sp)) == 0) {
        return s->distM;
    }
    return screenPlacedDistanceFromOrigin(screenPose);
}

float screenQuantizeCurve(float curve) {
    float c = clampf(curve, 0.0f, 1.0f);
    int pct = (int)roundf(c * 20.0f) * 5;
    return pct / 100.0f;
}

float screenCurvatureRadius(float distM, float curve) {
    if (curve <= SCREEN_CURVE_EPS) {
        return 0.0f;
    }
    float c = clampf(curve, SCREEN_CURVE_EPS, 1.0f);
    float d = distM > 0.05f ? distM : 0.05f;
    return d / c;
}

float screenCurvedArcWidth(float fovDeg, float distM, float curve) {
    float fov = clampf(fovDeg, 1.0f, 170.0f);
    float d = distM > 0.05f ? distM : 0.05f;
    if (curve <= SCREEN_CURVE_EPS) {
        return screenFlatWidth(fov, d);
    }
    float c = clampf(curve, SCREEN_CURVE_EPS, 1.0f);
    float R = d / c;
    float alpha = fov * (float)M_PI / 360.0f;
    float sinA = sinf(alpha);
    float cosA = cosf(alpha);
    float k = 1.0f - c;
    float disc = 1.0f - k * k * sinA * sinA;
    if (disc < 0.0f) {
        disc = 0.0f;
    }
    float sOverR = sqrtf(disc) - k * cosA;
    float beta = atan2f(sOverR * sinA, k + sOverR * cosA);
    return 2.0f * R * beta;
}

float screenFovFromPlacement(float width, float distM, float radius, int curved) {
    if (width <= 1e-4f || distM <= 1e-4f) {
        return SCREEN_FOV_DEFAULT_DEG;
    }
    if (!curved || radius <= 1e-4f) {
        return screenFovFromFlatWidth(width, distM);
    }
    float beta = cylinderAngle(width, radius) * 0.5f;
    float x = radius * sinf(beta);
    float zFromViewer = distM - radius * (1.0f - cosf(beta));
    return 2.0f * atan2f(x, zFromViewer) * 180.0f / (float)M_PI;
}

static void computePlacementInternal(float fovDeg, float distM, float curve,
                                     int cylinderSupported, int localWide,
                                     float* outWidth, float* outRadius) {
    float fov = localWide ? screenClampDistFov(fovDeg) : screenStreamClampFov(fovDeg);
    float d = distM > 0.05f ? distM : SCREEN_DIST_DEFAULT_M;
    float width;
    float radius;
    if (curve > SCREEN_CURVE_EPS && cylinderSupported) {
        radius = screenCurvatureRadius(d, curve);
        width = screenCurvedArcWidth(fov, d, curve);
    }
    else {
        radius = d * 4.0f;
        width = screenFlatWidth(fov, d);
    }
    float maxW = localWide ? SCREEN_LOCAL_MAX_WIDTH : SCREEN_STREAM_MAX_WIDTH;
    if (width < SCREEN_MIN_WIDTH) {
        width = SCREEN_MIN_WIDTH;
    }
    if (width > maxW) {
        width = maxW;
    }
    if (outWidth != NULL) {
        *outWidth = width;
    }
    if (outRadius != NULL) {
        *outRadius = radius;
    }
}

void screenPlacementForFov(float fovDeg, float distM, float curve, int cylinderSupported,
                           float* outWidth, float* outRadius) {
    computePlacementInternal(fovDeg, distM, curve, cylinderSupported, 0, outWidth, outRadius);
}

void screenPlacementForLocal(float fovDeg, float distM, float curve, int cylinderSupported,
                             float* outWidth, float* outRadius) {
    computePlacementInternal(fovDeg, distM, curve, cylinderSupported, 1, outWidth, outRadius);
}

void screenMigratePoseGeometryForMode(XrPosef screenPose, Vec3 refPos,
                                      float storedWidth, float storedRadius,
                                      float curve, int cylinderSupported, int localMedia,
                                      float* outWidth, float* outRadius) {
    float d = screenDistanceFrom(screenPose, refPos);
    int oldCurved = curve > SCREEN_CURVE_EPS && cylinderSupported && storedRadius > 1e-4f;
    float fovDeg = screenFovFromPlacement(storedWidth, d, storedRadius, oldCurved);
    computePlacementInternal(fovDeg, d, curve, cylinderSupported, localMedia ? 1 : 0,
                             outWidth, outRadius);
}

void screenMigratePoseGeometry(XrPosef screenPose, Vec3 refPos,
                               float storedWidth, float storedRadius,
                               float curve, int cylinderSupported,
                               float* outWidth, float* outRadius) {
    screenMigratePoseGeometryForMode(screenPose, refPos, storedWidth, storedRadius,
                                     curve, cylinderSupported, 0, outWidth, outRadius);
}

void screenApplyLocalDims(ScreenPlacementState* st, Vec3 headPos,
                          float fovDeg, float distM, float curve,
                          int cylinderSupported, int roomOn, float* outPanelCurve) {
    float fov = screenClampDistFov(fovDeg);
    float dist = screenClampDist(distM);
    float qCurve = screenQuantizeCurve(curve);
    if (outPanelCurve != NULL) {
        *outPanelCurve = qCurve;
    }
    if (!st->placementValid || roomOn) {
        return;
    }
    Vec3 sp = { st->screenPose.position.x, st->screenPose.position.y, st->screenPose.position.z };
    Vec3 diff = vecSub(sp, headPos);
    float len = sqrtf(vecDot(diff, diff));
    Vec3 dir = len > 0.05f ? vecNorm(diff) : (Vec3){ 0.0f, 0.0f, -1.0f };
    st->screenPose.position.x = headPos.x + dir.x * dist;
    st->screenPose.position.y = headPos.y + dir.y * dist;
    st->screenPose.position.z = headPos.z + dir.z * dist;
    screenPlacementForLocal(fov, dist, qCurve, cylinderSupported,
                            &st->screenWidth, &st->screenRadius);
    st->poseDirty = 1;
}

int screenUpdatePlacementForMode(ScreenPlacementState* st, Vec3 headPos,
                                 float distance, float quadWidth, float curvature,
                                 int cylinderSupported, int localMedia, int* outMigrated) {
    if (outMigrated != NULL) {
        *outMigrated = 0;
    }
    float effDist = localMedia ? screenClampDist(distance) : screenStreamClampDist(distance);
    int sliderMoved = st->sliderSeen
            && (fabsf(distance - st->lastDistance) > 1e-4f
                || fabsf(quadWidth - st->lastQuadWidth) > 1e-4f);
    int reseeded = !st->placementValid || sliderMoved;

    if (reseeded) {
        memset(&st->screenPose, 0, sizeof(st->screenPose));
        st->screenPose.orientation.w = 1.0f;
        st->screenPose.position.z = -effDist;
        float fovDeg = screenFovFromFlatWidth(quadWidth, effDist);
        computePlacementInternal(fovDeg, effDist, curvature, cylinderSupported,
                                 localMedia ? 1 : 0, &st->screenWidth, &st->screenRadius);
        st->placementValid = 1;
        st->poseNeedsCurveMigration = 0;
        st->grabMode = GRAB_NONE;
        st->poseDirty = 1;
    }
    else if (st->poseNeedsCurveMigration) {
        st->poseNeedsCurveMigration = 0;
        float newW = st->screenWidth;
        float newR = st->screenRadius;
        screenMigratePoseGeometryForMode(st->screenPose, headPos, st->screenWidth, st->screenRadius,
                                         curvature, cylinderSupported, localMedia, &newW, &newR);
        if (fabsf(newW - st->screenWidth) > 1e-3f
                || fabsf(newR - st->screenRadius) > 1e-3f) {
            st->screenWidth = newW;
            st->screenRadius = newR;
            st->poseDirty = 1;
            if (outMigrated != NULL) {
                *outMigrated = 1;
            }
        }
    }

    st->lastDistance = distance;
    st->lastQuadWidth = quadWidth;
    st->sliderSeen = 1;
    return reseeded;
}

int screenUpdatePlacement(ScreenPlacementState* st, Vec3 headPos,
                          float distance, float quadWidth, float curvature,
                          int cylinderSupported, int* outMigrated) {
    return screenUpdatePlacementForMode(st, headPos, distance, quadWidth, curvature,
                                        cylinderSupported, 0, outMigrated);
}

static XrPosef localOffsetPose(XrPosef base, Vec3 local) {
    Vec3 off = quatRotate(base.orientation, local);
    XrPosef out;
    out.orientation = base.orientation;
    out.position.x = base.position.x + off.x;
    out.position.y = base.position.y + off.y;
    out.position.z = base.position.z + off.z;
    return out;
}

float screenClampTransportYieldVFrac(float yieldVFrac) {
    if (!(yieldVFrac > 0.0f)) {
        return 0.0f;
    }
    return yieldVFrac > TRANSPORT_YIELD_VFRAC_MAX ? TRANSPORT_YIELD_VFRAC_MAX : yieldVFrac;
}

int screenCurvedStripScaled(XrPosef screenPose, float screenWidth, float screenHeight,
                            float screenRadius, float marginFrac, float texAspect,
                            float proudM, float yieldVFrac, float barScale, CurvedStrip* out) {
    if (out == NULL || screenWidth <= 1e-4f || screenHeight <= 1e-4f
            || screenRadius <= 1e-4f || texAspect <= 1e-4f) {
        return 0;
    }
    float scale = barScale > 1.0f ? barScale : 1.0f;
    if (scale > TRANSPORT_MAX_DIST_SCALE) {
        scale = TRANSPORT_MAX_DIST_SCALE;
    }
    float fit = cylinderFit(screenWidth, screenRadius);
    float drawnW = screenWidth * fit;
    float drawnH = screenHeight * fit;
    float videoAngle = cylinderAngle(screenWidth, screenRadius);
    float stripAngle = (1.0f - 2.0f * marginFrac) * videoAngle * scale;
    if (stripAngle > CYLINDER_MAX_ANGLE) {
        stripAngle = CYLINDER_MAX_ANGLE;
    }
    if (stripAngle <= 1e-4f) {
        return 0;
    }
    float r = screenRadius - proudM;
    if (r < 0.05f) {
        r = 0.05f;
    }
    float stripH = (r * stripAngle) / texAspect;
    float yShift = screenClampTransportYieldVFrac(yieldVFrac) * drawnH;
    float yCenter = -drawnH * 0.5f + stripH * 0.5f + drawnW * marginFrac - yShift;
    Vec3 axisLocal = { 0.0f, yCenter, screenRadius };
    out->axisPose = localOffsetPose(screenPose, axisLocal);
    out->radius = r;
    out->centralAngle = stripAngle;
    out->aspectRatio = texAspect;
    return 1;
}

int screenCurvedStripYielded(XrPosef screenPose, float screenWidth, float screenHeight,
                             float screenRadius, float marginFrac, float texAspect,
                             float proudM, float yieldVFrac, CurvedStrip* out) {
    return screenCurvedStripScaled(screenPose, screenWidth, screenHeight, screenRadius,
                                   marginFrac, texAspect, proudM, yieldVFrac, 1.0f, out);
}

int screenCurvedStrip(XrPosef screenPose, float screenWidth, float screenHeight,
                      float screenRadius, float marginFrac, float texAspect,
                      float proudM, CurvedStrip* out) {
    return screenCurvedStripScaled(screenPose, screenWidth, screenHeight, screenRadius,
                                   marginFrac, texAspect, proudM, 0.0f, 1.0f, out);
}

float screenCurvedChordZ(float radius, float halfAngle) {
    if (radius <= 1e-4f) {
        return 0.0f;
    }
    float a = clampf(fabsf(halfAngle), 0.0f, (float)M_PI * 0.49f);
    return radius * (1.0f - cosf(a));
}

int screenTransportBarHitScaled(float u, float v, float videoAspect, float yieldVFrac, float barScale) {
    if (videoAspect <= 1e-4f) {
        return 0;
    }
    float scale = barScale > 1.0f ? barScale : 1.0f;
    if (scale > TRANSPORT_MAX_DIST_SCALE) {
        scale = TRANSPORT_MAX_DIST_SCALE;
    }
    float margin = TRANSPORT_MARGIN_FRAC;
    float barUWidth = (1.0f - 2.0f * margin) * scale;
    float uMin = 0.5f - barUWidth * 0.5f;
    float uMax = 0.5f + barUWidth * 0.5f;
    float stripH = barUWidth
            * ((float)TRANSPORT_HEIGHT / (float)TRANSPORT_WIDTH) * videoAspect;
    float yOff = screenClampTransportYieldVFrac(yieldVFrac);
    float bottom = 1.0f - margin * videoAspect + yOff;
    float top = bottom - stripH;
    float slack = stripH * 0.35f;
    return u >= uMin && u <= uMax && v >= top - slack && v <= bottom + slack;
}

int screenTransportBarHitYielded(float u, float v, float videoAspect, float yieldVFrac) {
    return screenTransportBarHitScaled(u, v, videoAspect, yieldVFrac, 1.0f);
}

int screenTransportBarHit(float u, float v, float videoAspect) {
    return screenTransportBarHitScaled(u, v, videoAspect, 0.0f, 1.0f);
}

static XrQuaternionf orientFromYawPitchRoll(float yaw, float pitch, float roll) {
    Vec3 up = { 0.0f, 1.0f, 0.0f };
    Vec3 right = { 1.0f, 0.0f, 0.0f };
    Vec3 fwd = { 0.0f, 0.0f, 1.0f };
    XrQuaternionf q = quatMul(axisAngleQuat(up, yaw), axisAngleQuat(right, -pitch));
    return quatNorm(quatMul(q, axisAngleQuat(fwd, roll)));
}

int screenFaceViewerActive(int localMedia, int inRoom, int faceViewerPref) {
    return (localMedia && !inRoom && faceViewerPref) ? 1 : 0;
}

Vec3 screenPlacementOrigin(void) {
    Vec3 origin = { 0.0f, 0.0f, 0.0f };
    return origin;
}

float screenPoseYaw(XrQuaternionf q) {
    Vec3 back = { 0.0f, 0.0f, 1.0f };
    Vec3 fwd = quatRotate(q, back);
    if (fwd.x * fwd.x + fwd.z * fwd.z > 1e-6f) {
        return atan2f(fwd.x, fwd.z);
    }
    Vec3 rightLocal = { 1.0f, 0.0f, 0.0f };
    Vec3 r = quatRotate(q, rightLocal);
    if (r.x * r.x + r.z * r.z > 1e-6f) {
        return atan2f(-r.z, r.x);
    }
    return 0.0f;
}

float screenPosePitch(XrQuaternionf q) {
    Vec3 back = { 0.0f, 0.0f, 1.0f };
    Vec3 fwd = quatRotate(q, back);
    return atan2f(fwd.y, sqrtf(fwd.x * fwd.x + fwd.z * fwd.z));
}

float screenPoseRoll(XrQuaternionf q) {
    float yaw = screenPoseYaw(q);
    float pitch = screenPosePitch(q);
    XrQuaternionf level = orientFromYawPitchRoll(yaw, pitch, 0.0f);
    XrQuaternionf twist = quatMul(quatConj(level), q);
    if (twist.w < 0.0f) {
        twist.z = -twist.z;
        twist.w = -twist.w;
    }
    return 2.0f * atan2f(twist.z, twist.w);
}

float screenAutoFacingYaw(Vec3 screenPos, Vec3 refPos, float fallbackYaw) {
    float hx = refPos.x - screenPos.x;
    float hz = refPos.z - screenPos.z;
    return (hx * hx + hz * hz > 1e-6f) ? atan2f(hx, hz) : fallbackYaw;
}

float screenAutoFacingPitch(Vec3 screenPos, Vec3 refPos) {
    Vec3 toRef = vecSub(refPos, screenPos);
    float horiz = sqrtf(toRef.x * toRef.x + toRef.z * toRef.z);
    if (horiz * horiz + toRef.y * toRef.y < 1e-8f) {
        return 0.0f;
    }
    return atan2f(toRef.y, horiz);
}

XrQuaternionf screenComputeFacingOrientation(Vec3 screenPos, Vec3 refPos,
                                             float tiltOffsetRad, float rollRad,
                                             float fallbackYaw) {
    float yaw = screenAutoFacingYaw(screenPos, refPos, fallbackYaw);
    float autoPitch = screenAutoFacingPitch(screenPos, refPos);
    // Keep total pitch just inside +/- 90 deg so yaw and roll remain well-defined
    float pitch = clampf(autoPitch + tiltOffsetRad, -1.52f, 1.52f);
    return orientFromYawPitchRoll(yaw, pitch, rollRad);
}

XrQuaternionf screenOrientFaceViewer(Vec3 screenPos, Vec3 headPos, float fallbackYaw) {
    return screenComputeFacingOrientation(screenPos, headPos, 0.0f, 0.0f, fallbackYaw);
}

XrQuaternionf screenOrientVertical(Vec3 screenPos, Vec3 headPos, float fallbackYaw) {
    float yaw = screenAutoFacingYaw(screenPos, headPos, fallbackYaw);
    return orientFromYawPitchRoll(yaw, 0.0f, 0.0f);
}

void screenApplyFaceViewerPose(XrPosef* pose, Vec3 refPos, float tiltOffsetRad, int faceActive) {
    if (pose == NULL || !faceActive) {
        return;
    }
    Vec3 pos = { pose->position.x, pose->position.y, pose->position.z };
    float fallbackYaw = screenPoseYaw(pose->orientation);
    float roll = screenPoseRoll(pose->orientation);
    pose->orientation = screenComputeFacingOrientation(pos, refPos, tiltOffsetRad, roll, fallbackYaw);
}

void screenRestorePoseOrientation(XrPosef* pose, Vec3 refPos, int faceActive,
                                  int hasExplicitPitch, float maxTiltRad,
                                  float* outTiltOffsetRad) {
    if (pose == NULL || !faceActive) {
        return;
    }
    float tiltOffset = 0.0f;
    if (hasExplicitPitch) {
        // R8: Explicit pitch flag guarantees deliberate savedPitch == 0 (cog Tilt cancelling
        // auto-pitch) is recovered accurately instead of being misclassified as legacy data.
        tiltOffset = screenCogReadTiltRad(*pose, refPos, 1, maxTiltRad);
    }
    else {
        float savedPitch = screenPosePitch(pose->orientation);
        tiltOffset = (fabsf(savedPitch) > 1e-4f)
                ? screenCogReadTiltRad(*pose, refPos, 1, maxTiltRad)
                : 0.0f;
    }
    if (outTiltOffsetRad != NULL) {
        *outTiltOffsetRad = tiltOffset;
    }
    screenApplyFaceViewerPose(pose, refPos, tiltOffset, 1);
}

void screenRestoreSavedPose(XrPosef* pose, int faceActive, int hasExplicitPitch,
                            int hasFaceRef, Vec3 savedFaceRef, float maxTiltRad,
                            float* outTiltOffsetRad, Vec3* outFaceRef) {
    Vec3 ref = screenPlacementOrigin();
    int ownRef = hasFaceRef && hasExplicitPitch
            && isfinite(savedFaceRef.x) && isfinite(savedFaceRef.y) && isfinite(savedFaceRef.z);
    if (ownRef) {
        ref = savedFaceRef;
    }
    if (outFaceRef != NULL) {
        *outFaceRef = ref;
    }
    if (pose == NULL || !faceActive) {
        return;
    }
    if (!ownRef) {
        // Saved without a reference (by main, or before the flag): re-aimed at the origin
        // exactly as main restores it
        screenRestorePoseOrientation(pose, ref, faceActive, hasExplicitPitch ? 1 : 0, maxTiltRad,
                                     outTiltOffsetRad);
        return;
    }
    if (outTiltOffsetRad != NULL) {
        *outTiltOffsetRad = screenCogReadTiltRad(*pose, ref, 1, maxTiltRad);
    }
}

void screenToggleFaceViewerPose(XrPosef* pose, Vec3 refPos, float tiltOffsetRad, int enabled) {
    if (pose == NULL) {
        return;
    }
    Vec3 pos = { pose->position.x, pose->position.y, pose->position.z };
    float fallbackYaw = screenPoseYaw(pose->orientation);
    float roll = screenPoseRoll(pose->orientation);
    if (enabled) {
        pose->orientation = screenComputeFacingOrientation(pos, refPos, tiltOffsetRad, roll, fallbackYaw);
    }
    else {
        float yaw = screenAutoFacingYaw(pos, refPos, fallbackYaw);
        pose->orientation = orientFromYawPitchRoll(yaw, clampf(tiltOffsetRad, -1.52f, 1.52f), roll);
    }
}

XrPosef screenRecentrePose(XrPosef screen, int faceActive) {
    return screenRecentrePoseFrom(screen, faceActive, screenPlacementOrigin());
}

XrPosef screenRecentrePoseFrom(XrPosef screen, int faceActive, Vec3 faceRef) {
    XrPosef out = poseRecentred(screen);
    if (!faceActive) {
        return out;
    }
    // A1: Keep main's poseRecentred height (out.position.y == screen.position.y) and preserve
    // the user's cog Tilt offset and Rotate roll while re-orienting via the shared facing helper.
    // The offset is read against the point the screen faces now; the recentred screen faces the
    // origin, where recentring puts the head.
    Vec3 refPos = screenPlacementOrigin();
    Vec3 oldPos = { screen.position.x, screen.position.y, screen.position.z };
    Vec3 newPos = { out.position.x, out.position.y, out.position.z };
    float tiltOffset = screenPosePitch(screen.orientation) - screenAutoFacingPitch(oldPos, faceRef);
    float roll = screenPoseRoll(screen.orientation);
    out.orientation = screenComputeFacingOrientation(newPos, refPos, tiltOffset, roll, 0.0f);
    return out;
}

Vec3 screenFaceRefAfterDrag(const ScreenLevel* level, Vec3 prevRef, Vec3 headNow) {
    if (level == NULL || !level->active || level->mode != SCREEN_DRAG_FACE
            || !isfinite(headNow.x) || !isfinite(headNow.y) || !isfinite(headNow.z)) {
        return prevRef;
    }
    return headNow;
}

float screenCogReadTiltRad(XrPosef screenPose, Vec3 refPos, int faceActive, float maxTiltRad) {
    float pitch = screenPosePitch(screenPose.orientation);
    if (!faceActive) {
        return pitch;
    }
    Vec3 pos = { screenPose.position.x, screenPose.position.y, screenPose.position.z };
    float offset = pitch - screenAutoFacingPitch(pos, refPos);
    return clampf(offset, -maxTiltRad, maxTiltRad);
}

void screenCogApplyTiltRad(XrPosef* screenPose, Vec3 refPos, int faceActive,
                           float targetTiltRad, float* ioTiltOffsetRad) {
    if (screenPose == NULL) {
        return;
    }
    float yaw = screenPoseYaw(screenPose->orientation);
    float roll = screenPoseRoll(screenPose->orientation);
    if (faceActive) {
        if (ioTiltOffsetRad != NULL) {
            *ioTiltOffsetRad = targetTiltRad;
        }
        Vec3 pos = { screenPose->position.x, screenPose->position.y, screenPose->position.z };
        screenPose->orientation = screenComputeFacingOrientation(pos, refPos, targetTiltRad, roll, yaw);
    }
    else {
        screenPose->orientation = orientFromYawPitchRoll(yaw, targetTiltRad, roll);
    }
}

void screenCogApplyHeightY(XrPosef* screenPose, Vec3 refPos, int faceActive,
                           float newY, float* ioTiltOffsetRad) {
    if (screenPose == NULL) {
        return;
    }
    if (!faceActive) {
        screenPose->position.y = newY;
        return;
    }
    Vec3 oldPos = { screenPose->position.x, screenPose->position.y, screenPose->position.z };
    float tiltOffset = screenPosePitch(screenPose->orientation) - screenAutoFacingPitch(oldPos, refPos);
    if (ioTiltOffsetRad != NULL) {
        *ioTiltOffsetRad = tiltOffset;
    }
    float roll = screenPoseRoll(screenPose->orientation);
    float fallbackYaw = screenPoseYaw(screenPose->orientation);
    screenPose->position.y = newY;
    Vec3 newPos = { screenPose->position.x, screenPose->position.y, screenPose->position.z };
    screenPose->orientation = screenComputeFacingOrientation(newPos, refPos, tiltOffset, roll, fallbackYaw);
}

XrPosef screenSphereDrag(XrPosef grabScreen, XrPosef grabAim, XrPosef curAim,
                         Vec3 headPos, float grabPitch, float grabRoll) {
    Vec3 offset = {
        grabScreen.position.x - headPos.x,
        grabScreen.position.y - headPos.y,
        grabScreen.position.z - headPos.z
    };
    float dist = sqrtf(vecDot(offset, offset));
    if (dist < 0.05f) {
        return grabScreen;
    }
    XrQuaternionf turn = quatMul(curAim.orientation, quatConj(grabAim.orientation));
    Vec3 rotated = quatRotate(turn, offset);
    float rLen = sqrtf(vecDot(rotated, rotated));
    if (rLen > 1e-5f) {
        float s = dist / rLen;
        rotated.x *= s;
        rotated.y *= s;
        rotated.z *= s;
    }
    XrPosef next = grabScreen;
    next.position.x = headPos.x + rotated.x;
    next.position.y = headPos.y + rotated.y;
    next.position.z = headPos.z + rotated.z;

    float hx = headPos.x - next.position.x;
    float hz = headPos.z - next.position.z;
    if (hx * hx + hz * hz > 0.0025f) {
        next.orientation = orientFromYawPitchRoll(atan2f(hx, hz), grabPitch, grabRoll);
    }
    return next;
}

void screenGrabMoveStep(int grabByGaze, XrPosef grabScreen, XrPosef grabAim, XrPosef curAim,
                        Vec3 carry, float grabScale, Vec3 headPos,
                        float grabPitch, float grabRoll,
                        XrPosef* ioScreenPose, float* ioPlacedDistM) {
    if (ioScreenPose == NULL) {
        return;
    }
    if (grabByGaze) {
        ioScreenPose->position.x = grabScreen.position.x + carry.x * grabScale;
        ioScreenPose->position.y = grabScreen.position.y + carry.y * grabScale;
        ioScreenPose->position.z = grabScreen.position.z + carry.z * grabScale;
    }
    else {
        XrQuaternionf turn = quatMul(curAim.orientation, quatConj(grabAim.orientation));
        Vec3 offset = { grabScreen.position.x - grabAim.position.x,
                        grabScreen.position.y - grabAim.position.y,
                        grabScreen.position.z - grabAim.position.z };
        Vec3 moved = quatRotate(turn, offset);
        ioScreenPose->position.x = curAim.position.x + moved.x;
        ioScreenPose->position.y = curAim.position.y + moved.y;
        ioScreenPose->position.z = curAim.position.z + moved.z;
    }

    float hx = headPos.x - ioScreenPose->position.x;
    float hz = headPos.z - ioScreenPose->position.z;
    if (hx * hx + hz * hz > 0.0025f) {
        ioScreenPose->orientation = orientFromYawPitchRoll(atan2f(hx, hz), grabPitch, grabRoll);
    }
    if (ioPlacedDistM != NULL) {
        *ioPlacedDistM = screenPlacedDistanceFromOrigin(*ioScreenPose);
    }
}

void screenGrabMoveFinish(XrPosef screenPose, Vec3 head, float* ioPlacedDistM,
                          ScreenSetDist* ioSetDist) {
    if (ioPlacedDistM != NULL) {
        *ioPlacedDistM = screenPlacedDistanceFromOrigin(screenPose);
    }
    screenSetDistStamp(ioSetDist, screenPose, screenDistanceFrom(screenPose, head));
}

int screenDragOrientMode(int localMedia, int inRoom, int faceViewerPref) {
    if (!localMedia) {
        return SCREEN_DRAG_HOLD;
    }
    return (!inRoom && faceViewerPref) ? SCREEN_DRAG_FACE : SCREEN_DRAG_LEVEL;
}

XrQuaternionf screenLevelTarget(Vec3 pos, Vec3 head, int mode, float heldPitch,
                                float fallbackYaw) {
    // Straight over or under the head the heading toward it is noise, so the
    // screen keeps the one it had (same 5 cm as main's drag)
    float hx = head.x - pos.x;
    float hz = head.z - pos.z;
    float yaw = (hx * hx + hz * hz > 0.0025f) ? atan2f(hx, hz) : fallbackYaw;
    float pitch = (mode == SCREEN_DRAG_FACE) ? screenAutoFacingPitch(pos, head) : heldPitch;
    pitch = clampf(pitch, -SCREEN_LEVEL_PITCH_MAX_RAD, SCREEN_LEVEL_PITCH_MAX_RAD);
    return orientFromYawPitchRoll(yaw, pitch, 0.0f);
}

static float screenWrapPi(float a) {
    if (!isfinite(a)) {
        return 0.0f;
    }
    a = fmodf(a + (float)M_PI, 2.0f * (float)M_PI);
    if (a < 0.0f) {
        a += 2.0f * (float)M_PI;
    }
    return a - (float)M_PI;
}

static XrQuaternionf screenRayTurret(Vec3 f0, Vec3 f1, int over) {
    float h0 = f0.x * f0.x + f0.z * f0.z;
    float h1 = f1.x * f1.x + f1.z * f1.z;
    float yaw0 = h0 > 1e-12f ? atan2f(f0.x, f0.z) : 0.0f;
    float yaw1 = h1 > 1e-12f ? atan2f(f1.x, f1.z) : yaw0;
    float elev0 = asinf(clampf(f0.y, -1.0f, 1.0f));
    float elev1 = asinf(clampf(f1.y, -1.0f, 1.0f));
    if (over) {
        yaw1 += (float)M_PI;
        elev1 = (elev1 >= 0.0f ? (float)M_PI : -(float)M_PI) - elev1;
    }
    // A direction at heading y and elevation e is Ry(y) Rx(-e) (0, 0, 1), so
    // this takes the grab's heading off, swaps its elevation for the current
    // one and puts the current heading on. Horizontal stays horizontal.
    Vec3 up = { 0.0f, 1.0f, 0.0f };
    Vec3 right = { 1.0f, 0.0f, 0.0f };
    XrQuaternionf q = quatMul(axisAngleQuat(up, yaw1), axisAngleQuat(right, elev0 - elev1));
    return quatNorm(quatMul(q, axisAngleQuat(up, -yaw0)));
}

XrQuaternionf screenAimTurret(XrQuaternionf grabAim, XrQuaternionf curAim, int over) {
    Vec3 ahead = { 0.0f, 0.0f, -1.0f };
    return screenRayTurret(quatRotate(grabAim, ahead), quatRotate(curAim, ahead), over);
}

// The rotation q scaled to k of its angle about the same axis
static XrQuaternionf quatScaleAngle(XrQuaternionf q, float k) {
    if (q.w < 0.0f) {
        q.x = -q.x;
        q.y = -q.y;
        q.z = -q.z;
        q.w = -q.w;
    }
    float v = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z);
    XrQuaternionf ident = { 0.0f, 0.0f, 0.0f, 1.0f };
    if (v < 1e-7f) {
        return ident;
    }
    Vec3 axis = { q.x / v, q.y / v, q.z / v };
    float angle = 2.0f * atan2f(v, q.w);
    return axisAngleQuat(axis, angle * k);
}

// How far the head is from straight below or above pos: the sine of its bearing's elevation
// off the vertical, 1 level with it
static float screenLevelBearingFrac(Vec3 pos, Vec3 head) {
    Vec3 d = vecSub(head, pos);
    float len = sqrtf(vecDot(d, d));
    if (!(len > 1e-6f)) {
        return 0.0f;
    }
    return sqrtf(d.x * d.x + d.z * d.z) / len;
}

// The least rotation taking unit a to unit b, and its angle
static XrQuaternionf quatFromTo(Vec3 a, Vec3 b, float* outAngle) {
    float c = clampf(vecDot(a, b), -1.0f, 1.0f);
    Vec3 axis = vecCross(a, b);
    float sn = sqrtf(vecDot(axis, axis));
    float angle = atan2f(sn, c);
    if (outAngle != NULL) {
        *outAngle = angle;
    }
    XrQuaternionf ident = { 0.0f, 0.0f, 0.0f, 1.0f };
    if (sn < 1e-7f) {
        if (c > 0.0f) {
            return ident;
        }
        // Turned right round: about any axis square to a
        Vec3 other = fabsf(a.x) < 0.9f ? (Vec3){ 1.0f, 0.0f, 0.0f } : (Vec3){ 0.0f, 1.0f, 0.0f };
        axis = vecCross(a, other);
        sn = sqrtf(vecDot(axis, axis));
    }
    axis.x /= sn;
    axis.y /= sn;
    axis.z /= sn;
    return axisAngleQuat(axis, angle);
}

XrQuaternionf screenLevelTurn(ScreenLevel* s, XrQuaternionf grabAim, XrQuaternionf curAim) {
    if (s == NULL) {
        return screenAimTurret(grabAim, curAim, 0);
    }
    Vec3 ahead = { 0.0f, 0.0f, -1.0f };
    Vec3 f1 = quatRotate(curAim, ahead);
    if (!(vecDot(f1, f1) > 0.5f) || !isfinite(f1.x + f1.y + f1.z)) {
        return s->turnValid ? s->turn : (XrQuaternionf){ 0.0f, 0.0f, 0.0f, 1.0f };
    }
    f1 = vecNorm(f1);
    if (!s->turnValid) {
        s->turn = (XrQuaternionf){ 0.0f, 0.0f, 0.0f, 1.0f };
        s->turnAim = vecNorm(quatRotate(grabAim, ahead));
        s->turnValid = 1;
    }
    // The aim's own step this frame (the least rotation taking last frame's ray to this one's)
    float stepAngle = 0.0f;
    XrQuaternionf step = quatFromTo(s->turnAim, f1, &stepAngle);
    XrQuaternionf turn = quatNorm(quatMul(step, s->turn));
    float horiz = sqrtf(f1.x * f1.x + f1.z * f1.z);
    float t = clampf((horiz - SCREEN_LEVEL_TURN_POLE_LO)
                     / (SCREEN_LEVEL_TURN_POLE_HI - SCREEN_LEVEL_TURN_POLE_LO), 0.0f, 1.0f);
    float w = t * t * (3.0f - 2.0f * t);
    if (w > 0.0f) {
        // The turret, the reading of it (on this side of the pole or over it) nearer the turn
        // so far. It and the step both take last frame's ray to this one, so the turret's own
        // step is the aim's with a twist about this ray: w of that twist is added, all of it
        // away from the poles, so there the turn steps exactly as the turret does
        Vec3 f0 = vecNorm(quatRotate(grabAim, ahead));
        XrQuaternionf near = screenRayTurret(f0, f1, 0);
        XrQuaternionf far = screenRayTurret(f0, f1, 1);
        float dNear = fabsf(near.x * turn.x + near.y * turn.y + near.z * turn.z + near.w * turn.w);
        float dFar = fabsf(far.x * turn.x + far.y * turn.y + far.z * turn.z + far.w * turn.w);
        int over = dFar > dNear;
        XrQuaternionf goal = over ? far : near;
        XrQuaternionf goalPrev = screenRayTurret(f0, s->turnAim, over);
        XrQuaternionf twist = quatNorm(quatMul(quatMul(goal, quatConj(goalPrev)), quatConj(step)));
        turn = quatNorm(quatMul(quatMul(quatScaleAngle(twist, w), step), s->turn));
        // What is left between the turn and the turret (only ever from carrying it near a
        // pole) is drawn in by at most SCREEN_LEVEL_TURN_PULL of the aim's step
        XrQuaternionf rest = quatNorm(quatMul(goal, quatConj(turn)));
        float restAngle = 2.0f * acosf(clampf(fabsf(rest.w), 0.0f, 1.0f));
        float pull = SCREEN_LEVEL_TURN_PULL * w * stepAngle;
        if (restAngle <= pull + 1e-6f) {
            turn = goal;
        }
        else if (pull > 0.0f) {
            turn = quatNorm(quatMul(quatScaleAngle(rest, pull / restAngle), turn));
        }
    }
    s->turn = turn;
    s->turnAim = f1;
    return turn;
}

void screenLevelBegin(ScreenLevel* s, int mode, XrPosef screen, XrQuaternionf grabAim,
                      Vec3 head, int64_t nowNs) {
    if (s == NULL) {
        return;
    }
    memset(s, 0, sizeof(*s));
    s->active = 1;
    s->mode = mode;
    s->heldPitch = clampf(screenPosePitch(screen.orientation),
                          -SCREEN_LEVEL_PITCH_MAX_RAD, SCREEN_LEVEL_PITCH_MAX_RAD);
    s->turn = (XrQuaternionf){ 0.0f, 0.0f, 0.0f, 1.0f };
    s->turnAim = vecNorm(quatRotate(grabAim, (Vec3){ 0.0f, 0.0f, -1.0f }));
    s->turnValid = 1;
    Vec3 pos = { screen.position.x, screen.position.y, screen.position.z };
    Vec3 off = vecSub(pos, head);
    float d = sqrtf(vecDot(off, off));
    s->floorM = d < SCREEN_DIST_MIN_M ? d : SCREEN_DIST_MIN_M;
    if (d > 1e-4f && isfinite(d)) {
        s->offDir.x = off.x / d;
        s->offDir.y = off.y / d;
        s->offDir.z = off.z / d;
        s->offDirValid = 1;
    }
    XrQuaternionf target = screenLevelTarget(pos, head, mode, s->heldPitch,
                                             screenPoseYaw(screen.orientation));
    s->dev = quatNorm(quatMul(quatConj(target), screen.orientation));
    if (s->dev.w < 0.0f) {
        s->dev.x = -s->dev.x;
        s->dev.y = -s->dev.y;
        s->dev.z = -s->dev.z;
        s->dev.w = -s->dev.w;
    }
    s->easing = s->dev.w < 1.0f - 1e-9f;
    s->startNs = nowNs;
    s->lastOut = screen.orientation;
    s->faceYaw = screenPoseYaw(target);
    s->yawHeld = screenLevelBearingFrac(pos, head) < SCREEN_LEVEL_YAW_HOLD_IN;
    s->yawNs = nowNs;
    s->yawPending = 0;
}

// The heading the screen would settle on at pos: the head's bearing, or the one held while
// the head is (nearly) straight below or above it
static float screenLevelYawGoal(const ScreenLevel* s, Vec3 pos, Vec3 head, int held) {
    if (held) {
        return s->faceYaw;
    }
    float hx = head.x - pos.x;
    float hz = head.z - pos.z;
    return (hx * hx + hz * hz > 1e-12f) ? atan2f(hx, hz) : s->faceYaw;
}

static XrQuaternionf screenLevelTargetYaw(const ScreenLevel* s, Vec3 pos, Vec3 head,
                                          float yaw) {
    float pitch = (s->mode == SCREEN_DRAG_FACE) ? screenAutoFacingPitch(pos, head)
            : s->heldPitch;
    pitch = clampf(pitch, -SCREEN_LEVEL_PITCH_MAX_RAD, SCREEN_LEVEL_PITCH_MAX_RAD);
    return orientFromYawPitchRoll(yaw, pitch, 0.0f);
}

XrQuaternionf screenLevelOrient(ScreenLevel* s, Vec3 pos, Vec3 head, float fallbackYaw,
                                int64_t nowNs) {
    if (s == NULL) {
        return screenLevelTarget(pos, head, SCREEN_DRAG_FACE, 0.0f, fallbackYaw);
    }
    // The heading: held near straight over or under the head, otherwise turning toward the
    // head's bearing at no more than SCREEN_LEVEL_YAW_RATE
    float frac = screenLevelBearingFrac(pos, head);
    if (s->yawHeld) {
        if (frac > SCREEN_LEVEL_YAW_HOLD_OUT) {
            s->yawHeld = 0;
        }
    }
    else if (frac < SCREEN_LEVEL_YAW_HOLD_IN) {
        s->yawHeld = 1;
    }
    float goal = screenLevelYawGoal(s, pos, head, s->yawHeld);
    double dt = (double)(nowNs - s->yawNs) * 1e-9;
    s->yawNs = nowNs;
    float maxStep = dt > 0.0 ? (float)(SCREEN_LEVEL_YAW_RATE * dt) : 0.0f;
    float diff = screenWrapPi(goal - s->faceYaw);
    if (fabsf(diff) <= maxStep + 1e-6f) {
        s->faceYaw = goal;
        s->yawPending = 0;
    }
    else {
        s->faceYaw = screenWrapPi(s->faceYaw + (diff > 0.0f ? maxStep : -maxStep));
        s->yawPending = 1;
    }
    XrQuaternionf out = screenLevelTargetYaw(s, pos, head, s->faceYaw);
    if (s->easing) {
        float t = (float)((double)(nowNs - s->startNs) / (double)SCREEN_LEVEL_EASE_NS);
        t = clampf(t, 0.0f, 1.0f);
        if (t >= 1.0f) {
            s->easing = 0;
        }
        else {
            float k = 1.0f - t * t * (3.0f - 2.0f * t);
            out = quatNorm(quatMul(out, quatScaleAngle(s->dev, k)));
        }
    }
    s->lastOut = out;
    return out;
}

int screenLevelRelease(ScreenLevel* s, XrPosef pose, Vec3 head) {
    if (s == NULL || !s->active) {
        return 0;
    }
    // Done only once nothing is left: neither the ease nor the turn toward the head's bearing
    // (a flick let go mid-turn left the screen up to 95 deg off the head for good, and saved)
    if (!s->easing && !s->yawPending) {
        s->active = 0;
        return 0;
    }
    s->released = 1;
    s->head = head;
    s->lastOut = pose.orientation;
    return 1;
}

int screenLevelSettle(ScreenLevel* s, XrPosef* ioPose, int64_t nowNs) {
    if (s == NULL || ioPose == NULL || !s->active || !s->released) {
        return 0;
    }
    if (memcmp(&ioPose->orientation, &s->lastOut, sizeof(XrQuaternionf)) != 0) {
        // Something else turned the screen since: what it set stands
        s->active = 0;
        s->easing = 0;
        return 0;
    }
    Vec3 pos = { ioPose->position.x, ioPose->position.y, ioPose->position.z };
    ioPose->orientation = screenLevelOrient(s, pos, s->head, screenPoseYaw(ioPose->orientation),
                                            nowNs);
    if (!s->easing && !s->yawPending) {
        s->active = 0;
        return 1;
    }
    return 0;
}

void screenLevelSnap(ScreenLevel* s, XrPosef* ioPose, Vec3 head) {
    if (s == NULL || ioPose == NULL || !s->active) {
        return;
    }
    if (memcmp(&ioPose->orientation, &s->lastOut, sizeof(XrQuaternionf)) == 0) {
        Vec3 pos = { ioPose->position.x, ioPose->position.y, ioPose->position.z };
        Vec3 to = s->released ? s->head : head;
        ioPose->orientation = screenLevelTargetYaw(s, pos, to,
                                                   screenLevelYawGoal(s, pos, to, s->yawHeld));
    }
    s->active = 0;
    s->easing = 0;
}

XrPosef screenLevelLandedPose(const ScreenLevel* s, XrPosef pose, Vec3 head) {
    if (s == NULL || !s->active) {
        return pose;
    }
    ScreenLevel copy = *s;
    screenLevelSnap(&copy, &pose, head);
    return pose;
}

int screenLevelHoldOffHead(ScreenLevel* s, Vec3* ioPos, Vec3 head) {
    if (s == NULL || ioPos == NULL || !(s->floorM >= 0.0f)) {
        return 0;
    }
    Vec3 off = vecSub(*ioPos, head);
    float d2 = vecDot(off, off);
    if (!isfinite(d2)) {
        return 0;
    }
    float floorM = s->floorM;
    Vec3 n = { 0.0f, 0.0f, -1.0f };
    if (s->offDirValid) {
        n = s->offDir;
    }
    float along = vecDot(off, n);
    // Clear of the floor and on the side it was on. The other side is only
    // reached in one step by the hand pulling the screen through the head:
    // going round the side turns offDir with it frame by frame.
    if (!(d2 < floorM * floorM) && (!s->offDirValid || along > 0.0f)) {
        float d = sqrtf(d2);
        if (d > 1e-4f && isfinite(d)) {
            s->offDir.x = off.x / d;
            s->offDir.y = off.y / d;
            s->offDir.z = off.z / d;
            s->offDirValid = 1;
            // A drag picked up nearer than the floor gets the floor back as it
            // goes out, and keeps it
            if (d > floorM) {
                s->floorM = d < SCREEN_DIST_MIN_M ? d : SCREEN_DIST_MIN_M;
            }
        }
        return 0;
    }
    // Out along the way it last sat clear rather than along the ray to the
    // head, which turns right round as the hand pulls through it. The offset
    // across that way is kept, so the screen slides over the floor (or beside
    // the head once the offset is wider than the floor) and meets the free
    // drag again where it comes back out in front.
    Vec3 across = { off.x - n.x * along, off.y - n.y * along, off.z - n.z * along };
    float a2 = vecDot(across, across);
    float out = floorM * floorM - a2;
    out = out > 0.0f ? sqrtf(out) : 0.0f;
    ioPos->x = head.x + across.x + n.x * out;
    ioPos->y = head.y + across.y + n.y * out;
    ioPos->z = head.z + across.z + n.z * out;
    return 1;
}

XrPosef screenSphereDragLevel(ScreenLevel* s, XrPosef grabScreen, XrPosef grabAim,
                              XrPosef curAim, Vec3 orbitCentre, Vec3 headNow, int64_t nowNs) {
    XrPosef next = grabScreen;
    Vec3 offset = {
        grabScreen.position.x - orbitCentre.x,
        grabScreen.position.y - orbitCentre.y,
        grabScreen.position.z - orbitCentre.z
    };
    if (vecDot(offset, offset) >= 0.05f * 0.05f) {
        XrQuaternionf turn = screenLevelTurn(s, grabAim.orientation, curAim.orientation);
        Vec3 rotated = quatRotate(turn, offset);
        next.position.x = orbitCentre.x + rotated.x;
        next.position.y = orbitCentre.y + rotated.y;
        next.position.z = orbitCentre.z + rotated.z;
    }
    Vec3 pos = { next.position.x, next.position.y, next.position.z };
    // The orbit holds its distance from the head it was grabbed from, so only
    // leaning in brings it to the floor
    if (screenLevelHoldOffHead(s, &pos, headNow)) {
        next.position.x = pos.x;
        next.position.y = pos.y;
        next.position.z = pos.z;
    }
    float fallbackYaw = screenPoseYaw(s != NULL ? s->lastOut : grabScreen.orientation);
    next.orientation = screenLevelOrient(s, pos, headNow, fallbackYaw, nowNs);
    return next;
}

XrPosef screenLevelHoldPose(ScreenLevel* s, XrPosef pose, Vec3 headNow, int64_t nowNs) {
    if (s == NULL || !s->active) {
        return pose;
    }
    Vec3 pos = { pose.position.x, pose.position.y, pose.position.z };
    if (screenLevelHoldOffHead(s, &pos, headNow)) {
        pose.position.x = pos.x;
        pose.position.y = pos.y;
        pose.position.z = pos.z;
    }
    pose.orientation = screenLevelOrient(s, pos, headNow, screenPoseYaw(s->lastOut), nowNs);
    return pose;
}

void screenGrabMoveStepLevel(ScreenLevel* s, int grabByGaze, XrPosef grabScreen,
                             XrPosef grabAim, XrPosef curAim, Vec3 carry, float grabScale,
                             Vec3 headNow, int64_t nowNs,
                             XrPosef* ioScreenPose, float* ioPlacedDistM) {
    if (ioScreenPose == NULL) {
        return;
    }
    Vec3 pos;
    if (grabByGaze) {
        pos.x = grabScreen.position.x + carry.x * grabScale;
        pos.y = grabScreen.position.y + carry.y * grabScale;
        pos.z = grabScreen.position.z + carry.z * grabScale;
    }
    else {
        XrQuaternionf turn = screenLevelTurn(s, grabAim.orientation, curAim.orientation);
        Vec3 offset = { grabScreen.position.x - grabAim.position.x,
                        grabScreen.position.y - grabAim.position.y,
                        grabScreen.position.z - grabAim.position.z };
        Vec3 moved = quatRotate(turn, offset);
        pos.x = curAim.position.x + moved.x;
        pos.y = curAim.position.y + moved.y;
        pos.z = curAim.position.z + moved.z;
    }
    (void)screenLevelHoldOffHead(s, &pos, headNow);
    ioScreenPose->position.x = pos.x;
    ioScreenPose->position.y = pos.y;
    ioScreenPose->position.z = pos.z;
    ioScreenPose->orientation = screenLevelOrient(s, pos, headNow,
                                                  screenPoseYaw(ioScreenPose->orientation), nowNs);
    if (ioPlacedDistM != NULL) {
        *ioPlacedDistM = screenPlacedDistanceFromOrigin(*ioScreenPose);
    }
}

int screenResolveAdjustControllerHand(int prevHoldHand, int opHand,
                                      int adjustActive, int adjustByGrip, int adjustByHand,
                                      int gripState, int target,
                                      const int isController[2],
                                      const int triggerDown[2], const int triggerSwallowed[2],
                                      const int gripDown[2], int rayHand) {
    int trigHeld[2] = {
        (isController[0] && triggerDown[0] && !triggerSwallowed[0]) ? 1 : 0,
        (isController[1] && triggerDown[1] && !triggerSwallowed[1]) ? 1 : 0
    };
    int gripHeld[2] = {
        (isController[0] && gripDown[0]) ? 1 : 0,
        (isController[1] && gripDown[1]) ? 1 : 0
    };

    if (adjustActive) {
        if (adjustByHand) {
            return -1;
        }
        const int* activeHeld = adjustByGrip ? gripHeld : trigHeld;
        if (prevHoldHand >= 0 && prevHoldHand < 2 && activeHeld[prevHoldHand]) {
            return prevHoldHand;
        }
        if (opHand >= 0 && opHand < 2 && activeHeld[opHand]) {
            return opHand;
        }
        if (activeHeld[1]) return 1;
        if (activeHeld[0]) return 0;
        return -1;
    }

    if (gripState == SCREEN_GRIP_SPHERE) {
        if (prevHoldHand >= 0 && prevHoldHand < 2 && gripHeld[prevHoldHand]) {
            return prevHoldHand;
        }
        if (rayHand >= 0 && rayHand < 2 && gripHeld[rayHand]) {
            return rayHand;
        }
        if (opHand >= 0 && opHand < 2 && gripHeld[opHand]) {
            return opHand;
        }
        if (gripHeld[1]) return 1;
        if (gripHeld[0]) return 0;
        return -1;
    }

    if (prevHoldHand >= 0 && prevHoldHand < 2
            && (trigHeld[prevHoldHand] || gripHeld[prevHoldHand])) {
        return prevHoldHand;
    }

    if (target == SCREEN_TARGET_SCREEN) {
        if (rayHand >= 0 && rayHand < 2 && (trigHeld[rayHand] || gripHeld[rayHand])) {
            return rayHand;
        }
        if (opHand >= 0 && opHand < 2 && (trigHeld[opHand] || gripHeld[opHand])) {
            return opHand;
        }
        if (trigHeld[1] || gripHeld[1]) return 1;
        if (trigHeld[0] || gripHeld[0]) return 0;
    }
    return -1;
}

int screenComputeStickBadgeLimits(float fovDeg, float distM, int distLimitDir, int sizeLimitDir) {
    float fov = screenClampDistFov(fovDeg);
    float dist = screenClampDist(distM);
    // Distance stops only at its own ends (screenApplyDistanceKeepingPhysicalWidth): the
    // 12 / 110 deg angular ends change the width there, not where the screen can go
    int atSizeMinFov = fov <= SCREEN_FOV_MIN_DEG + 0.15f;
    int atSizeMaxFov = fov >= SCREEN_FOV_MAX_DEG - 0.15f;

    int mask = 0;
    if (distLimitDir > 0 || dist >= SCREEN_DIST_MAX_M - 0.02f) {
        mask |= STICK_BADGE_LIMIT_FAR;
    }
    if (distLimitDir < 0 || dist <= SCREEN_DIST_MIN_M + 0.02f) {
        mask |= STICK_BADGE_LIMIT_NEAR;
    }
    if (sizeLimitDir < 0 || atSizeMinFov) {
        mask |= STICK_BADGE_LIMIT_SHRINK;
    }
    if (sizeLimitDir > 0 || atSizeMaxFov) {
        mask |= STICK_BADGE_LIMIT_ENLARGE;
    }
    return mask;
}

void screenStickBadgeReset(ScreenStickBadgeState* st) {
    if (st == NULL) {
        return;
    }
    memset(st, 0, sizeof(*st));
}

void screenStickBadgeStep(ScreenStickBadgeState* st, int armed, float stickX, float stickY,
                          int limitMask, int64_t nowNs, int colorScaleSupported,
                          ScreenStickBadgeOut* out) {
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (st == NULL) {
        return;
    }
    int isArmed = armed ? 1 : 0;
    if (isArmed && !st->armed) {
        st->armed = 1;
        st->armStartNs = nowNs;
    }
    else if (!isArmed) {
        st->armed = 0;
    }

    int wantVisible = (st->armed && (nowNs - st->armStartNs) >= STICK_BADGE_DELAY_NS) ? 1 : 0;
    if (wantVisible != st->fadeTarget) {
        st->fadeTarget = wantVisible;
        st->fadeStartNs = nowNs;
        st->fadeStartAlpha = st->fadeAlpha;
        st->fadeRunning = 1;
    }
    if (!colorScaleSupported) {
        st->fadeAlpha = wantVisible ? 1.0f : 0.0f;
        st->fadeRunning = 0;
    }
    else if (st->fadeRunning) {
        int64_t dur = st->fadeTarget ? STICK_BADGE_FADE_IN_NS : STICK_BADGE_FADE_OUT_NS;
        float elapsed = (float)(nowNs - st->fadeStartNs);
        float t = dur > 0 ? clampf(elapsed / (float)dur, 0.0f, 1.0f) : 1.0f;
        float tgt = st->fadeTarget ? 1.0f : 0.0f;
        st->fadeAlpha = st->fadeStartAlpha + (tgt - st->fadeStartAlpha) * t;
        if (t >= 1.0f) {
            st->fadeAlpha = tgt;
            st->fadeRunning = 0;
        }
    }
    else {
        st->fadeAlpha = st->fadeTarget ? 1.0f : 0.0f;
    }

    if (st->armed) {
        st->lastLimitMask = limitMask;
    }
    if (st->fadeAlpha <= 0.001f) {
        st->occludedShifted = 0;
    }

    if (out != NULL) {
        out->armed = st->armed;
        out->alpha = clampf(st->fadeAlpha, 0.0f, 1.0f);
        out->visible = out->alpha > 0.001f ? 1 : 0;
        out->stickX = st->armed ? clampf(stickX, -1.0f, 1.0f) : 0.0f;
        out->stickY = st->armed ? clampf(stickY, -1.0f, 1.0f) : 0.0f;
        out->limitMask = st->armed ? limitMask : st->lastLimitMask;
    }
}

static void uprightBillboardBasis(Vec3 pos, Vec3 headPos,
                                  Vec3* outX, Vec3* outY, Vec3* outZ) {
    Vec3 toHead = vecSub(headPos, pos);
    float len = sqrtf(vecDot(toHead, toHead));
    Vec3 zAxis = { 0.0f, 0.0f, 1.0f };
    if (len > 1e-4f) {
        zAxis.x = toHead.x / len;
        zAxis.y = toHead.y / len;
        zAxis.z = toHead.z / len;
    }
    Vec3 worldUp = { 0.0f, 1.0f, 0.0f };
    Vec3 xAxis = vecCross(worldUp, zAxis);
    float xLen = sqrtf(vecDot(xAxis, xAxis));
    if (xLen < 1e-4f) {
        xAxis.x = 1.0f;
        xAxis.y = 0.0f;
        xAxis.z = 0.0f;
    }
    else {
        xAxis.x /= xLen;
        xAxis.y = 0.0f;
        xAxis.z /= xLen;
    }
    Vec3 yAxis = vecCross(zAxis, xAxis);
    *outX = xAxis;
    *outY = yAxis;
    *outZ = zAxis;
}

void screenComputeStickBadgePose(XrPosef aimPose, Vec3 headPos,
                                 Vec3 cursorWorld, int cursorValid, int isLeftHand,
                                 XrPosef* outPose, int* ioShifted) {
    int prevShifted = (ioShifted != NULL && *ioShifted) ? 1 : 0;
    if (outPose == NULL) {
        if (ioShifted != NULL) *ioShifted = 0;
        return;
    }
    Vec3 fwdLocal = { 0.0f, 0.0f, -1.0f };
    Vec3 aimFwd = vecNorm(quatRotate(aimPose.orientation, fwdLocal));
    Vec3 pos = {
        aimPose.position.x + aimFwd.x * STICK_BADGE_FWD_M,
        aimPose.position.y + aimFwd.y * STICK_BADGE_FWD_M + STICK_BADGE_UP_M,
        aimPose.position.z + aimFwd.z * STICK_BADGE_FWD_M
    };

    Vec3 xAxis, yAxis, zAxis;
    uprightBillboardBasis(pos, headPos, &xAxis, &yAxis, &zAxis);

    // A7: Test the whole badge disc (intersecting eye->cursor line against the unshifted
    // disc plane) with 2 cm hysteresis so the badge never flickers at the boundary.
    int nextShifted = 0;
    if (cursorValid) {
        Vec3 toCursor = vecSub(cursorWorld, headPos);
        float dCursor = sqrtf(vecDot(toCursor, toCursor));
        Vec3 toBadge = vecSub(pos, headPos);
        float dBadge = sqrtf(vecDot(toBadge, toBadge));
        if (dCursor > 1e-3f && dBadge > 1e-3f) {
            Vec3 dirCursor = { toCursor.x / dCursor, toCursor.y / dCursor, toCursor.z / dCursor };
            float denom = vecDot(dirCursor, zAxis);
            if (denom < -1e-4f) {
                float tPlane = -dBadge / denom;
                if (tPlane > 0.0f && tPlane < dCursor) {
                    Vec3 hit = {
                        headPos.x + dirCursor.x * tPlane,
                        headPos.y + dirCursor.y * tPlane,
                        headPos.z + dirCursor.z * tPlane
                    };
                    Vec3 diff = vecSub(hit, pos);
                    float planeDist = sqrtf(vecDot(diff, diff));
                    float enterR = STICK_BADGE_DIAMETER_M * 0.5f + STICK_BADGE_OCCLUDE_MARGIN_M;
                    float thresholdR = prevShifted ? (enterR + STICK_BADGE_OCCLUDE_HYST_M) : enterR;
                    if (planeDist < thresholdR) {
                        nextShifted = 1;
                    }
                }
            }
        }
    }

    if (nextShifted) {
        float outwardSign = isLeftHand ? -1.0f : 1.0f;
        float shift = outwardSign * STICK_BADGE_DIAMETER_M;
        pos.x += xAxis.x * shift;
        pos.y += xAxis.y * shift;
        pos.z += xAxis.z * shift;
        uprightBillboardBasis(pos, headPos, &xAxis, &yAxis, &zAxis);
    }

    if (ioShifted != NULL) {
        *ioShifted = nextShifted;
    }
    outPose->position.x = pos.x;
    outPose->position.y = pos.y;
    outPose->position.z = pos.z;
    outPose->orientation = quatNorm(quatFromBasis(xAxis, yAxis, zAxis));
}

void screenAdjustSnapshotCapture(ScreenAdjustSnapshot* snap, XrPosef pose,
                                 float width, float radius, float placedDistM) {
    if (snap == NULL) {
        return;
    }
    snap->pose = pose;
    snap->width = width;
    snap->radius = radius;
    snap->placedDistM = placedDistM;
    snap->valid = 1;
}

int screenAdjustSnapshotRestore(ScreenAdjustSnapshot* snap, XrPosef* outPose,
                                float* outWidth, float* outRadius, float* outPlacedDistM) {
    if (snap == NULL || !snap->valid) {
        return 0;
    }
    if (outPose != NULL) {
        *outPose = snap->pose;
    }
    if (outWidth != NULL) {
        *outWidth = snap->width;
    }
    if (outRadius != NULL) {
        *outRadius = snap->radius;
    }
    if (outPlacedDistM != NULL) {
        *outPlacedDistM = snap->placedDistM;
    }
    snap->valid = 0;
    return 1;
}

// ============================================================================
// Shared xr_layers.c visibility predicates & §6.5 layer budget counter
// ============================================================================

int screenShowTransportLayer(int localMedia, int screenAdjustActive,
                             int transportVisible, int barArea, int hasContent) {
    if (!hasContent) {
        return 0;
    }
    if (localMedia && screenAdjustActive) {
        return 0;
    }
    return localMedia ? (transportVisible ? 1 : 0) : ((transportVisible || barArea) ? 1 : 0);
}

int screenShowTransportLayerForSession(int sessionKind, int screenAdjustActive,
                                       int transportVisible, int barArea, int hasContent) {
    if (sessionKind == SESSION_KIND_DREAMA_HOST) {
        // Dreama Host has no seekable playback timeline and no bottom transport bar.
        return 0;
    }
    return screenShowTransportLayer(sessionKind == SESSION_KIND_LOCAL_FILE ? 1 : 0,
                                    screenAdjustActive, transportVisible, barArea, hasContent);
}

int screenRemoteDesktopMouseAllowed(int hasPalette, int hoverKind, int hand, int rayHidden,
                                    int paletteBusy, int adjustActive, int grabMode) {
    if (rayHidden || hand == SRC_GAZE) {
        return 0;
    }
    if (hasPalette) {
        if (paletteBusy || adjustActive || grabMode != 0) {
            return 0;
        }
        if (hoverKind == HOVER_PALETTE || hoverKind == HOVER_PALETTE_DEADZONE) {
            return 0;
        }
    }
    return (hoverKind == HOVER_SCREEN || hoverKind == HOVER_CORNER) ? 1 : 0;
}

int screenRemoteDesktopScrollHand(int hasPalette, int paletteOpen, int paletteOpHand,
                                  int hoverKind, int paletteBusy, int adjustActive) {
    if (hasPalette && (adjustActive || paletteBusy
                       || hoverKind == HOVER_PALETTE
                       || hoverKind == HOVER_PALETTE_DEADZONE)) {
        return -2;
    }
    if (hasPalette && paletteOpen && (paletteOpHand == 0 || paletteOpHand == 1)) {
        return paletteOpHand;
    }
    return -1;
}

int screenShowBarArea(int localMedia, int screenAdjustActive,
                      int modalOrFading, int hoverInBarArea) {
    if (modalOrFading) {
        return 0;
    }
    if (localMedia && screenAdjustActive) {
        return 0;
    }
    return hoverInBarArea ? 1 : 0;
}

int screenShowReadoutLayer(int localMedia, int screenAdjustActive,
                           int toastArtReady, int toastDrawnKind) {
    int isReadoutKind = (toastDrawnKind == TOAST_SCREEN_READOUT
                         || toastDrawnKind == TOAST_DMZONE_READOUT);
    return (localMedia && screenAdjustActive && toastArtReady && isReadoutKind) ? 1 : 0;
}

int screenShowNoticeToastLayer(int localMedia, int screenAdjustActive,
                               int toastArtReady, int toastDrawnKind,
                               int noticeShowing, int noticeMatches) {
    if (screenShowReadoutLayer(localMedia, screenAdjustActive, toastArtReady, toastDrawnKind)) {
        return 0;
    }
    int isReadoutKind = (toastDrawnKind == TOAST_SCREEN_READOUT
                         || toastDrawnKind == TOAST_DMZONE_READOUT);
    return (toastArtReady && !isReadoutKind && noticeShowing && noticeMatches) ? 1 : 0;
}

int screenLayerBudgetCount(const LayerBudgetScene* s) {
    if (s == NULL) {
        return 0;
    }
    int count = 0;
    // §6.5: dimmer (passthrough/void) OR 3D room layer is always 1 slot in every state
    count += 1;
    // Optional ambilight glow behind the picture
    if (s->hasGlow) {
        count += 1;
    }
    // Video picture: 2 stereo eyes or 1 mono layer
    count += s->stereo ? 2 : 1;
    // Danmaku: 2 layers (L/R stereo parallax) when active
    if (s->hasDanmaku) {
        count += 2;
    }
    // Subtitle: 1 shared layer
    if (s->hasSubtitle) {
        count += 1;
    }
    // Control bar: uses the exact same predicate xr_layers.c uses (hidden during adjust)
    if (screenShowTransportLayer(1, s->hasReadout, s->hasControlBar, 0, s->hasControlBar)) {
        count += 1;
    }
    // Palette (G2)
    if (s->hasPalette) {
        count += 1;
    }
    // Readout & Toast share a single slot (uses the exact same predicates as xr_layers.c)
    int readoutLayer = screenShowReadoutLayer(1, s->hasReadout, s->hasReadout,
                                              s->hasReadout ? TOAST_SCREEN_READOUT : -1);
    int toastLayer = screenShowNoticeToastLayer(1, s->hasReadout, s->hasToast,
                                                s->hasToast ? TOAST_SCREEN_HINT : -1,
                                                s->hasToast, 1);
    if (readoutLayer || toastLayer) {
        count += 1;
    }
    // Popup card (error / cast / next-episode / buffering)
    if (s->hasCard) {
        count += 1;
    }
    // Pointer ray + cursor dot
    if (s->hasPointer) {
        count += 2;
    }
    // Controller model projection layer
    if (s->hasController) {
        count += 1;
    }
    return count;
}

int screenLayerBudgetOk(int count, int maxLimit) {
    return count >= 0 && count <= maxLimit;
}

// ============================================================================
// Shared xr_input.c glue helpers (tested directly on host)
// ============================================================================

int screenClassifyLocalTargetWithPaletteScaled(int modalOpen, int hoverKind,
                                               int paletteRowAdjustable,
                                               int transportVisible, float hitU, float hitV,
                                               float videoAspect, float yieldVFrac, float barScale) {
    if (modalOpen) {
        return SCREEN_TARGET_CONTROL;
    }
    if (hoverKind == HOVER_PALETTE) {
        return paletteRowAdjustable ? SCREEN_TARGET_PALETTE_ROW : SCREEN_TARGET_PALETTE_OTHER;
    }
    if (hoverKind == HOVER_PALETTE_DEADZONE) {
        return SCREEN_TARGET_PALETTE_OTHER;
    }
    if (hoverKind == HOVER_DANMAKU_ZONE) {
        return SCREEN_TARGET_CONTROL;
    }
    if (hoverKind == HOVER_SCREEN) {
        int onBar = transportVisible
                && screenTransportBarHitScaled(hitU, hitV, videoAspect, yieldVFrac, barScale);
        return onBar ? SCREEN_TARGET_CONTROL : SCREEN_TARGET_SCREEN;
    }
    if (hoverKind != HOVER_NONE && hoverKind != HOVER_HALO) {
        return SCREEN_TARGET_CONTROL;
    }
    return SCREEN_TARGET_NONE;
}

int screenClassifyLocalTargetWithPaletteYielded(int modalOpen, int hoverKind,
                                                int paletteRowAdjustable,
                                                int transportVisible, float hitU, float hitV,
                                                float videoAspect, float yieldVFrac) {
    return screenClassifyLocalTargetWithPaletteScaled(modalOpen, hoverKind, paletteRowAdjustable,
                                                      transportVisible, hitU, hitV,
                                                      videoAspect, yieldVFrac, 1.0f);
}

int screenClassifyLocalTargetWithPalette(int modalOpen, int hoverKind, int paletteRowAdjustable,
                                         int transportVisible, float hitU, float hitV,
                                         float videoAspect) {
    return screenClassifyLocalTargetWithPaletteYielded(modalOpen, hoverKind, paletteRowAdjustable,
                                                       transportVisible, hitU, hitV,
                                                       videoAspect, 0.0f);
}

int screenClassifyLocalTarget(int modalOpen, int hoverKind, int transportVisible,
                              float hitU, float hitV, float videoAspect) {
    return screenClassifyLocalTargetWithPalette(modalOpen, hoverKind, 0,
                                                transportVisible, hitU, hitV, videoAspect);
}

int screenShouldSuppressLeft(const ScreenInputState* st, int externalGrabActive) {
    if (st == NULL || externalGrabActive) {
        return 1;
    }
    return st->trigState != SCREEN_HOLD_CONTROL ? 1 : 0;
}

int screenAllowExternalGrab(int grabMode, const ScreenInputState* st) {
    if (grabMode == GRAB_SPHERE) {
        return 0;
    }
    if (st != NULL && st->adjustActive) {
        return 0;
    }
    return 1;
}

int screenIsExternalGrabBusy(int grabMode) {
    return (grabMode == GRAB_MOVE || grabMode == GRAB_RESIZE) ? 1 : 0;
}

// ============================================================================
// C3: Ground reference grid + screen-bottom floor line + contact glow helpers
// ============================================================================

void screenGroundRefReset(ScreenGroundRefState* st) {
    if (st == NULL) {
        return;
    }
    memset(st, 0, sizeof(*st));
}

void screenGroundRefStep(ScreenGroundRefState* st, int localMedia, int inRoom,
                         int passthrough, int adjusting, int64_t nowNs,
                         ScreenGroundRefOut* out) {
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (st == NULL) {
        return;
    }
    if (!localMedia || inRoom) {
        st->active = 0;
        st->wasAdjusting = 0;
        return;
    }
    float alpha = 0.0f;
    if (adjusting) {
        st->active = 1;
        st->wasAdjusting = 1;
        st->releaseNs = nowNs;
        alpha = 1.0f;
    }
    else if (st->active) {
        if (st->wasAdjusting) {
            st->wasAdjusting = 0;
            st->releaseNs = nowNs;
        }
        int64_t elapsed = nowNs - st->releaseNs;
        if (elapsed < 0) {
            elapsed = 0;
        }
        if (elapsed <= SCREEN_GROUND_HOLD_NS) {
            alpha = 1.0f;
        }
        else if (elapsed < SCREEN_GROUND_HOLD_NS + SCREEN_GROUND_FADE_NS) {
            alpha = 1.0f - (float)(elapsed - SCREEN_GROUND_HOLD_NS) / (float)SCREEN_GROUND_FADE_NS;
        }
        else {
            st->active = 0;
            alpha = 0.0f;
        }
    }
    int visible = (st->active && alpha > 0.001f) ? 1 : 0;
    if (out != NULL) {
        out->visible = visible;
        out->alpha = visible ? alpha : 0.0f;
        out->showGrid = (visible && !passthrough) ? 1 : 0;
        out->showLineAndGlow = visible;
    }
}

float screenComputeGroundFloorY(int hasStageFloor, float stageFloorY, float headY) {
    if (hasStageFloor) {
        return stageFloorY;
    }
    return headY - SCREEN_GROUND_FALLBACK_DROP_M;
}

void screenComputeGroundLine(XrPosef screenPose, float screenWidth, float screenHeight,
                             float screenRadius, int screenCurved, float floorY,
                             Vec3* outA, Vec3* outB, float* outHeightAboveFloor) {
    float w = screenWidth > 1e-4f ? screenWidth : 1.0f;
    float h = screenHeight > 1e-4f ? screenHeight : (w * (9.0f / 16.0f));
    float halfX = w * 0.5f;
    float botY = -h * 0.5f;
    float cornerZ = 0.0f;
    if (screenCurved && screenRadius > 1e-4f) {
        float fit = cylinderFit(w, screenRadius);
        float halfAngle = cylinderAngle(w, screenRadius) * 0.5f;
        halfX = screenRadius * sinf(halfAngle);
        botY = -(h * fit) * 0.5f;
        cornerZ = screenRadius * (1.0f - cosf(halfAngle));
    }
    Vec3 localL = { -halfX, botY, cornerZ };
    Vec3 localR = {  halfX, botY, cornerZ };
    Vec3 worldL = quatRotate(screenPose.orientation, localL);
    Vec3 worldR = quatRotate(screenPose.orientation, localR);
    worldL.x += screenPose.position.x;
    worldL.y += screenPose.position.y;
    worldL.z += screenPose.position.z;
    worldR.x += screenPose.position.x;
    worldR.y += screenPose.position.y;
    worldR.z += screenPose.position.z;
    if (outA != NULL) {
        outA->x = worldL.x;
        outA->y = floorY;
        outA->z = worldL.z;
    }
    if (outB != NULL) {
        outB->x = worldR.x;
        outB->y = floorY;
        outB->z = worldR.z;
    }
    if (outHeightAboveFloor != NULL) {
        float midY = 0.5f * (worldL.y + worldR.y);
        float above = midY - floorY;
        *outHeightAboveFloor = above > 0.0f ? above : 0.0f;
    }
}

static XrPosef composePoses(XrPosef parent, XrPosef child) {
    XrPosef out;
    out.orientation = quatNorm(quatMul(parent.orientation, child.orientation));
    Vec3 childPos = { child.position.x, child.position.y, child.position.z };
    Vec3 rotPos = quatRotate(parent.orientation, childPos);
    out.position.x = parent.position.x + rotPos.x;
    out.position.y = parent.position.y + rotPos.y;
    out.position.z = parent.position.z + rotPos.z;
    return out;
}

int screenComputeGroundQuads(ScreenGroundCache* cache,
                             XrPosef screenPose, int headLocked, XrPosef headWorldPose,
                             float screenWidth, float screenHeight,
                             float screenRadius, int screenCurved,
                             Vec3 viewerWorldPos, float floorY,
                             ScreenGroundQuads* out) {
    if (out == NULL) {
        return 0;
    }
    // R3: In head-locked mode, transform the view-space screen pose into localSpace so the
    // floor grid and under-screen contact quad stay world-fixed in localSpace.
    XrPosef worldScreenPose = headLocked ? composePoses(headWorldPose, screenPose) : screenPose;

    Vec3 lineA, lineB;
    float heightAbove = 0.0f;
    screenComputeGroundLine(worldScreenPose, screenWidth, screenHeight, screenRadius,
                            screenCurved, floorY, &lineA, &lineB, &heightAbove);

    // Flat floor grid quad lying in localSpace (normal +Y = rotate +Z by -90 deg about +X).
    // Snap centre to integer metres so 1 m grid lines remain world-locked with zero sliding.
    Vec3 xAxis = { 1.0f, 0.0f, 0.0f };
    XrQuaternionf floorFlatOri = axisAngleQuat(xAxis, -(float)M_PI * 0.5f);
    float gridCx = floorf(viewerWorldPos.x + 0.5f);
    float gridCz = floorf(viewerWorldPos.z + 0.5f);

    int contactUpdated = 1;
    if (cache != NULL && cache->valid) {
        float da = sqrtf((lineA.x - cache->lastPosA.x) * (lineA.x - cache->lastPosA.x)
                         + (lineA.z - cache->lastPosA.z) * (lineA.z - cache->lastPosA.z));
        float db = sqrtf((lineB.x - cache->lastPosB.x) * (lineB.x - cache->lastPosB.x)
                         + (lineB.z - cache->lastPosB.z) * (lineB.z - cache->lastPosB.z));
        float df = fabsf(floorY - cache->lastFloorY);
        float dh = fabsf(heightAbove - cache->lastHeightAbove);
        if (da < SCREEN_GROUND_CONTACT_EPS_M && db < SCREEN_GROUND_CONTACT_EPS_M
                && df < SCREEN_GROUND_CONTACT_EPS_M && dh < SCREEN_GROUND_CONTACT_EPS_M) {
            contactUpdated = 0;
        }
    }

    ScreenGroundQuads res;
    if (!contactUpdated && cache != NULL) {
        res = cache->cached;
    }
    else {
        memset(&res, 0, sizeof(res));
        res.floorY = floorY;
        res.lineA = lineA;
        res.lineB = lineB;
        res.heightAboveFloor = heightAbove;

        float dx = lineB.x - lineA.x;
        float dz = lineB.z - lineA.z;
        float segLen = sqrtf(dx * dx + dz * dz);
        Vec3 dirX = segLen > 1e-4f
                ? (Vec3){ dx / segLen, 0.0f, dz / segLen }
                : (Vec3){ 1.0f, 0.0f, 0.0f };
        // Quad normal +Z points straight up (+Y); quad +Y = +Z x +X lies horizontally on the floor.
        Vec3 dirZ = { 0.0f, 1.0f, 0.0f };
        Vec3 dirY = vecCross(dirZ, dirX);
        res.contactPose.orientation = quatFromBasis(dirX, dirY, dirZ);
        res.contactPose.position.x = 0.5f * (lineA.x + lineB.x);
        res.contactPose.position.y = floorY + SCREEN_GROUND_CONTACT_LIFT_M;
        res.contactPose.position.z = 0.5f * (lineA.z + lineB.z);

        float clampedH = clampf(heightAbove, 0.0f, 4.0f);
        float glowSigma = 0.28f + 0.25f * clampedH;
        res.contactWidthM = (segLen > 0.20f ? segLen : 0.20f) / SCREEN_GROUND_LINE_SPAN_FRAC;
        res.contactDepthM = 2.0f * (2.6f * glowSigma);
        res.contactAlphaScale = clampf(1.0f / (1.0f + 0.45f * clampedH), 0.25f, 1.0f);

        if (cache != NULL) {
            cache->valid = 1;
            cache->lastPosA = lineA;
            cache->lastPosB = lineB;
            cache->lastFloorY = floorY;
            cache->lastHeightAbove = heightAbove;
            cache->cached = res;
        }
    }

    res.gridPose.orientation = floorFlatOri;
    res.gridPose.position.x = gridCx;
    res.gridPose.position.y = floorY;
    res.gridPose.position.z = gridCz;
    res.gridSizeM = SCREEN_GROUND_GRID_SIZE_M;

    *out = res;
    return contactUpdated;
}

// ============================================================================
// Pure local-playback input state machine (§6.4, §6.12)
// ============================================================================

void screenInputInit(ScreenInputState* st) {
    memset(st, 0, sizeof(*st));
    st->adjustFovDeg = SCREEN_FOV_DEFAULT_DEG;
    st->adjustDistM = SCREEN_DIST_DEFAULT_M;
    st->preAdjustFovDeg = SCREEN_FOV_DEFAULT_DEG;
    st->preAdjustDistM = SCREEN_DIST_DEFAULT_M;
}

void screenInputReset(ScreenInputState* st) {
    float fov = st->adjustFovDeg;
    float dist = st->adjustDistM;
    memset(st, 0, sizeof(*st));
    st->adjustFovDeg = fov > 0.0f ? fov : SCREEN_FOV_DEFAULT_DEG;
    st->adjustDistM = dist > 0.0f ? dist : SCREEN_DIST_DEFAULT_M;
    st->preAdjustFovDeg = st->adjustFovDeg;
    st->preAdjustDistM = st->adjustDistM;
}

static float angleBetweenDeg(Vec3 a, Vec3 b) {
    float la = sqrtf(vecDot(a, a));
    float lb = sqrtf(vecDot(b, b));
    if (la < 1e-5f || lb < 1e-5f) {
        return 0.0f;
    }
    float d = clampf(vecDot(a, b) / (la * lb), -1.0f, 1.0f);
    return acosf(d) * 180.0f / (float)M_PI;
}

static float snapFovToDetent(float fovDeg) {
    for (int i = 0; i < SCREEN_FOV_DETENT_COUNT; i++) {
        if (fabsf(fovDeg - SCREEN_FOV_DETENTS[i]) <= SCREEN_FOV_SNAP_DEG) {
            return SCREEN_FOV_DETENTS[i];
        }
    }
    return screenClampFov(fovDeg);
}

static float snapDistToDetent(float distM) {
    for (int i = 0; i < SCREEN_DIST_DETENT_COUNT; i++) {
        float d = SCREEN_DIST_DETENTS[i];
        if (fabsf(distM - d) / d <= SCREEN_DIST_SNAP_FRAC) {
            return d;
        }
    }
    return screenClampDist(distM);
}

static void startAdjust(ScreenInputState* st, const ScreenInputFrame* in,
                        int byGrip, int byHand, ScreenInputResult* out) {
    st->adjustActive = 1;
    st->adjustByGrip = byGrip;
    st->adjustByHand = byHand;
    st->adjustAxis = ADJUST_AXIS_NONE;
    st->adjustFovDeg = screenClampDistFov(in->curFovDeg);
    st->adjustDistM = screenClampDist(in->curDistM);
    st->preAdjustFovDeg = st->adjustFovDeg;
    st->preAdjustDistM = st->adjustDistM;
    // The screen's own W, not checked against the angle read off the head: a head 5 mm back
    // from a 0.5 m, 110 deg screen reads 109.5 deg and is still that screen
    st->adjustNominalW = screenKeptNominalWidth(in->curNominalWidthM, st->adjustFovDeg,
                                                st->adjustDistM);
    st->preAdjustNominalW = st->adjustNominalW;
    st->detentHoldUntilNs = 0;
    st->detentHoldAxis = ADJUST_AXIS_NONE;
    st->detentHoldDir = 0;
    st->hasLastDetent = 0;
    st->hasLastSizeDetent = 0;
    st->hasLastDistDetent = 0;
    st->limitHitAxis = ADJUST_AXIS_NONE;
    st->limitHitDir = 0;
    st->sizeLimitDir = 0;
    st->distLimitDir = 0;
    st->sizeAtLimitNow = 0;
    st->distAtLimitNow = 0;
    st->stickPostAdjustLock = 0;
    st->stickXIntent = SCREEN_STICK_INTENT_NONE;
    st->stickXDir = 0;
    // From rest: a glide still running was landed by the press that started this
    memset(&st->sizeMotion, 0, sizeof(st->sizeMotion));
    memset(&st->distMotion, 0, sizeof(st->distMotion));
    st->adjustGliding = 0;
    if (byHand) {
        st->handOrigin = in->handPos;
        st->handAxisOriginFov = st->adjustFovDeg;
        st->handAxisOriginDist = st->adjustDistM;
        st->handStillAnchor = in->handPos;
        st->handStillSinceNs = in->nowNs;
    }
    out->adjustStarted = 1;
}

static void lockStickAfterAdjust(ScreenInputState* st) {
    // Keep right stick inert (NOOP) until BOTH X and Y return inside deadzone,
    // so releasing trigger/grip or pressing B while deflected never fires seek.
    st->stickPostAdjustLock = 1;
    st->stickXIntent = SCREEN_STICK_INTENT_NOOP;
    st->stickXDir = 0;
    st->lStickXLatched = 1;
    st->lStickYDir = 0;
}

// Drops what only means something while the trigger / grip is held
static void clearHeldAdjust(ScreenInputState* st) {
    st->adjustActive = 0;
    st->adjustByGrip = 0;
    st->adjustByHand = 0;
    st->detentHoldUntilNs = 0;
    st->hasLastDetent = 0;
    st->hasLastSizeDetent = 0;
    st->hasLastDistDetent = 0;
    st->limitHitAxis = ADJUST_AXIS_NONE;
    st->limitHitDir = 0;
    st->sizeLimitDir = 0;
    st->distLimitDir = 0;
    st->sizeAtLimitNow = 0;
    st->distAtLimitNow = 0;
}

static void clearMotion(ScreenInputState* st) {
    memset(&st->sizeMotion, 0, sizeof(st->sizeMotion));
    memset(&st->distMotion, 0, sizeof(st->distMotion));
    st->adjustGliding = 0;
}

static void finishAdjustSave(ScreenInputState* st, ScreenInputResult* out) {
    // F4/C2: Save exact visual FOV (12..110 deg) & distance (0.5..40 m) on release.
    // Hand-tracking pinch keeps its existing detent snap behavior. (The stick adjust goes
    // through beginGlide instead and saves here once it has come to rest.)
    if (st->adjustByHand) {
        st->adjustFovDeg = snapFovToDetent(st->adjustFovDeg);
        st->adjustDistM = snapDistToDetent(st->adjustDistM);
        // The hand keeps the angle through a distance change: the width it leaves is the screen's
        st->adjustNominalW = screenNominalWidthFor(0.0f, st->adjustFovDeg, st->adjustDistM);
    }
    else {
        st->adjustFovDeg = screenClampDistFov(st->adjustFovDeg);
        st->adjustDistM = screenClampDist(st->adjustDistM);
    }
    st->adjustActive = 0;
    st->adjustByGrip = 0;
    st->adjustByHand = 0;
    st->adjustAxis = ADJUST_AXIS_NONE;
    st->detentHoldUntilNs = 0;
    st->hasLastDetent = 0;
    st->hasLastSizeDetent = 0;
    st->hasLastDistDetent = 0;
    st->limitHitAxis = ADJUST_AXIS_NONE;
    st->limitHitDir = 0;
    st->sizeLimitDir = 0;
    st->distLimitDir = 0;
    st->sizeAtLimitNow = 0;
    st->distAtLimitNow = 0;
    clearMotion(st);
    lockStickAfterAdjust(st);
    out->adjustSaved = 1;
}

// A glide let go of stops where it is and is saved there (a new press, a grab taking over)
static void commitGlide(ScreenInputState* st, ScreenInputResult* out) {
    st->adjustFovDeg = screenClampDistFov(st->adjustFovDeg);
    st->adjustDistM = screenClampDist(st->adjustDistM);
    clearMotion(st);
    st->adjustAxis = ADJUST_AXIS_NONE;
    out->adjustSaved = 1;
}

static void cancelAdjustUndo(ScreenInputState* st, ScreenInputResult* out) {
    st->adjustFovDeg = st->preAdjustFovDeg;
    st->adjustDistM = st->preAdjustDistM;
    st->adjustNominalW = st->preAdjustNominalW;
    clearMotion(st);
    st->adjustActive = 0;
    st->adjustByGrip = 0;
    st->adjustByHand = 0;
    st->adjustAxis = ADJUST_AXIS_NONE;
    st->detentHoldUntilNs = 0;
    st->hasLastDetent = 0;
    st->hasLastSizeDetent = 0;
    st->hasLastDistDetent = 0;
    st->limitHitAxis = ADJUST_AXIS_NONE;
    st->limitHitDir = 0;
    st->sizeLimitDir = 0;
    st->distLimitDir = 0;
    st->sizeAtLimitNow = 0;
    st->distAtLimitNow = 0;
    lockStickAfterAdjust(st);
    out->adjustUndone = 1;
}

// Checks whether stepping from prev -> next along axis crossed a detent (hand-tracking dwell).
static int checkDetentCross(ScreenInputState* st, int axis, float prev, float next,
                            int dir, int64_t nowNs, int allowHaptic,
                            float* clampedNext, ScreenInputResult* out) {
    const float* detents = axis == ADJUST_AXIS_SIZE ? SCREEN_FOV_DETENTS : SCREEN_DIST_DETENTS;
    int count = axis == ADJUST_AXIS_SIZE ? SCREEN_FOV_DETENT_COUNT : SCREEN_DIST_DETENT_COUNT;
    float clearEps = axis == ADJUST_AXIS_SIZE ? 0.4f : 0.04f;

    if (st->hasLastDetent && st->lastDetentAxis == axis
            && fabsf(prev - st->lastDetentValue) > clearEps) {
        st->hasLastDetent = 0;
    }

    float crossed = 0.0f;
    int found = 0;
    for (int i = 0; i < count; i++) {
        float d = detents[i];
        if (st->hasLastDetent && st->lastDetentAxis == axis
                && fabsf(d - st->lastDetentValue) < 1e-4f) {
            continue;
        }
        // Strictly from one side: a slow stick steps less than any margin,
        // and a value already sitting on the detent does not cross it again
        if ((dir > 0 && prev < d && next >= d)
                || (dir < 0 && prev > d && next <= d)) {
            if (!found || (dir > 0 ? d < crossed : d > crossed)) {
                crossed = d;
                found = 1;
            }
        }
    }
    if (!found) {
        return 0;
    }
    *clampedNext = crossed;
    st->detentHoldUntilNs = nowNs + SCREEN_HAND_DETENT_HOLD_NS;
    st->detentHoldAxis = axis;
    st->detentHoldValue = crossed;
    st->detentHoldDir = dir;
    st->hasLastDetent = 1;
    st->lastDetentAxis = axis;
    st->lastDetentValue = crossed;
    if (allowHaptic && out->hapticEvent == SCREEN_HAPTIC_NONE) {
        out->hapticEvent = SCREEN_HAPTIC_DETENT;
    }
    return 1;
}

// F4: Light detent haptic tick without any sticky dwell freeze or value clamping.
static void checkStickDetentTick(const float* detents, int count, float clearEps,
                                 float prev, float next, int dir,
                                 int* ioHasLast, float* ioLastVal,
                                 ScreenInputResult* out) {
    if (*ioHasLast && fabsf(prev - *ioLastVal) > clearEps) {
        *ioHasLast = 0;
    }
    for (int i = 0; i < count; i++) {
        float d = detents[i];
        if (*ioHasLast && fabsf(d - *ioLastVal) < 1e-4f) {
            continue;
        }
        // Strictly from one side: a slow stick steps less than any margin,
        // and a value already sitting on the detent does not cross it again
        if ((dir > 0 && prev < d && next >= d)
                || (dir < 0 && prev > d && next <= d)) {
            *ioHasLast = 1;
            *ioLastVal = d;
            if (out->hapticEvent == SCREEN_HAPTIC_NONE) {
                out->hapticEvent = SCREEN_HAPTIC_DETENT;
            }
            return;
        }
    }
}

static float stickResponseSquared(float raw) {
    float mag = fabsf(raw);
    if (mag <= SCREEN_STICK_DEADZONE) {
        return 0.0f;
    }
    float norm = clampf((mag - SCREEN_STICK_DEADZONE) / (1.0f - SCREEN_STICK_DEADZONE),
                        0.0f, 1.0f);
    return norm * norm;
}

// ---- Inertia of the stick adjust (SCREEN_ADJUST_RAMP_TAU_S) ----
// Size moves in degrees of angular width, distance in ln(metres). Every step below is the
// closed-form integral over the frame's dt, so how often frames come does not change where
// the screen ends up.

static int axisAtRest(const ScreenAxisMotion* m) {
    return m->mode == SCREEN_AXIS_EASE && m->vel == 0.0f;
}

// Stops an axis dead (a limit), keeping whether the stick drove it and whether its rest has
// been looked at for a detent
static void axisStop(ScreenAxisMotion* m) {
    m->mode = SCREEN_AXIS_EASE;
    m->vel = 0.0f;
    m->travel = 0.0f;
    m->dur = 0.0f;
    m->t = 0.0f;
    m->landOn = 0;
}

// How far a glide or settle has gone after t seconds of it, from where it began
static float axisPos(const ScreenAxisMotion* m, float t) {
    float s = m->dur > 1e-6f ? clampf(t / m->dur, 0.0f, 1.0f) : 1.0f;
    if (m->mode == SCREEN_AXIS_SETTLE) {
        return m->travel * s * s * (3.0f - 2.0f * s);
    }
    float u = 1.0f - s;
    return m->travel * (1.0f - u * u * u);
}

// How fast it is going now, units per second
static float axisVel(const ScreenAxisMotion* m) {
    if (m->mode == SCREEN_AXIS_EASE) {
        return m->vel;
    }
    if (m->dur <= 1e-6f) {
        return 0.0f;
    }
    float s = clampf(m->t / m->dur, 0.0f, 1.0f);
    if (m->mode == SCREEN_AXIS_SETTLE) {
        return m->travel * 6.0f * s * (1.0f - s) / m->dur;
    }
    float u = 1.0f - s;
    return 3.0f * m->travel * u * u / m->dur;
}

// Starts gliding to a stop from velocity v: velocity falls as (1 - t/T)^2 over
// SCREEN_ADJUST_GLIDE_S, covering a third of v x T. Slower than restVel is at rest already.
static void axisGlide(ScreenAxisMotion* m, float v, float restVel) {
    axisStop(m);
    if (fabsf(v) < restVel) {
        return;
    }
    m->mode = SCREEN_AXIS_GLIDE;
    m->travel = v * SCREEN_ADJUST_GLIDE_S / 3.0f;
    m->dur = SCREEN_ADJUST_GLIDE_S;
}

// Advances one axis by dt. cmd is the rate the stick asks for (units per second) and hasCmd
// whether the stick is out of its deadzone on this axis. Returns how far the axis moves on
// this frame; *outLanded is set on the frame a glide or settle reaches its end.
static float axisStep(ScreenAxisMotion* m, float cmd, int hasCmd, float dt, float restVel,
                      int* outLanded) {
    *outLanded = 0;
    if (dt <= 0.0f) {
        return 0.0f;
    }
    if (hasCmd) {
        // Eases toward the stick's rate from however fast it is going now (a glide or settle
        // under way is picked up where it is): v(t) = cmd + (v0 - cmd) e^(-t/tau)
        float v0 = axisVel(m);
        axisStop(m);
        m->touched = 1;
        float k = expf(-dt / SCREEN_ADJUST_RAMP_TAU_S);
        float moved = cmd * dt + (v0 - cmd) * SCREEN_ADJUST_RAMP_TAU_S * (1.0f - k);
        m->vel = cmd + (v0 - cmd) * k;
        return moved;
    }
    if (m->mode == SCREEN_AXIS_EASE) {
        if (m->vel == 0.0f) {
            return 0.0f;
        }
        axisGlide(m, m->vel, restVel);
        if (m->mode == SCREEN_AXIS_EASE) {
            return 0.0f;
        }
    }
    float t0 = m->t;
    float t1 = t0 + dt < m->dur ? t0 + dt : m->dur;
    float moved = axisPos(m, t1) - axisPos(m, t0);
    m->t = t1;
    if (t1 >= m->dur) {
        *outLanded = 1;
        m->mode = SCREEN_AXIS_EASE;
        m->vel = 0.0f;
    }
    return moved;
}

// The detent a value is within snapping reach of (SCREEN_FOV_SNAP_DEG / SCREEN_DIST_SNAP_FRAC)
static int detentNear(int isDist, float value, float* outDetent) {
    if (isDist) {
        for (int i = 0; i < SCREEN_DIST_DETENT_COUNT; i++) {
            float d = SCREEN_DIST_DETENTS[i];
            if (fabsf(value - d) / d <= SCREEN_DIST_SNAP_FRAC) {
                *outDetent = d;
                return 1;
            }
        }
        return 0;
    }
    for (int i = 0; i < SCREEN_FOV_DETENT_COUNT; i++) {
        if (fabsf(value - SCREEN_FOV_DETENTS[i]) <= SCREEN_FOV_SNAP_DEG) {
            *outDetent = SCREEN_FOV_DETENTS[i];
            return 1;
        }
    }
    return 0;
}

// Units from cur to target along an axis (ln ratio for distance)
static float axisSpan(int isDist, float cur, float target) {
    if (isDist) {
        return (cur > 1e-6f && target > 1e-6f) ? logf(target / cur) : 0.0f;
    }
    return target - cur;
}

// At the release: an axis still moving glides to a stop from where it is, re-timed to land on
// a detent when its natural end falls within snapping reach of one still ahead (velocity is
// unchanged at the switch: 3 x travel / dur stays the same). An axis already at rest is left
// to the settle once everything has stopped.
static void planReleaseAxis(ScreenAxisMotion* m, int isDist, float cur, float restVel,
                            int mayRetarget) {
    m->glideDir = 0;
    if (m->mode == SCREEN_AXIS_EASE) {
        if (m->vel == 0.0f) {
            return;
        }
        axisGlide(m, m->vel, restVel);
    }
    else if (m->mode == SCREEN_AXIS_GLIDE) {
        // What is left of a glide is the same curve over what is left of its time
        float rest = m->travel - axisPos(m, m->t);
        float left = m->dur - m->t;
        m->travel = rest;
        m->dur = left;
        m->t = 0.0f;
        if (left <= 1e-6f) {
            axisStop(m);
        }
    }
    if (m->mode == SCREEN_AXIS_GLIDE) {
        m->glideDir = m->travel > 0.0f ? 1 : -1;
    }
    if (m->mode != SCREEN_AXIS_GLIDE || !m->touched || !mayRetarget) {
        return;
    }
    float naturalEnd = isDist ? cur * expf(m->travel) : cur + m->travel;
    float detent = 0.0f;
    if (!detentNear(isDist, naturalEnd, &detent)) {
        return;
    }
    float need = axisSpan(isDist, cur, detent);
    if (need * m->travel <= 0.0f) {
        return;
    }
    float dur = m->dur * need / m->travel;
    if (dur < SCREEN_ADJUST_RETARGET_MIN * m->dur || dur > SCREEN_ADJUST_RETARGET_MAX * m->dur
            || dur < SCREEN_ADJUST_RETARGET_FLOOR_S) {
        return;
    }
    m->travel = need;
    m->dur = dur;
    m->t = 0.0f;
    m->landOn = 1;
    m->landValue = detent;
}

// Once an axis the stick drove is at rest after the release: eases onto a detent within
// snapping reach, from rest to rest, unless that would turn back against the glide that
// brought it here (it went past the detent on purpose). Looked at once per release.
static void maybeSettle(ScreenAxisMotion* m, int isDist, float cur) {
    if (m->settleTried || !axisAtRest(m)) {
        return;
    }
    m->settleTried = 1;
    float detent = 0.0f;
    if (!m->touched || !detentNear(isDist, cur, &detent)) {
        return;
    }
    float need = axisSpan(isDist, cur, detent);
    if (fabsf(need) < 1e-6f || need * (float)m->glideDir < 0.0f) {
        return;
    }
    m->mode = SCREEN_AXIS_SETTLE;
    m->vel = 0.0f;
    m->travel = need;
    m->dur = SCREEN_ADJUST_SETTLE_S;
    m->t = 0.0f;
    m->landOn = 1;
    m->landValue = detent;
}

// Moves the screen by one frame of both axes' motion. held: the trigger / grip is still down,
// so the stick drives (and ticks its detents and limits); otherwise it is the glide after the
// release, which neither reads the stick nor ticks, except landing on a detent.
static void stepStickAdjust(ScreenInputState* st, const ScreenInputFrame* in,
                            ScreenInputResult* out, int held) {
    float sx = held ? in->rStickX : 0.0f;
    float sy = held ? in->rStickY : 0.0f;
    float ax = fabsf(sx);
    float ay = fabsf(sy);
    float curveX = stickResponseSquared(sx);
    float curveY = stickResponseSquared(sy);
    int dirX = curveX > 0.0f ? (sx > 0.0f ? 1 : -1) : 0;
    int dirY = curveY > 0.0f ? (sy > 0.0f ? 1 : -1) : 0;
    float dt = in->dt > 0.0f ? in->dt : 0.0f;

    // F4: Both axes act simultaneously (no Rule 7 axis lock). Highlight dominant axis on
    // readout; once the stick is centred it stays on the axis still coming to rest.
    if (dirX != 0 || dirY != 0) {
        st->adjustAxis = ax >= ay ? ADJUST_AXIS_SIZE : ADJUST_AXIS_DIST;
    }
    else if (held && axisAtRest(&st->sizeMotion) && axisAtRest(&st->distMotion)) {
        st->adjustAxis = ADJUST_AXIS_NONE;
    }

    // Y axis: forward (+Y) pushes screen farther away at CONSTANT NOMINAL WIDTH, so angular
    // size shrinks receding and grows approaching; past 12 / 110 deg the width shown gives way
    // to hold the angle (the nominal width does not), and the distance stops only at 0.5 / 40 m.
    // A12: Latch distLimitDir until stick Y returns to centre (dirY == 0) so hitting the
    // distance limit emits ONE haptic tick and never buzzes repeatedly.
    int landed = 0;
    float dLog = axisStep(&st->distMotion, (float)dirY * curveY * logf(SCREEN_DIST_LOG_RATE),
                          dirY != 0, dt, SCREEN_ADJUST_REST_LOG_DIST_S, &landed);
    int landOnDist = landed && st->distMotion.landOn;
    if (dLog != 0.0f || landOnDist) {
        float prevDist = st->adjustDistM;
        float prevFov = st->adjustFovDeg;
        float targetDist = landOnDist ? st->distMotion.landValue : prevDist * expf(dLog);
        float nextFov = prevFov;
        float nextDist = prevDist;
        // The nominal width is kept: brought back, the screen is the angle it was
        int hitLimit = screenApplyDistanceNominal(st->adjustNominalW, prevDist, targetDist,
                                                  &nextFov, &nextDist);
        int mdir = targetDist > prevDist ? 1 : (targetDist < prevDist ? -1 : 0);
        if (held && mdir != 0) {
            checkStickDetentTick(SCREEN_DIST_DETENTS, SCREEN_DIST_DETENT_COUNT, 0.04f,
                                 prevDist, nextDist, mdir,
                                 &st->hasLastDistDetent, &st->lastDistDetentValue, out);
        }
        st->adjustDistM = nextDist;
        st->adjustFovDeg = nextFov;
        if (hitLimit) {
            // Exactly at the limit, and no glide carries on past it
            axisStop(&st->distMotion);
            if (dirY != 0 && mdir == dirY) {
                st->distAtLimitNow = dirY;
                if (st->distLimitDir != dirY) {
                    st->distLimitDir = dirY;
                    st->limitHitAxis = ADJUST_AXIS_DIST;
                    st->limitHitDir = dirY;
                    out->hapticEvent = SCREEN_HAPTIC_LIMIT;
                }
            }
        }
        else {
            st->distAtLimitNow = 0;
            if (landOnDist && out->hapticEvent == SCREEN_HAPTIC_NONE) {
                out->hapticEvent = SCREEN_HAPTIC_DETENT;
            }
        }
        if (landed) {
            st->distMotion.landOn = 0;
        }
    }
    if (dirY == 0) {
        st->distLimitDir = 0;
        st->distAtLimitNow = 0;
    }

    // X axis: right (+X) enlarges physical size at constant distance, keeping the
    // size axis's own [30..90 deg] limits (C2). If a prior distance push moved FOV
    // outside [30..90 deg], pushing further past that edge hits the size limit cleanly
    // without snapping, while pushing back toward [30..90 deg] moves smoothly.
    landed = 0;
    float dFov = axisStep(&st->sizeMotion, (float)dirX * curveX * SCREEN_FOV_SPEED_DEG_S,
                          dirX != 0, dt, SCREEN_ADJUST_REST_FOV_DEG_S, &landed);
    int landOnSize = landed && st->sizeMotion.landOn;
    if (dFov != 0.0f || landOnSize) {
        float prevFov = st->adjustFovDeg;
        float nextFov = landOnSize ? st->sizeMotion.landValue : prevFov + dFov;
        int mdir = nextFov > prevFov ? 1 : (nextFov < prevFov ? -1 : 0);
        int hitMin = 0;
        int hitMax = 0;
        float clampedFov = nextFov;
        if (mdir < 0) {
            if (prevFov <= SCREEN_FOV_MIN_DEG + 1e-4f) {
                clampedFov = prevFov;
                hitMin = 1;
            }
            else if (nextFov <= SCREEN_FOV_MIN_DEG) {
                clampedFov = SCREEN_FOV_MIN_DEG;
                hitMin = 1;
            }
        }
        else if (mdir > 0) {
            if (prevFov >= SCREEN_FOV_MAX_DEG - 1e-4f) {
                clampedFov = prevFov;
                hitMax = 1;
            }
            else if (nextFov >= SCREEN_FOV_MAX_DEG) {
                clampedFov = SCREEN_FOV_MAX_DEG;
                hitMax = 1;
            }
        }
        clampedFov = screenClampDistFov(clampedFov);
        if (held && mdir != 0) {
            checkStickDetentTick(SCREEN_FOV_DETENTS, SCREEN_FOV_DETENT_COUNT, 0.4f,
                                 prevFov, clampedFov, mdir,
                                 &st->hasLastSizeDetent, &st->lastSizeDetentValue, out);
        }
        if (fabsf(clampedFov - prevFov) > 1e-6f) {
            // A new size: the width it is now shown at is the screen's (nothing changes at a
            // limit, where a pushed-out screen keeps the narrower width it was given)
            st->adjustNominalW = screenNominalWidthFor(0.0f, clampedFov, st->adjustDistM);
        }
        st->adjustFovDeg = clampedFov;
        if (hitMin || hitMax) {
            axisStop(&st->sizeMotion);
            if (dirX != 0 && mdir == dirX) {
                st->sizeAtLimitNow = dirX;
                if (st->sizeLimitDir != dirX) {
                    st->sizeLimitDir = dirX;
                    st->limitHitAxis = ADJUST_AXIS_SIZE;
                    st->limitHitDir = dirX;
                    out->hapticEvent = SCREEN_HAPTIC_LIMIT;
                }
            }
        }
        else {
            st->sizeAtLimitNow = 0;
            if (landOnSize && out->hapticEvent == SCREEN_HAPTIC_NONE) {
                out->hapticEvent = SCREEN_HAPTIC_DETENT;
            }
        }
        if (landed) {
            st->sizeMotion.landOn = 0;
        }
    }
    if (dirX == 0) {
        st->sizeLimitDir = 0;
        st->sizeAtLimitNow = 0;
    }

    if (st->sizeLimitDir == 0 && st->distLimitDir == 0) {
        st->limitHitAxis = ADJUST_AXIS_NONE;
        st->limitHitDir = 0;
    }
}

// After the release: once both axes are at rest, each the stick drove may settle onto a detent
// (distance first: it moves the angular width too, so the size settles after it), and when
// nothing is left moving the adjust is saved where it came to rest.
static void glideSettleOrFinish(ScreenInputState* st, ScreenInputResult* out) {
    if (!st->adjustGliding) {
        return;
    }
    if (axisAtRest(&st->distMotion)) {
        maybeSettle(&st->distMotion, 1, st->adjustDistM);
    }
    if (axisAtRest(&st->distMotion) && axisAtRest(&st->sizeMotion)) {
        maybeSettle(&st->sizeMotion, 0, st->adjustFovDeg);
    }
    if (axisAtRest(&st->distMotion) && axisAtRest(&st->sizeMotion)) {
        st->adjustFovDeg = screenClampDistFov(st->adjustFovDeg);
        st->adjustDistM = screenClampDist(st->adjustDistM);
        clearMotion(st);
        st->adjustAxis = ADJUST_AXIS_NONE;
        out->adjustSaved = 1;
    }
}

// The trigger / grip let go of a stick adjust: from here it glides (and maybe settles) to rest
// and is saved there. B still undoes it until then.
static void beginGlide(ScreenInputState* st) {
    clearHeldAdjust(st);
    lockStickAfterAdjust(st);
    st->adjustGliding = 1;
    st->distMotion.settleTried = 0;
    st->sizeMotion.settleTried = 0;
    planReleaseAxis(&st->distMotion, 1, st->adjustDistM, SCREEN_ADJUST_REST_LOG_DIST_S, 1);
    // The size glide lands on its detent exactly only while the distance (which moves the
    // angular width too) is not moving; otherwise the settle at rest takes it
    planReleaseAxis(&st->sizeMotion, 0, st->adjustFovDeg, SCREEN_ADJUST_REST_FOV_DEG_S,
                    axisAtRest(&st->distMotion));
}

int screenInputAdjustHoldsScreen(const ScreenInputState* st) {
    return (st != NULL && (st->adjustActive || st->adjustGliding)) ? 1 : 0;
}

int screenInputStopGlide(ScreenInputState* st) {
    if (st == NULL || !st->adjustGliding) {
        return 0;
    }
    clearMotion(st);
    st->adjustAxis = ADJUST_AXIS_NONE;
    st->glideCommitRequested = 0;
    return 1;
}

int screenInputStopGlideSaveNext(ScreenInputState* st) {
    if (!screenInputStopGlide(st)) {
        return 0;
    }
    st->restSavePending = 1;
    return 1;
}

int screenInputLandGlide(ScreenInputState* st, float* fovDeg, float* distM) {
    if (st == NULL || !st->adjustGliding) {
        return 0;
    }
    st->adjustFovDeg = screenClampDistFov(st->adjustFovDeg);
    st->adjustDistM = screenClampDist(st->adjustDistM);
    if (fovDeg != NULL) {
        *fovDeg = st->adjustFovDeg;
    }
    if (distM != NULL) {
        *distM = st->adjustDistM;
    }
    screenInputStopGlide(st);
    return 1;
}

float screenInputNominalWidth(const ScreenInputState* st) {
    return st != NULL ? st->adjustNominalW : 0.0f;
}

int screenInputRequestGlideCommit(ScreenInputState* st) {
    if (st == NULL || !st->adjustGliding) {
        return 0;
    }
    st->glideCommitRequested = 1;
    return 1;
}

// A held trigger / grip going on to a new stick adjust while the last one still glides: that
// glide lands where it is and is saved there first, and the new adjust starts on the next frame
// from the saved screen (so its B undo goes back there, not to before the glide). Returns 1 if
// it landed one, and the caller then waits a frame.
static int landGlideBeforeAdjust(ScreenInputState* st, ScreenInputResult* out) {
    if (!st->adjustGliding) {
        return 0;
    }
    commitGlide(st, out);
    return 1;
}

static void stepHandAdjust(ScreenInputState* st, const ScreenInputFrame* in,
                           ScreenInputResult* out) {
    Vec3 delta = vecSub(in->handPos, st->handOrigin);
    float dx = vecDot(delta, in->headRight);
    float dfwd = vecDot(delta, in->headForward);
    float adx = fabsf(dx);
    float adf = fabsf(dfwd);

    if (st->adjustAxis == ADJUST_AXIS_NONE) {
        if (adx < SCREEN_HAND_DEADZONE_M && adf < SCREEN_HAND_DEADZONE_M) {
            return;
        }
        st->adjustAxis = adx >= adf ? ADJUST_AXIS_SIZE : ADJUST_AXIS_DIST;
        st->handOrigin = in->handPos;
        st->handAxisOriginFov = st->adjustFovDeg;
        st->handAxisOriginDist = st->adjustDistM;
        st->handStillAnchor = in->handPos;
        st->handStillSinceNs = in->nowNs;
        st->detentHoldUntilNs = 0;
        return;
    }

    // §6.4 hand-tracking axis lock matches controller stick: pausing along the
    // locked axis (or returning to its deadzone) releases the lock and
    // re-anchors the hand so the user can switch axes within the same pinch.
    if (st->detentHoldUntilNs == 0) {
        Vec3 stillDelta = vecSub(in->handPos, st->handStillAnchor);
        float lockedMove = st->adjustAxis == ADJUST_AXIS_SIZE
                ? fabsf(vecDot(stillDelta, in->headRight))
                : fabsf(vecDot(stillDelta, in->headForward));
        if (lockedMove >= SCREEN_HAND_UNLOCK_STILL_M) {
            st->handStillAnchor = in->handPos;
            st->handStillSinceNs = in->nowNs;
        }
        else if (in->nowNs - st->handStillSinceNs >= SCREEN_HAND_UNLOCK_PAUSE_NS) {
            st->adjustAxis = ADJUST_AXIS_NONE;
            st->handOrigin = in->handPos;
            st->handAxisOriginFov = st->adjustFovDeg;
            st->handAxisOriginDist = st->adjustDistM;
            st->handStillAnchor = in->handPos;
            st->handStillSinceNs = in->nowNs;
            st->detentHoldUntilNs = 0;
            st->detentHoldDir = 0;
            return;
        }
    }
    else {
        st->handStillAnchor = in->handPos;
        st->handStillSinceNs = in->nowNs;
    }

    if (st->adjustAxis == ADJUST_AXIS_SIZE) {
        float prev = st->adjustFovDeg;
        float target = st->handAxisOriginFov + dx * SCREEN_HAND_FOV_DEG_PER_M;
        int dir = target > prev ? 1 : (target < prev ? -1 : 0);
        if (st->detentHoldUntilNs != 0 && st->detentHoldAxis == ADJUST_AXIS_SIZE) {
            if (dir != 0 && dir != st->detentHoldDir) {
                st->detentHoldUntilNs = 0;
                st->hasLastDetent = 0;
            }
            else if (in->nowNs < st->detentHoldUntilNs) {
                st->adjustFovDeg = st->detentHoldValue;
                return;
            }
            else {
                st->detentHoldUntilNs = 0;
                // Re-anchor smoothly so screen doesn't jump after 300 ms visual pause
                st->handOrigin = in->handPos;
                st->handAxisOriginFov = st->detentHoldValue;
                st->handStillAnchor = in->handPos;
                st->handStillSinceNs = in->nowNs;
                st->adjustFovDeg = st->detentHoldValue;
                return;
            }
        }
        float clamped = target;
        if (dir != 0 && checkDetentCross(st, ADJUST_AXIS_SIZE, prev, target, dir, in->nowNs,
                                         0, &clamped, out)) {
            st->adjustFovDeg = clamped;
            return;
        }
        st->adjustFovDeg = screenClampFov(target);
    }
    else {
        float prev = st->adjustDistM;
        float steps = dfwd / SCREEN_HAND_DIST_STEP_M;
        float target = st->handAxisOriginDist * powf(SCREEN_HAND_DIST_FACTOR, steps);
        int dir = target > prev ? 1 : (target < prev ? -1 : 0);
        if (st->detentHoldUntilNs != 0 && st->detentHoldAxis == ADJUST_AXIS_DIST) {
            if (dir != 0 && dir != st->detentHoldDir) {
                st->detentHoldUntilNs = 0;
                st->hasLastDetent = 0;
            }
            else if (in->nowNs < st->detentHoldUntilNs) {
                st->adjustDistM = st->detentHoldValue;
                return;
            }
            else {
                st->detentHoldUntilNs = 0;
                st->handOrigin = in->handPos;
                st->handAxisOriginDist = st->detentHoldValue;
                st->handStillAnchor = in->handPos;
                st->handStillSinceNs = in->nowNs;
                st->adjustDistM = st->detentHoldValue;
                return;
            }
        }
        float clamped = target;
        if (dir != 0 && checkDetentCross(st, ADJUST_AXIS_DIST, prev, target, dir, in->nowNs,
                                         0, &clamped, out)) {
            st->adjustDistM = clamped;
            return;
        }
        st->adjustDistM = screenClampDist(target);
    }
}

static int isControlTarget(int target) {
    return target == SCREEN_TARGET_CONTROL
            || target == SCREEN_TARGET_PALETTE_ROW
            || target == SCREEN_TARGET_PALETTE_OTHER
            || target == SCREEN_TARGET_CARD;
}

void screenCtrlSyncButtons(ScreenInputState* st, int triggerDown, int gripDown,
                           int btnB, int btnY) {
    if (st == NULL) {
        return;
    }
    st->prevTrigger = triggerDown ? 1 : 0;
    st->prevGrip = gripDown ? 1 : 0;
    st->prevB = btnB ? 1 : 0;
    st->prevY = btnY ? 1 : 0;
    st->trigState = triggerDown ? SCREEN_HOLD_CANCELLED : SCREEN_HOLD_IDLE;
    st->gripState = gripDown ? SCREEN_GRIP_CANCELLED : SCREEN_GRIP_IDLE;
}

void screenInputStep(ScreenInputState* st, const ScreenInputFrame* in,
                     ScreenInputResult* out) {
    memset(out, 0, sizeof(*out));
    out->sizePresetIdx = SCREEN_PRESET_NONE;

    if (!st->adjustActive && !st->adjustGliding) {
        st->adjustFovDeg = screenClampDistFov(in->curFovDeg);
        st->adjustDistM = screenClampDist(in->curDistM);
        st->adjustNominalW = screenKeptNominalWidth(in->curNominalWidthM, st->adjustFovDeg,
                                                    st->adjustDistM);
    }
    if (st->restSavePending) {
        // A glide a recentre stopped: saved as the screen now reads, as this frame's numbers
        st->restSavePending = 0;
        if (!st->adjustActive && !st->adjustGliding) {
            out->adjustSavedInPlace = 1;
        }
    }
    if (st->glideCommitRequested) {
        // A palette press this frame: the glide lands where the last frame put it, saved there,
        // before the press is heard
        st->glideCommitRequested = 0;
        if (st->adjustGliding) {
            commitGlide(st, out);
        }
    }

    // Mutual exclusion with external bar-move / corner-resize grab: never start
    // screen adjust or fire stale trigger/grip releases when an external grab
    // finishes; keep previous edges synced every frame.
    if (in->externalGrabActive) {
        if (st->adjustActive) {
            cancelAdjustUndo(st, out);
        }
        else if (st->adjustGliding) {
            // The grab takes the screen from where the glide had it
            commitGlide(st, out);
        }
        st->trigState = in->triggerDown ? SCREEN_HOLD_CANCELLED : SCREEN_HOLD_IDLE;
        st->gripState = in->gripDown ? SCREEN_GRIP_CANCELLED : SCREEN_GRIP_IDLE;
        st->menuDownNs = 0;
        st->menuLongFired = 0;
        out->fovDeg = st->adjustFovDeg;
        out->distM = st->adjustDistM;
        out->nominalWidthM = st->adjustNominalW;
        out->diagonalInches = screenDiagonalInches(out->fovDeg, out->distM);
        out->sizePresetIdx = screenSizePresetIndex(out->fovDeg);
        st->prevTrigger = in->triggerDown ? 1 : 0;
        st->prevGrip = in->gripDown ? 1 : 0;
        st->prevA = in->btnA ? 1 : 0;
        st->prevB = in->btnB ? 1 : 0;
        st->prevY = in->btnY ? 1 : 0;
        st->prevMenu = in->btnMenu ? 1 : 0;
        st->prevRStickClick = in->rStickClick ? 1 : 0;
        return;
    }

    int trigEdge = in->triggerDown && !st->prevTrigger;
    int trigRelease = !in->triggerDown && st->prevTrigger;
    int gripEdge = in->gripDown && !st->prevGrip;
    int gripRelease = !in->gripDown && st->prevGrip;
    int aEdge = in->btnA && !st->prevA;
    int bEdge = in->btnB && !st->prevB;
    int yEdge = in->btnY && !st->prevY;
    int menuEdge = in->btnMenu && !st->prevMenu;
    int menuRelease = !in->btnMenu && st->prevMenu;
    int rClickEdge = in->rStickClick && !st->prevRStickClick;

    float rx = in->rStickX;
    float ry = in->rStickY;
    float rStickMax = fabsf(rx) > fabsf(ry) ? fabsf(rx) : fabsf(ry);
    // A held trigger / grip went on to a new adjust this frame, after landing a glide first: it
    // starts next frame, and the grip is not a drag meanwhile
    int adjustDeferred = 0;

    // 1. B button priority (Rule 10):
    //    adjust undo -> close card -> close palette -> double-B exit
    //    (an adjust still gliding after its release is not saved yet, so B undoes it too)
    if (bEdge) {
        if (st->adjustActive || st->adjustGliding) {
            cancelAdjustUndo(st, out);
            out->bAction = SCREEN_B_UNDO_ADJUST;
            if (in->triggerDown) {
                st->trigState = SCREEN_HOLD_CANCELLED;
            }
            if (in->gripDown) {
                st->gripState = SCREEN_GRIP_CANCELLED;
            }
            st->lastBExitPromptNs = 0;
        }
        else if (in->cardKind != SCREEN_CARD_NONE) {
            out->bAction = SCREEN_B_CLOSE_CARD;
            st->lastBExitPromptNs = 0;
        }
        else if (in->paletteOpen && !in->paletteOnHand) {
            out->bAction = SCREEN_B_CLOSE_PALETTE;
            st->lastBExitPromptNs = 0;
        }
        else {
            if (st->lastBExitPromptNs != 0
                    && in->nowNs - st->lastBExitPromptNs <= SCREEN_B_EXIT_WINDOW_NS) {
                out->bAction = SCREEN_B_EXIT_CONFIRM;
                st->lastBExitPromptNs = 0;
            }
            else {
                out->bAction = SCREEN_B_EXIT_PROMPT;
                st->lastBExitPromptNs = in->nowNs;
            }
        }
    }

    // A new press while the last adjust is still gliding lands it where it is first, so what
    // the press goes on to do starts from a saved screen
    if (st->adjustGliding && (trigEdge || gripEdge)) {
        commitGlide(st, out);
    }

    // 2. Trigger / Pinch handling (Rules 1-6, 12, and hand-tracking pinch adjust)
    if (trigEdge) {
        if (isControlTarget(in->target)) {
            // Rule 1: trigger on any control / bar / palette / card never adjusts screen
            st->trigState = SCREEN_HOLD_CONTROL;
            out->clickControl = 1;
        }
        else if (in->target == SCREEN_TARGET_SCREEN) {
            st->trigState = SCREEN_HOLD_ON_SCREEN;
            st->trigDownNs = in->nowNs;
            st->trigStickLeftDz = rStickMax > SCREEN_STICK_DEADZONE;
            st->trigPrePushed = rStickMax > SCREEN_STICK_DEADZONE;
            st->trigHandMode = in->isHandTracking ? 1 : 0;
            st->trigStartDir = in->aimDir;
            st->trigMaxDriftDeg = 0.0f;
        }
        else {
            st->trigState = SCREEN_HOLD_CANCELLED;
        }
    }

    if (in->triggerDown && (st->trigState == SCREEN_HOLD_ON_SCREEN
                            || st->trigState == SCREEN_HOLD_HINTED)) {
        if (in->target != SCREEN_TARGET_SCREEN) {
            // Rule 6: ray left screen before adjust started -> cancel, no pause on release
            st->trigState = SCREEN_HOLD_CANCELLED;
        }
        else if (st->trigHandMode) {
            float drift = angleBetweenDeg(in->aimDir, st->trigStartDir);
            if (drift > st->trigMaxDriftDeg) {
                st->trigMaxDriftDeg = drift;
            }
            if (in->triggerAdjustEnabled && !in->inRoom && !st->adjustActive
                    && (in->nowNs - st->trigDownNs) >= SCREEN_CLICK_HOLD_NS) {
                if (st->trigMaxDriftDeg < SCREEN_HAND_DRIFT_MAX_DEG) {
                    if (landGlideBeforeAdjust(st, out)) {
                        adjustDeferred = 1;
                    }
                    else {
                        st->trigState = SCREEN_HOLD_ADJUSTING;
                        startAdjust(st, in, 0, 1, out);
                    }
                }
                else {
                    st->trigState = SCREEN_HOLD_CANCELLED;
                }
            }
        }
        else {
            if (rStickMax > SCREEN_STICK_DEADZONE) {
                st->trigStickLeftDz = 1;
            }
            if (st->trigPrePushed && rStickMax <= SCREEN_STICK_DEADZONE) {
                // Rule 5: stick returned to deadzone; next push enters adjust
                st->trigPrePushed = 0;
            }
            if (in->triggerAdjustEnabled && !in->inRoom && !st->adjustActive
                    && !st->trigPrePushed) {
                if (rStickMax > SCREEN_STICK_DEADZONE) {
                    // F4d: enter adjust as soon as stick leaves deadzone (0.25)
                    if (landGlideBeforeAdjust(st, out)) {
                        adjustDeferred = 1;
                    }
                    else {
                        st->trigState = SCREEN_HOLD_ADJUSTING;
                        startAdjust(st, in, 0, 0, out);
                    }
                }
                else if (st->trigState == SCREEN_HOLD_ON_SCREEN && !st->trigStickLeftDz
                         && (in->nowNs - st->trigDownNs) >= SCREEN_CLICK_HOLD_NS) {
                    // G1: The controller-attached stick badge (after 120 ms) replaces the old
                    // 350 ms text hint toast. Keep SCREEN_HOLD_HINTED so releasing after >= 350 ms
                    // still does not toggle play/pause.
                    st->trigState = SCREEN_HOLD_HINTED;
                }
            }
        }
    }

    if (trigRelease) {
        if (st->trigState == SCREEN_HOLD_ADJUSTING && st->adjustActive && !st->adjustByGrip) {
            if (st->adjustByHand) {
                finishAdjustSave(st, out);
            }
            else {
                beginGlide(st);
            }
        }
        else if (st->trigState == SCREEN_HOLD_ON_SCREEN && in->target == SCREEN_TARGET_SCREEN) {
            // Rule 2 applies universally (including when triggerAdjustEnabled == 0
            // per Rule 12 or in a 3D room): click requires < 350 ms release AND
            // stick staying inside deadzone.
            if ((in->nowNs - st->trigDownNs) < SCREEN_CLICK_HOLD_NS
                    && !st->trigStickLeftDz) {
                out->playPause = 1;
            }
        }
        st->trigState = SCREEN_HOLD_IDLE;
    }

    // 3. Grip handling: sphere drag or grip + stick screen adjust (works even
    //    when triggerAdjustEnabled == 0 per Rule 12)
    if (gripEdge && !in->isHandTracking) {
        if (in->target == SCREEN_TARGET_SCREEN && !in->inRoom && !st->adjustActive) {
            st->gripState = SCREEN_GRIP_SPHERE;
            st->gripPrePushed = rStickMax > SCREEN_STICK_DEADZONE;
        }
        else {
            st->gripState = SCREEN_GRIP_CANCELLED;
        }
    }

    if (in->gripDown && st->gripState == SCREEN_GRIP_SPHERE) {
        if (st->gripPrePushed && rStickMax <= SCREEN_STICK_DEADZONE) {
            st->gripPrePushed = 0;
        }
        if (!st->gripPrePushed && !st->adjustActive && rStickMax > SCREEN_STICK_DEADZONE) {
            if (landGlideBeforeAdjust(st, out)) {
                adjustDeferred = 1;
            }
            else {
                st->gripState = SCREEN_GRIP_ADJUSTING;
                startAdjust(st, in, 1, 0, out);
            }
        }
    }

    if (gripRelease) {
        if (st->gripState == SCREEN_GRIP_ADJUSTING && st->adjustActive && st->adjustByGrip) {
            beginGlide(st);
        }
        st->gripState = SCREEN_GRIP_IDLE;
    }

    // 4. Step active screen adjust (stick or hand-tracking)
    if (st->adjustActive) {
        st->menuDownNs = 0;
        st->menuLongFired = 0;
        if (st->adjustByHand) {
            stepHandAdjust(st, in, out);
            // The hand sets the angle and the distance each as itself: the width shown is the
            // screen's
            st->adjustNominalW = screenNominalWidthFor(0.0f, st->adjustFovDeg, st->adjustDistM);
        }
        else {
            stepStickAdjust(st, in, out, 1);
        }
    }
    else {
        if (st->adjustGliding) {
            // Let go: the glide runs from the last held frame, so the release frame's dt is
            // part of it (the same time whatever the frame rate), then settles and saves
            stepStickAdjust(st, in, out, 0);
            glideSettleOrFinish(st, out);
        }
        // 5. Non-adjust buttons (A, Y, Menu, Right stick click, Left stick, Right stick X)
        if (aEdge) {
            // §6.4: A toggles play/pause in every column except "adjusting"
            out->playPause = 1;
        }
        if (yEdge) {
            out->yToggleDanmaku = 1;
        }
        if (menuEdge) {
            st->menuDownNs = in->nowNs;
            st->menuLongFired = 0;
        }
        if (in->btnMenu && !st->menuLongFired && st->menuDownNs != 0
                && (in->nowNs - st->menuDownNs) >= SCREEN_MENU_LONG_PRESS_NS) {
            st->menuLongFired = 1;
            out->menuLongPress = 1;
        }
        if (menuRelease) {
            if (!st->menuLongFired && st->menuDownNs != 0) {
                out->menuTogglePalette = 1;
            }
            st->menuDownNs = 0;
            st->menuLongFired = 0;
        }
        if (rClickEdge && in->paletteOpen && in->target == SCREEN_TARGET_PALETTE_ROW) {
            out->paletteRowReset = 1;
        }

        // Left stick: palette tabs (X) and page scroll (Y) only while palette is open
        if (in->paletteOpen) {
            float alx = fabsf(in->lStickX);
            float aly = fabsf(in->lStickY);
            if (alx <= SCREEN_STICK_DEADZONE) {
                st->lStickXLatched = 0;
            }
            else if (!st->lStickXLatched && alx > SCREEN_STICK_ENGAGE && alx >= aly) {
                st->lStickXLatched = 1;
                out->paletteTabStep = in->lStickX > 0.0f ? 1 : -1;
            }
            if (aly <= SCREEN_STICK_DEADZONE) {
                st->lStickYDir = 0;
            }
            else if (aly > SCREEN_STICK_ENGAGE && aly > alx) {
                int dir = in->lStickY > 0.0f ? 1 : -1;
                if (st->lStickYDir != dir) {
                    st->lStickYDir = dir;
                    st->lStickYNextNs = in->nowNs + SCREEN_SEEK_REPEAT_NS;
                    out->palettePageStep = dir;
                }
                else if (in->nowNs >= st->lStickYNextNs) {
                    st->lStickYNextNs = in->nowNs + SCREEN_SEEK_REPEAT_NS;
                    out->palettePageStep = dir;
                }
            }
        }
        else {
            st->lStickXLatched = 0;
            st->lStickYDir = 0;
        }

        // Right stick X outside adjust (Rule 8: intent locked until return to deadzone;
        // Rule 11: right stick Y has no action outside adjust).
        // After adjust ends (save or B-undo), stay locked in NOOP until BOTH axes
        // return inside deadzone so a still-deflected stick never fires seek.
        float arx = fabsf(rx);
        float ary = fabsf(ry);
        if (st->stickPostAdjustLock) {
            if (rStickMax <= SCREEN_STICK_DEADZONE) {
                st->stickPostAdjustLock = 0;
                st->stickXIntent = SCREEN_STICK_INTENT_NONE;
                st->stickXDir = 0;
            }
        }
        else if (arx <= SCREEN_STICK_DEADZONE) {
            st->stickXIntent = SCREEN_STICK_INTENT_NONE;
            st->stickXDir = 0;
        }
        else if (st->stickXIntent == SCREEN_STICK_INTENT_NONE) {
            if (arx > SCREEN_STICK_ENGAGE && arx >= ary) {
                int dir = rx > 0.0f ? 1 : -1;
                st->stickXDir = dir;
                st->stickXStartNs = in->nowNs;
                st->stickXNextRepeatNs = in->nowNs + SCREEN_SEEK_REPEAT_NS;
                if (in->cardKind != SCREEN_CARD_NONE) {
                    st->stickXIntent = SCREEN_STICK_INTENT_NOOP;
                }
                else if (in->paletteOpen && in->target == SCREEN_TARGET_PALETTE_ROW) {
                    st->stickXIntent = SCREEN_STICK_INTENT_PALETTE_ROW;
                    st->stickXNextRepeatNs = in->nowNs + SCREEN_PALETTE_REPEAT_DELAY_NS;
                    out->paletteRowStep = dir;
                }
                else if (in->paletteOpen && in->target == SCREEN_TARGET_PALETTE_OTHER) {
                    st->stickXIntent = SCREEN_STICK_INTENT_NOOP;
                }
                else {
                    st->stickXIntent = SCREEN_STICK_INTENT_SEEK;
                    out->seekDeltaSec = dir * SCREEN_SEEK_STEP_SEC;
                }
            }
        }
        else if (st->stickXIntent == SCREEN_STICK_INTENT_PALETTE_ROW) {
            if (!in->paletteOpen || in->target != SCREEN_TARGET_PALETTE_ROW) {
                // Rule 8: sliding off row stops repeat without becoming seek
                st->stickXIntent = SCREEN_STICK_INTENT_NOOP;
            }
            else if (arx > SCREEN_STICK_ENGAGE && in->nowNs >= st->stickXNextRepeatNs) {
                int dir = rx > 0.0f ? 1 : -1;
                st->stickXNextRepeatNs = in->nowNs + SCREEN_PALETTE_REPEAT_INTERVAL_NS;
                out->paletteRowStep = dir;
            }
        }
        else if (st->stickXIntent == SCREEN_STICK_INTENT_SEEK) {
            if (arx > SCREEN_STICK_ENGAGE && in->nowNs >= st->stickXNextRepeatNs) {
                int dir = rx > 0.0f ? 1 : -1;
                int step = (in->nowNs - st->stickXStartNs) >= SCREEN_SEEK_FAST_HOLD_NS
                        ? SCREEN_SEEK_FAST_SEC : SCREEN_SEEK_STEP_SEC;
                st->stickXNextRepeatNs = in->nowNs + SCREEN_SEEK_REPEAT_NS;
                out->seekDeltaSec = dir * step;
            }
        }
    }

    // The grip held through a trigger adjust's release takes the screen as a drag again: the
    // glide lands where it is first, saved there, and the drag picks it up from that (a drag
    // over a glide would hold it where the glide began, and the save would say otherwise)
    int sphereDrag = (!st->adjustActive && st->gripState == SCREEN_GRIP_SPHERE
                      && !st->gripPrePushed && !adjustDeferred) ? 1 : 0;
    if (st->adjustGliding && (sphereDrag || out->paletteRowStep != 0 || out->paletteRowReset)) {
        // ... and so does a palette row the stick steps or resets meanwhile, so the step edits
        // the screen where it is now
        commitGlide(st, out);
    }

    // Populate outputs
    out->adjustActive = st->adjustActive;
    out->adjustGliding = st->adjustGliding;
    out->adjustAxis = st->adjustAxis;
    out->sphereDragActive = sphereDrag;
    // The bar stays away until the screen it sits on has come to rest
    out->hideControlBar = (st->adjustActive || st->adjustGliding) ? 1 : 0;
    out->paletteDimmed = (st->adjustActive && in->paletteOpen) ? 1 : 0;
    out->fovDeg = st->adjustFovDeg;
    out->distM = st->adjustDistM;
    out->nominalWidthM = st->adjustNominalW;
    out->diagonalInches = screenDiagonalInches(out->fovDeg, out->distM);
    out->sizePresetIdx = screenSizePresetIndex(out->fovDeg);

    // G1: Stick badge arms under the exact same controller condition that arms screen adjust.
    int trigArmed = in->triggerAdjustEnabled
            && (st->trigState == SCREEN_HOLD_ON_SCREEN || st->trigState == SCREEN_HOLD_HINTED)
            && !st->trigHandMode && !st->trigPrePushed;
    int gripArmed = (st->gripState == SCREEN_GRIP_SPHERE) && !st->gripPrePushed;
    int adjByCtrl = st->adjustActive && !st->adjustByHand;
    int badgeArmed = (!in->inRoom && !in->isHandTracking
                      && (adjByCtrl || (!in->externalGrabActive && (trigArmed || gripArmed))))
            ? 1 : 0;
    float badgeFov = st->adjustActive ? st->adjustFovDeg
            : (in->curFovDeg > 0.0f ? screenClampDistFov(in->curFovDeg) : SCREEN_FOV_DEFAULT_DEG);
    float badgeDist = st->adjustActive ? st->adjustDistM
            : (in->curDistM > 0.0f ? screenClampDist(in->curDistM) : SCREEN_DIST_DEFAULT_M);
    out->stickBadgeArmed = badgeArmed;
    out->stickBadgeStickX = badgeArmed ? rx : 0.0f;
    out->stickBadgeStickY = badgeArmed ? ry : 0.0f;
    out->stickBadgeLimits = badgeArmed
            ? screenComputeStickBadgeLimits(badgeFov, badgeDist,
                                            st->adjustActive ? st->distAtLimitNow : 0,
                                            st->adjustActive ? st->sizeAtLimitNow : 0)
            : 0;

    // Save previous edges
    st->prevTrigger = in->triggerDown ? 1 : 0;
    st->prevGrip = in->gripDown ? 1 : 0;
    st->prevA = in->btnA ? 1 : 0;
    st->prevB = in->btnB ? 1 : 0;
    st->prevY = in->btnY ? 1 : 0;
    st->prevMenu = in->btnMenu ? 1 : 0;
    st->prevRStickClick = in->rStickClick ? 1 : 0;
}

XrPosef screenGiantPose(XrPosef current, Vec3 head, Vec3 faceRef, float distM, float elevDeg,
                        int faceActive) {
    Vec3 sp = { current.position.x, current.position.y, current.position.z };
    float dx = sp.x - head.x;
    float dz = sp.z - head.z;
    float fallbackYaw = screenPoseYaw(current.orientation);
    float hLen = sqrtf(dx * dx + dz * dz);
    if (hLen > 1e-3f) {
        dx /= hLen;
        dz /= hLen;
    }
    else {
        // Straight above or below the head: out along the way the screen faces (its back,
        // +Z, points at the viewer)
        dx = -sinf(fallbackYaw);
        dz = -cosf(fallbackYaw);
    }
    float d = screenClampDist(distM);
    float e = elevDeg * (float)M_PI / 180.0f;
    XrPosef out = current;
    out.position.x = head.x + dx * cosf(e) * d;
    out.position.y = head.y + sinf(e) * d;
    out.position.z = head.z + dz * cosf(e) * d;
    Vec3 np = { out.position.x, out.position.y, out.position.z };
    float roll = screenPoseRoll(current.orientation);
    if (faceActive) {
        float tiltOffset = screenPosePitch(current.orientation)
                - screenAutoFacingPitch(sp, faceRef);
        out.orientation = screenComputeFacingOrientation(np, head, tiltOffset, roll, fallbackYaw);
    }
    else {
        float yaw = screenAutoFacingYaw(np, head, fallbackYaw);
        out.orientation = orientFromYawPitchRoll(
                yaw, clampf(screenPosePitch(current.orientation), -1.52f, 1.52f), roll);
    }
    return out;
}

int screenPoseNear(XrPosef a, XrPosef b) {
    return fabsf(a.position.x - b.position.x) < 1e-3f
            && fabsf(a.position.y - b.position.y) < 1e-3f
            && fabsf(a.position.z - b.position.z) < 1e-3f
            && fabsf(a.orientation.x - b.orientation.x) < 1e-4f
            && fabsf(a.orientation.y - b.orientation.y) < 1e-4f
            && fabsf(a.orientation.z - b.orientation.z) < 1e-4f
            && fabsf(a.orientation.w - b.orientation.w) < 1e-4f;
}

XrPosef screenGiantToggle(ScreenGiantSnap* snap, int on, XrPosef current, Vec3* faceRef,
                          Vec3 head, float distM, int faceActive) {
    float dist = screenClampDist(distM);
    XrPosef pose;
    if (on) {
        // A repeat while it is still where the last one put it keeps the first snapshot
        if (!(snap->valid && screenPoseNear(snap->appliedPose, current))) {
            snap->valid = 1;
            snap->pose = current;
            snap->faceRef = *faceRef;
        }
        pose = screenGiantPose(current, head, *faceRef, dist, SCREEN_GIANT_ELEV_DEG, faceActive);
        if (faceActive) {
            *faceRef = head;
        }
        snap->appliedPose = pose;
        return pose;
    }
    if (snap->valid && screenPoseNear(snap->appliedPose, current)) {
        pose = snap->pose;
        *faceRef = snap->faceRef;
    }
    else {
        pose = screenGiantPose(current, head, *faceRef, dist, 0.0f, faceActive);
        if (faceActive) {
            *faceRef = head;
        }
    }
    snap->valid = 0;
    return pose;
}

int screenLocalCmdGiantFirst(uint32_t dimsSeq, uint32_t giantSeq) {
    return (int32_t)(giantSeq - dimsSeq) < 0 ? 1 : 0;
}
