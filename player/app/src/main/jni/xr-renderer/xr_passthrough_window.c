// World-locked passthrough window geometry, feathering, placement, and recentre.

#include "xr_passthrough_window.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static float clampf(float v, float lo, float hi) {
    if (!isfinite(v)) {
        return lo;
    }
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

float ptWinWrapPi(float a) {
    if (!isfinite(a)) {
        return 0.0f;
    }
    const float twoPi = 2.0f * (float)M_PI;
    a = fmodf(a + (float)M_PI, twoPi);
    if (a < 0.0f) {
        a += twoPi;
    }
    a -= (float)M_PI;
    if (a <= -(float)M_PI) {
        a += twoPi;
    }
    return a;
}

float ptWinClampHeight(float h) {
    if (!isfinite(h)) {
        return PT_WIN_BOX_HEIGHT_M;
    }
    return clampf(h, PT_WIN_BOX_HEIGHT_MIN_M, PT_WIN_BOX_HEIGHT_MAX_M);
}

void ptWinInitDefault(PtWinRect* r) {
    if (r == NULL) {
        return;
    }
    memset(r, 0, sizeof(*r));
    r->enabled = 0;
    r->hasRegion = 0;
    r->frameKind = PT_WIN_FRAME_LOCAL;
    r->center.x = 0.0f;
    r->center.y = -PT_WIN_DEFAULT_DOWN_M;
    r->center.z = -PT_WIN_DEFAULT_FWD_M;
    r->width = PT_WIN_DEFAULT_WIDTH_M;
    r->depth = PT_WIN_DEFAULT_DEPTH_M;
    r->boxHeight = PT_WIN_BOX_HEIGHT_M;
    r->yaw = 0.0f;
    r->cornerRadius = PT_WIN_CORNER_RADIUS_M;
    r->feather = PT_WIN_FEATHER_M;
}

void ptWinClampRect(PtWinRect* r) {
    if (r == NULL) {
        return;
    }
    if (!isfinite(r->center.x)) r->center.x = 0.0f;
    if (!isfinite(r->center.y)) r->center.y = -PT_WIN_DEFAULT_DOWN_M;
    if (!isfinite(r->center.z)) r->center.z = -PT_WIN_DEFAULT_FWD_M;
    r->center.x = clampf(r->center.x, -20.0f, 20.0f);
    r->center.y = clampf(r->center.y, -5.0f, 5.0f);
    r->center.z = clampf(r->center.z, -20.0f, 20.0f);
    r->width = clampf(r->width, PT_WIN_MIN_WIDTH_M, PT_WIN_MAX_WIDTH_M);
    r->depth = clampf(r->depth, PT_WIN_MIN_DEPTH_M, PT_WIN_MAX_DEPTH_M);
    r->boxHeight = ptWinClampHeight(r->boxHeight);
    r->yaw = ptWinWrapPi(r->yaw);
    float minDim = r->width < r->depth ? r->width : r->depth;
    float maxRadius = 0.45f * minDim;
    float cr = isfinite(r->cornerRadius) ? r->cornerRadius : PT_WIN_CORNER_RADIUS_M;
    r->cornerRadius = clampf(cr, 0.0f, maxRadius);
    float f = isfinite(r->feather) ? r->feather : PT_WIN_FEATHER_M;
    r->feather = clampf(f, 0.001f, 0.10f);
}

float ptWinDeskYFromPlacementPose(XrPosef aimPose, int gripValid, XrPosef gripPose,
                                  int isController, int leftHand,
                                  const ControllerMeshBounds* bounds) {
    if (!isController) {
        return aimPose.position.y;
    }
    if (gripValid) {
        float drop = controllerBottomOffset(bounds, gripPose.orientation, leftHand);
        return gripPose.position.y - drop;
    }
    float drop = controllerBottomOffset(bounds, aimPose.orientation, leftHand);
    return aimPose.position.y - drop;
}

int ptWinMigrateLegacyPrefs(PtWinRect* r, int* prefsVersion) {
    if (r == NULL || prefsVersion == NULL) {
        return 0;
    }
    if (*prefsVersion >= PT_WIN_PREFS_VERSION) {
        return 0;
    }
    if (!r->hasRegion) {
        *prefsVersion = PT_WIN_PREFS_VERSION;
        return 0;
    }
    r->center.y -= PT_WIN_LEGACY_OFFSET_M;
    ptWinClampRect(r);
    *prefsVersion = PT_WIN_PREFS_VERSION;
    return 1;
}

float ptWinHeadYaw(XrQuaternionf headOri) {
    XrQuaternionf q = quatNorm(headOri);
    Vec3 fwd = quatRotate(q, (Vec3){ 0.0f, 0.0f, -1.0f });
    float horizLen = hypotf(fwd.x, fwd.z);
    if (horizLen < 1e-3f) {
        // Looking straight down or up: fall back to the horizontal right axis
        // so yaw stays continuous rather than snapping to 0.
        Vec3 right = quatRotate(q, (Vec3){ 1.0f, 0.0f, 0.0f });
        float rLen = hypotf(right.x, right.z);
        if (rLen < 1e-3f) {
            return 0.0f;
        }
        // right = (cos(yaw), 0, -sin(yaw))
        return ptWinWrapPi(atan2f(-right.z, right.x));
    }
    // forward = (-sin(yaw), 0, -cos(yaw))
    return ptWinWrapPi(atan2f(-fwd.x, -fwd.z));
}

void ptWinDefaultFromHead(XrPosef headPose, PtWinRect* out) {
    if (out == NULL) {
        return;
    }
    float yaw = ptWinHeadYaw(headPose.orientation);
    float fwdX = -sinf(yaw);
    float fwdZ = -cosf(yaw);
    out->hasRegion = 1;
    out->center.x = headPose.position.x + fwdX * PT_WIN_DEFAULT_FWD_M;
    out->center.y = headPose.position.y - PT_WIN_DEFAULT_DOWN_M;
    out->center.z = headPose.position.z + fwdZ * PT_WIN_DEFAULT_FWD_M;
    out->width = PT_WIN_DEFAULT_WIDTH_M;
    out->depth = PT_WIN_DEFAULT_DEPTH_M;
    out->boxHeight = PT_WIN_BOX_HEIGHT_M;
    out->yaw = yaw;
    out->cornerRadius = PT_WIN_CORNER_RADIUS_M;
    out->feather = PT_WIN_FEATHER_M;
    ptWinClampRect(out);
}

void ptWinWorldToLocalXZ(const PtWinRect* r, Vec3 worldPt, float* outLx, float* outLz) {
    float dx = worldPt.x - r->center.x;
    float dz = worldPt.z - r->center.z;
    float c = cosf(r->yaw);
    float s = sinf(r->yaw);
    // right = (c, 0, -s), back = (s, 0, c)
    if (outLx != NULL) {
        *outLx = dx * c - dz * s;
    }
    if (outLz != NULL) {
        *outLz = dx * s + dz * c;
    }
}

Vec3 ptWinLocalXZToWorld(const PtWinRect* r, float lx, float lz) {
    float c = cosf(r->yaw);
    float s = sinf(r->yaw);
    Vec3 p;
    p.x = r->center.x + lx * c + lz * s;
    p.y = r->center.y;
    p.z = r->center.z - lx * s + lz * c;
    return p;
}

static void cornerSigns(int idx, float* outSx, float* outSz) {
    static const float sx[PT_WIN_CORNER_COUNT] = { -1.0f,  1.0f,  1.0f, -1.0f };
    static const float sz[PT_WIN_CORNER_COUNT] = { -1.0f, -1.0f,  1.0f,  1.0f };
    int c = ((idx % PT_WIN_CORNER_COUNT) + PT_WIN_CORNER_COUNT) % PT_WIN_CORNER_COUNT;
    *outSx = sx[c];
    *outSz = sz[c];
}

Vec3 ptWinCornerWorld(const PtWinRect* r, int cornerIndex) {
    float sx, sz;
    cornerSigns(cornerIndex, &sx, &sz);
    return ptWinLocalXZToWorld(r, sx * r->width * 0.5f, sz * r->depth * 0.5f);
}

float ptWinRoundedRectSdf(float lx, float lz, float halfW, float halfD, float radius) {
    float hw = halfW > 0.0f ? halfW : 0.0f;
    float hd = halfD > 0.0f ? halfD : 0.0f;
    float minHalf = hw < hd ? hw : hd;
    float rad = clampf(radius, 0.0f, minHalf);
    float qx = fabsf(lx) - (hw - rad);
    float qz = fabsf(lz) - (hd - rad);
    float ox = qx > 0.0f ? qx : 0.0f;
    float oz = qz > 0.0f ? qz : 0.0f;
    float outsideDist = sqrtf(ox * ox + oz * oz);
    float insideDist = fminf(fmaxf(qx, qz), 0.0f);
    return outsideDist + insideDist - rad;
}

float ptWinPointSdf(const PtWinRect* r, Vec3 worldPt) {
    if (r == NULL) {
        return 1e6f;
    }
    float lx = 0.0f, lz = 0.0f;
    ptWinWorldToLocalXZ(r, worldPt, &lx, &lz);
    return ptWinRoundedRectSdf(lx, lz, r->width * 0.5f, r->depth * 0.5f, r->cornerRadius);
}

int ptWinPointInside(const PtWinRect* r, Vec3 worldPt) {
    if (r == NULL || !r->hasRegion) {
        return 0;
    }
    return ptWinPointSdf(r, worldPt) <= 0.0f ? 1 : 0;
}

void ptWinBoxLocalCenterAndHalfExtents(const PtWinRect* r, Vec3* outMidCenter, Vec3* outHalfExt) {
    float h = r != NULL ? ptWinClampHeight(r->boxHeight) : PT_WIN_BOX_HEIGHT_M;
    float halfW = r != NULL ? r->width * 0.5f : PT_WIN_DEFAULT_WIDTH_M * 0.5f;
    float halfD = r != NULL ? r->depth * 0.5f : PT_WIN_DEFAULT_DEPTH_M * 0.5f;
    float halfH = 0.5f * (h + PT_WIN_BOX_BOTTOM_EXTEND_M);
    float yMid = (r != NULL ? r->center.y : -PT_WIN_DEFAULT_DOWN_M)
            + 0.5f * (h - PT_WIN_BOX_BOTTOM_EXTEND_M);
    if (outMidCenter != NULL) {
        outMidCenter->x = r != NULL ? r->center.x : 0.0f;
        outMidCenter->y = yMid;
        outMidCenter->z = r != NULL ? r->center.z : -PT_WIN_DEFAULT_FWD_M;
    }
    if (outHalfExt != NULL) {
        outHalfExt->x = halfW;
        outHalfExt->y = halfH;
        outHalfExt->z = halfD;
    }
}

Vec3 ptWinWorldToBoxLocal(const PtWinRect* r, Vec3 worldPt) {
    Vec3 midCenter, halfExt;
    ptWinBoxLocalCenterAndHalfExtents(r, &midCenter, &halfExt);
    float dx = worldPt.x - midCenter.x;
    float dy = worldPt.y - midCenter.y;
    float dz = worldPt.z - midCenter.z;
    float c = cosf(r->yaw);
    float s = sinf(r->yaw);
    Vec3 local = {
        dx * c - dz * s,
        dy,
        dx * s + dz * c
    };
    return local;
}

Vec3 ptWinWorldDirToBoxLocal(const PtWinRect* r, Vec3 worldDir) {
    float c = cosf(r->yaw);
    float s = sinf(r->yaw);
    Vec3 local = {
        worldDir.x * c - worldDir.z * s,
        worldDir.y,
        worldDir.x * s + worldDir.z * c
    };
    return local;
}

static float boxLocalSdf(Vec3 p, Vec3 halfExt, float rad) {
    float dXZ = ptWinRoundedRectSdf(p.x, p.z, halfExt.x, halfExt.z, rad);
    float dY = fabsf(p.y) - halfExt.y;
    float ox = dXZ > 0.0f ? dXZ : 0.0f;
    float oy = dY > 0.0f ? dY : 0.0f;
    float outside = sqrtf(ox * ox + oy * oy);
    float inside = fminf(fmaxf(dXZ, dY), 0.0f);
    return outside + inside;
}

float ptWinBoxPointSdf(const PtWinRect* r, Vec3 worldPt) {
    if (r == NULL) {
        return 1e6f;
    }
    Vec3 midCenter, halfExt;
    ptWinBoxLocalCenterAndHalfExtents(r, &midCenter, &halfExt);
    Vec3 lp = ptWinWorldToBoxLocal(r, worldPt);
    return boxLocalSdf(lp, halfExt, r->cornerRadius);
}

int ptWinBoxPointInside(const PtWinRect* r, Vec3 worldPt) {
    if (r == NULL || !r->hasRegion) {
        return 0;
    }
    return ptWinBoxPointSdf(r, worldPt) <= 0.0f ? 1 : 0;
}

static void boxSlabHit(Vec3 ro, Vec3 invD, Vec3 halfExt, float* outT0, float* outT1) {
    float tAx = (-halfExt.x - ro.x) * invD.x;
    float tBx = ( halfExt.x - ro.x) * invD.x;
    float tAy = (-halfExt.y - ro.y) * invD.y;
    float tBy = ( halfExt.y - ro.y) * invD.y;
    float tAz = (-halfExt.z - ro.z) * invD.z;
    float tBz = ( halfExt.z - ro.z) * invD.z;

    float tMinX = fminf(tAx, tBx), tMaxX = fmaxf(tAx, tBx);
    float tMinY = fminf(tAy, tBy), tMaxY = fmaxf(tAy, tBy);
    float tMinZ = fminf(tAz, tBz), tMaxZ = fmaxf(tAz, tBz);

    float tNear = fmaxf(fmaxf(tMinX, tMinY), tMinZ);
    float tFar = fminf(fminf(tMaxX, tMaxY), tMaxZ);
    *outT0 = tNear > 0.0f ? tNear : 0.0f;
    *outT1 = tFar;
}

static float safeInvComp(float d) {
    if (fabsf(d) > 1e-6f) {
        return 1.0f / d;
    }
    return d >= 0.0f ? 1e6f : -1e6f;
}

float ptWinRayBoxDist(const PtWinRect* r, Vec3 rayOriginWorld, Vec3 rayDirWorld) {
    if (r == NULL || !r->hasRegion) {
        return 1e6f;
    }
    Vec3 midCenter, he;
    ptWinBoxLocalCenterAndHalfExtents(r, &midCenter, &he);
    Vec3 ro = ptWinWorldToBoxLocal(r, rayOriginWorld);
    Vec3 rd = vecNorm(ptWinWorldDirToBoxLocal(r, rayDirWorld));
    if (rd.x * rd.x + rd.y * rd.y + rd.z * rd.z < 1e-8f) {
        float d0 = boxLocalSdf(ro, he, r->cornerRadius);
        return d0 > 0.0f ? d0 : 0.0f;
    }

    float rad = r->cornerRadius;
    float feather = r->feather > 1e-5f ? r->feather : PT_WIN_FEATHER_M;
    Vec3 invD = { safeInvComp(rd.x), safeInvComp(rd.y), safeInvComp(rd.z) };

    Vec3 outerHe = { he.x + feather, he.y + feather, he.z + feather };
    float outerT0 = 0.0f, outerT1 = -1.0f;
    boxSlabHit(ro, invD, outerHe, &outerT0, &outerT1);
    if (outerT1 < outerT0) {
        return feather + 1.0f;
    }

    // Fast interior path: midpoint of inner AABB chord handles ~98% of hits in 1 eval.
    float innerT0 = 0.0f, innerT1 = -1.0f;
    boxSlabHit(ro, invD, he, &innerT0, &innerT1);
    if (innerT1 >= innerT0) {
        float tMid = 0.5f * (innerT0 + innerT1);
        Vec3 pMid = { ro.x + rd.x * tMid, ro.y + rd.y * tMid, ro.z + rd.z * tMid };
        if (boxLocalSdf(pMid, he, rad) <= 0.0f) {
            return 0.0f;
        }
    }

    // 12-step golden-section search for convex unimodal SDF along [outerT0, outerT1].
    float lo = outerT0;
    float hi = outerT1;
    const float phi = 0.61803398875f;
    float cT = hi - phi * (hi - lo);
    float dT = lo + phi * (hi - lo);
    float fc = boxLocalSdf((Vec3){ ro.x + rd.x * cT, ro.y + rd.y * cT, ro.z + rd.z * cT }, he, rad);
    float fd = boxLocalSdf((Vec3){ ro.x + rd.x * dT, ro.y + rd.y * dT, ro.z + rd.z * dT }, he, rad);
    for (int i = 0; i < 12; i++) {
        if (fc < fd) {
            hi = dT;
            dT = cT;
            fd = fc;
            cT = hi - phi * (hi - lo);
            fc = boxLocalSdf((Vec3){ ro.x + rd.x * cT, ro.y + rd.y * cT, ro.z + rd.z * cT }, he, rad);
        } else {
            lo = cT;
            cT = dT;
            fc = fd;
            dT = lo + phi * (hi - lo);
            fd = boxLocalSdf((Vec3){ ro.x + rd.x * dT, ro.y + rd.y * dT, ro.z + rd.z * dT }, he, rad);
        }
    }
    float mT = 0.5f * (lo + hi);
    float f0 = boxLocalSdf((Vec3){ ro.x + rd.x * outerT0, ro.y + rd.y * outerT0, ro.z + rd.z * outerT0 }, he, rad);
    float f1 = boxLocalSdf((Vec3){ ro.x + rd.x * outerT1, ro.y + rd.y * outerT1, ro.z + rd.z * outerT1 }, he, rad);
    float fm = boxLocalSdf((Vec3){ ro.x + rd.x * mT, ro.y + rd.y * mT, ro.z + rd.z * mT }, he, rad);
    float dMin = fminf(fminf(f0, f1), fminf(fc, fminf(fd, fm)));
    return dMin > 0.0f ? dMin : 0.0f;
}

float ptWinRayBoxKeepAlpha(const PtWinRect* r, Vec3 rayOriginWorld, Vec3 rayDirWorld,
                           float headFade) {
    float headKeep = clampf(1.0f - headFade, 0.0f, 1.0f);
    if (headKeep <= 0.0f) {
        return 0.0f;
    }
    if (r == NULL || !r->hasRegion) {
        return headKeep;
    }
    // When the ray origin (eye) is inside the box, every ray starts inside the
    // volume; leave boxKeep = 1.0 so (1 - headFade) alone drives the smooth
    // fade instead of popping to 0 immediately on entry.
    if (ptWinBoxPointSdf(r, rayOriginWorld) <= 0.0f) {
        return headKeep;
    }
    float dist = ptWinRayBoxDist(r, rayOriginWorld, rayDirWorld);
    float boxKeep = ptWinFeatherKeepAlpha(dist, r->feather);
    return boxKeep * headKeep;
}

static float ptWinHeadPoseMinEyeSdf(const PtWinRect* r, XrPosef headPose, float halfIpdM) {
    Vec3 center = { headPose.position.x, headPose.position.y, headPose.position.z };
    if (!isfinite(halfIpdM) || halfIpdM <= 1e-4f) {
        return ptWinBoxPointSdf(r, center);
    }
    Vec3 right = quatRotate(quatNorm(headPose.orientation), (Vec3){ 1.0f, 0.0f, 0.0f });
    Vec3 eyeL = {
        center.x - right.x * halfIpdM,
        center.y - right.y * halfIpdM,
        center.z - right.z * halfIpdM
    };
    Vec3 eyeR = {
        center.x + right.x * halfIpdM,
        center.y + right.y * halfIpdM,
        center.z + right.z * halfIpdM
    };
    return fminf(ptWinBoxPointSdf(r, eyeL), ptWinBoxPointSdf(r, eyeR));
}

int ptWinHeadInBox(const PtWinRect* r, Vec3 eyePos, int wasInside, float exitHystM) {
    if (r == NULL || !r->enabled || !r->hasRegion) {
        return 0;
    }
    float sdf = ptWinBoxPointSdf(r, eyePos);
    if (wasInside && isfinite(exitHystM) && exitHystM > 0.0f) {
        return sdf < exitHystM ? 1 : 0;
    }
    return sdf <= 0.0f ? 1 : 0;
}

int ptWinHeadPoseInBox(const PtWinRect* r, XrPosef headPose, float halfIpdM,
                       int wasInside, float exitHystM) {
    if (r == NULL || !r->enabled || !r->hasRegion) {
        return 0;
    }
    float minSdf = ptWinHeadPoseMinEyeSdf(r, headPose, halfIpdM);
    if (wasInside && isfinite(exitHystM) && exitHystM > 0.0f) {
        return minSdf < exitHystM ? 1 : 0;
    }
    return minSdf <= 0.0f ? 1 : 0;
}

float ptWinStepFade(float* progress, int targetOn, float dtS, float durationS) {
    if (progress == NULL) {
        return targetOn ? 1.0f : 0.0f;
    }
    float p = clampf(*progress, 0.0f, 1.0f);
    if (durationS <= 1e-5f) {
        p = targetOn ? 1.0f : 0.0f;
    } else if (isfinite(dtS) && dtS > 0.0f) {
        float dtClamped = dtS > 0.1f ? 0.1f : dtS;
        float step = dtClamped / durationS;
        if (targetOn) {
            p += step;
            if (p > 1.0f) p = 1.0f;
        } else {
            p -= step;
            if (p < 0.0f) p = 0.0f;
        }
    }
    *progress = p;
    return p * p * (3.0f - 2.0f * p);
}

float ptWinStepHeadFade(int* wasInside, float* progress, int hardReset,
                        int cutoutOn, int headPoseValid,
                        const PtWinRect* r, XrPosef headPose,
                        float halfIpdM, float dtS) {
    if (hardReset) {
        if (wasInside != NULL) {
            *wasInside = 0;
        }
        if (progress != NULL) {
            *progress = 0.0f;
        }
        return 0.0f;
    }
    int prevInside = wasInside != NULL ? *wasInside : 0;
    int targetInside = 0;
    if (cutoutOn && r != NULL && r->hasRegion) {
        if (headPoseValid) {
            targetInside = ptWinHeadPoseInBox(r, headPose, halfIpdM,
                                              prevInside, PT_WIN_HEAD_EXIT_HYST_M);
        } else {
            targetInside = prevInside;
        }
    }
    if (wasInside != NULL) {
        *wasInside = targetInside;
    }
    return ptWinStepFade(progress, targetInside, dtS, PT_WIN_HEAD_FADE_S);
}

int ptWinModelShouldFade(const PtWinRect* r, int editActive, Vec3 modelPos) {
    if (r == NULL || !r->enabled || !r->hasRegion || editActive) {
        return 0;
    }
    return ptWinBoxPointInside(r, modelPos);
}

float ptWinFeatherKeepAlpha(float sdf, float featherM) {
    if (featherM <= 1e-6f) {
        return sdf <= 0.0f ? 0.0f : 1.0f;
    }
    float t = sdf / featherM;
    if (t <= 0.0f) {
        return 0.0f;
    }
    if (t >= 1.0f) {
        return 1.0f;
    }
    return t * t * (3.0f - 2.0f * t);
}

float ptWinFeatherSrgbColorFactor(float keepAlpha) {
    float k = clampf(keepAlpha, 0.0f, 1.0f);
    if (k <= 0.0f) {
        return 0.0f;
    }
    if (k >= 1.0f) {
        return 1.0f;
    }
    return powf(k, 1.0f / 2.2f);
}

int ptWinShouldRequestAlphaBlend(int alphaBlendSupported,
                                 int focusedFrames,
                                 int splashUp,
                                 int envPassthrough,
                                 int ptWinWantsAlpha,
                                 int cutoutLayerSubmitted) {
    if (!alphaBlendSupported || focusedFrames <= 0 || splashUp) {
        return 0;
    }
    if (envPassthrough) {
        return 1;
    }
    if (ptWinWantsAlpha && cutoutLayerSubmitted) {
        return 1;
    }
    return 0;
}

void ptWinStageToLocal(const PtWinRect* stageRect, XrPosef stageInLocal, PtWinRect* outLocal) {
    if (stageRect == NULL || outLocal == NULL) {
        return;
    }
    PtWinRect res = *stageRect;
    res.frameKind = PT_WIN_FRAME_LOCAL;
    if (res.hasRegion) {
        XrQuaternionf q = quatNorm(stageInLocal.orientation);
        Vec3 rotCenter = quatRotate(q, res.center);
        res.center.x = rotCenter.x + stageInLocal.position.x;
        res.center.y = rotCenter.y + stageInLocal.position.y;
        res.center.z = rotCenter.z + stageInLocal.position.z;
        Vec3 fwdStage = { -sinf(res.yaw), 0.0f, -cosf(res.yaw) };
        Vec3 fwdLocal = quatRotate(q, fwdStage);
        if (hypotf(fwdLocal.x, fwdLocal.z) >= 1e-4f) {
            res.yaw = ptWinWrapPi(atan2f(-fwdLocal.x, -fwdLocal.z));
        } else {
            res.yaw = ptWinWrapPi(res.yaw);
        }
        ptWinClampRect(&res);
    }
    *outLocal = res;
}

void ptWinLocalToStage(const PtWinRect* localRect, XrPosef stageInLocal, PtWinRect* outStage) {
    if (localRect == NULL || outStage == NULL) {
        return;
    }
    PtWinRect res = *localRect;
    res.frameKind = PT_WIN_FRAME_STAGE;
    if (res.hasRegion) {
        res.center = ptWinReanchorPoint(res.center, stageInLocal);
        res.yaw = ptWinReanchorYaw(res.yaw, stageInLocal.orientation);
        ptWinClampRect(&res);
    }
    *outStage = res;
}

int ptWinSyncCanonicalAfterLocalChange(PtWinRect* canonical,
                                       const PtWinRect* liveLocal,
                                       int stageValid,
                                       XrPosef stageInLocal,
                                       int* outShouldPersist) {
    if (outShouldPersist != NULL) {
        *outShouldPersist = 0;
    }
    if (canonical == NULL || liveLocal == NULL) {
        return 0;
    }
    // L1: When a saved STAGE region exists but STAGE is unavailable in this
    // session, never overwrite or lose canonical STAGE. Keep working in a
    // session-only temporary LOCAL rect without persisting over saved STAGE.
    if (!stageValid && canonical->hasRegion && canonical->frameKind == PT_WIN_FRAME_STAGE) {
        if (outShouldPersist != NULL) {
            *outShouldPersist = 0;
        }
        return liveLocal->hasRegion ? 1 : 0;
    }
    if (stageValid && liveLocal->hasRegion) {
        ptWinLocalToStage(liveLocal, stageInLocal, canonical);
    } else {
        *canonical = *liveLocal;
        canonical->frameKind = PT_WIN_FRAME_LOCAL;
    }
    if (outShouldPersist != NULL) {
        *outShouldPersist = 1;
    }
    return 0;
}

int ptWinRoomNeedsParallaxRefresh(int roomRenderedThisFrame,
                                  int hasLastHead, XrPosef lastHead,
                                  int curHeadValid, XrPosef curHead,
                                  int64_t lastRenderNs, int64_t nowNs) {
    if (roomRenderedThisFrame || !curHeadValid) {
        return 0;
    }
    if (lastRenderNs > 0 && nowNs >= lastRenderNs
            && (nowNs - lastRenderNs) < PT_WIN_ROOM_PARALLAX_MIN_INTERVAL_NS) {
        return 0;
    }
    if (!hasLastHead) {
        return 1;
    }
    float dx = curHead.position.x - lastHead.position.x;
    float dy = curHead.position.y - lastHead.position.y;
    float dz = curHead.position.z - lastHead.position.z;
    float dist = sqrtf(dx * dx + dy * dy + dz * dz);
    if (isfinite(dist) && dist > PT_WIN_ROOM_PARALLAX_POS_M) {
        return 1;
    }
    XrQuaternionf qLast = quatNorm(lastHead.orientation);
    XrQuaternionf qCur = quatNorm(curHead.orientation);
    float dot = fabsf(qLast.x * qCur.x + qLast.y * qCur.y
                      + qLast.z * qCur.z + qLast.w * qCur.w);
    if (dot > 1.0f) {
        dot = 1.0f;
    }
    float angle = 2.0f * acosf(dot);
    if (isfinite(angle) && angle > PT_WIN_ROOM_PARALLAX_ANGLE_RAD) {
        return 1;
    }
    return 0;
}

int ptWinRectPoseDiffers(const PtWinRect* a, const PtWinRect* b, float posEpsM, float yawEpsRad) {
    if (a == NULL || b == NULL) {
        return a != b ? 1 : 0;
    }
    if (a->hasRegion != b->hasRegion || a->enabled != b->enabled) {
        return 1;
    }
    if (!a->hasRegion) {
        return 0;
    }
    if (fabsf(a->center.x - b->center.x) > posEpsM
            || fabsf(a->center.y - b->center.y) > posEpsM
            || fabsf(a->center.z - b->center.z) > posEpsM
            || fabsf(a->width - b->width) > posEpsM
            || fabsf(a->depth - b->depth) > posEpsM
            || fabsf(a->boxHeight - b->boxHeight) > posEpsM
            || fabsf(ptWinWrapPi(a->yaw - b->yaw)) > yawEpsRad) {
        return 1;
    }
    return 0;
}

int ptWinPoseIsNearIdentity(XrPosef pose, float posEpsM, float angleEpsRad) {
    float d = sqrtf(pose.position.x * pose.position.x
                    + pose.position.y * pose.position.y
                    + pose.position.z * pose.position.z);
    XrQuaternionf q = quatNorm(pose.orientation);
    float w = fabsf(q.w);
    if (w > 1.0f) {
        w = 1.0f;
    }
    float angle = 2.0f * acosf(w);
    return (isfinite(d) && isfinite(angle) && d <= posEpsM && angle <= angleEpsRad) ? 1 : 0;
}

void ptWinSwallowReset(PtWinSwallowState* sw) {
    if (sw == NULL) {
        return;
    }
    memset(sw, 0, sizeof(*sw));
}

void ptWinSwallowLatch(PtWinSwallowState* sw, int rawTrigger, int rawGrip, int rawB, int rawY) {
    if (sw == NULL) {
        return;
    }
    if (rawTrigger) sw->swallowTrigger = 1;
    if (rawGrip) sw->swallowGrip = 1;
    if (rawB) sw->swallowB = 1;
    if (rawY) sw->swallowY = 1;
}

int ptWinSwallowStep(PtWinSwallowState* sw,
                     int rawTrigger, int rawGrip, int rawB, int rawY,
                     int* outTrigger, int* outGrip, int* outB, int* outY) {
    int t = rawTrigger ? 1 : 0;
    int g = rawGrip ? 1 : 0;
    int b = rawB ? 1 : 0;
    int y = rawY ? 1 : 0;
    int active = 0;
    if (sw != NULL) {
        if (sw->swallowTrigger) {
            if (!t) {
                sw->swallowTrigger = 0;
            } else {
                active = 1;
            }
            t = 0;
        }
        if (sw->swallowGrip) {
            if (!g) {
                sw->swallowGrip = 0;
            } else {
                active = 1;
            }
            g = 0;
        }
        if (sw->swallowB) {
            if (!b) {
                sw->swallowB = 0;
            } else {
                active = 1;
            }
            b = 0;
        }
        if (sw->swallowY) {
            if (!y) {
                sw->swallowY = 0;
            } else {
                active = 1;
            }
            y = 0;
        }
    }
    if (outTrigger != NULL) *outTrigger = t;
    if (outGrip != NULL) *outGrip = g;
    if (outB != NULL) *outB = b;
    if (outY != NULL) *outY = y;
    return active;
}

int ptWinRayIntersectPlane(XrPosef rayPose, float planeY, Vec3* outHit, float* outT) {
    Vec3 dir = vecNorm(quatRotate(quatNorm(rayPose.orientation), (Vec3){ 0.0f, 0.0f, -1.0f }));
    if (fabsf(dir.y) < 1e-4f) {
        return 0;
    }
    float t = (planeY - rayPose.position.y) / dir.y;
    if (!isfinite(t) || t < 0.0f || t > PT_WIN_MAX_RAY_DIST_M) {
        return 0;
    }
    if (outHit != NULL) {
        outHit->x = rayPose.position.x + dir.x * t;
        outHit->y = planeY;
        outHit->z = rayPose.position.z + dir.z * t;
    }
    if (outT != NULL) {
        *outT = t;
    }
    return 1;
}

int ptWinDeskPointFromAim(XrPosef aimPose, float planeY, Vec3* outPt) {
    if (outPt == NULL) {
        return 0;
    }
    Vec3 dir = vecNorm(quatRotate(quatNorm(aimPose.orientation), (Vec3){ 0.0f, 0.0f, -1.0f }));
    float heightDelta = fabsf(aimPose.position.y - planeY);
    Vec3 hit;
    float t = 0.0f;
    int hitOk = ptWinRayIntersectPlane(aimPose, planeY, &hit, &t);

    // Controller held directly on or just above the desk surface: project its
    // position down onto the plane unless the user is deliberately tilting the
    // ray downward toward a far corner on the plane.
    if (heightDelta <= 0.14f) {
        if (hitOk && t >= 0.02f && t <= 2.5f && dir.y < -0.15f) {
            *outPt = hit;
            return 1;
        }
        outPt->x = aimPose.position.x;
        outPt->y = planeY;
        outPt->z = aimPose.position.z;
        return 1;
    }

    if (hitOk && t <= 3.5f) {
        *outPt = hit;
        return 1;
    }
    return 0;
}

void ptWinFromTwoCorners(Vec3 cornerA, Vec3 cornerB, float refYaw, PtWinRect* out) {
    if (out == NULL) {
        return;
    }
    float yaw = ptWinWrapPi(refYaw);
    float c = cosf(yaw);
    float s = sinf(yaw);
    float dx = cornerB.x - cornerA.x;
    float dz = cornerB.z - cornerA.z;
    // Project delta onto rect-local right (c, -s) and back (s, c).
    float lx = dx * c - dz * s;
    float lz = dx * s + dz * c;
    float sx = lx >= 0.0f ? 1.0f : -1.0f;
    float sz = lz >= 0.0f ? 1.0f : -1.0f;
    float w = clampf(fabsf(lx), PT_WIN_MIN_WIDTH_M, PT_WIN_MAX_WIDTH_M);
    float d = clampf(fabsf(lz), PT_WIN_MIN_DEPTH_M, PT_WIN_MAX_DEPTH_M);

    // Keep cornerA anchored when clamped, and land on the exact midpoint when unclamped.
    float midLx = 0.5f * sx * w;
    float midLz = 0.5f * sz * d;

    out->hasRegion = 1;
    out->center.x = cornerA.x + midLx * c + midLz * s;
    out->center.y = cornerA.y;
    out->center.z = cornerA.z - midLx * s + midLz * c;
    out->width = w;
    out->depth = d;
    out->boxHeight = PT_WIN_BOX_HEIGHT_M;
    out->yaw = yaw;
    out->cornerRadius = PT_WIN_CORNER_RADIUS_M;
    out->feather = PT_WIN_FEATHER_M;
    ptWinClampRect(out);
}

void ptWinResizeFromCorner(const PtWinRect* base, int draggedCorner,
                           Vec3 newCornerWorld, PtWinRect* out) {
    if (base == NULL || out == NULL) {
        return;
    }
    int oppIdx = (((draggedCorner % PT_WIN_CORNER_COUNT) + PT_WIN_CORNER_COUNT)
                  % PT_WIN_CORNER_COUNT + 2) % PT_WIN_CORNER_COUNT;
    Vec3 opp = ptWinCornerWorld(base, oppIdx);
    float dragSx, dragSz;
    cornerSigns(draggedCorner, &dragSx, &dragSz);

    float c = cosf(base->yaw);
    float s = sinf(base->yaw);
    float dx = newCornerWorld.x - opp.x;
    float dz = newCornerWorld.z - opp.z;
    float lx = dx * c - dz * s;
    float lz = dx * s + dz * c;

    // Prevent inverting past the opposite corner: require the dragged corner to
    // stay on its own side of opp by at least the minimum dimension.
    float spanX = clampf(lx * dragSx, PT_WIN_MIN_WIDTH_M, PT_WIN_MAX_WIDTH_M);
    float spanZ = clampf(lz * dragSz, PT_WIN_MIN_DEPTH_M, PT_WIN_MAX_DEPTH_M);
    float midLx = 0.5f * dragSx * spanX;
    float midLz = 0.5f * dragSz * spanZ;

    *out = *base;
    out->hasRegion = 1;
    out->center.x = opp.x + midLx * c + midLz * s;
    out->center.y = base->center.y;
    out->center.z = opp.z - midLx * s + midLz * c;
    out->width = spanX;
    out->depth = spanZ;
    ptWinClampRect(out);
}

int ptWinHitTestCorner(const PtWinRect* r, Vec3 deskPt) {
    if (r == NULL || !r->hasRegion) {
        return -1;
    }
    float bestDistSq = PT_WIN_CORNER_HIT_RADIUS_M * PT_WIN_CORNER_HIT_RADIUS_M;
    int best = -1;
    for (int i = 0; i < PT_WIN_CORNER_COUNT; i++) {
        Vec3 c = ptWinCornerWorld(r, i);
        float dx = deskPt.x - c.x;
        float dz = deskPt.z - c.z;
        float dSq = dx * dx + dz * dz;
        if (dSq <= bestDistSq) {
            bestDistSq = dSq;
            best = i;
        }
    }
    return best;
}

int ptWinHitTestBody(const PtWinRect* r, Vec3 deskPt, float padM) {
    if (r == NULL || !r->hasRegion) {
        return 0;
    }
    return ptWinPointSdf(r, deskPt) <= padM ? 1 : 0;
}

Vec3 ptWinReanchorPoint(Vec3 pOld, XrPosef newSpaceInOld) {
    XrQuaternionf invQ = quatConj(quatNorm(newSpaceInOld.orientation));
    Vec3 diff = {
        pOld.x - newSpaceInOld.position.x,
        pOld.y - newSpaceInOld.position.y,
        pOld.z - newSpaceInOld.position.z
    };
    return quatRotate(invQ, diff);
}

float ptWinReanchorYaw(float yawOld, XrQuaternionf newSpaceOriInOld) {
    XrQuaternionf invQ = quatConj(quatNorm(newSpaceOriInOld));
    Vec3 fwdOld = { -sinf(yawOld), 0.0f, -cosf(yawOld) };
    Vec3 fwdNew = quatRotate(invQ, fwdOld);
    if (hypotf(fwdNew.x, fwdNew.z) < 1e-4f) {
        return ptWinWrapPi(yawOld);
    }
    return ptWinWrapPi(atan2f(-fwdNew.x, -fwdNew.z));
}

void ptWinReanchorOnRecentre(PtWinRect* r, XrPosef newSpaceInOld) {
    if (r == NULL || !r->hasRegion) {
        return;
    }
    r->center = ptWinReanchorPoint(r->center, newSpaceInOld);
    r->yaw = ptWinReanchorYaw(r->yaw, newSpaceInOld.orientation);
    ptWinClampRect(r);
}

void ptWinEditReanchorOnRecentre(PtWinEditState* edit, XrPosef newSpaceInOld) {
    if (edit == NULL || edit->mode == PT_EDIT_OFF) {
        return;
    }
    edit->cornerA = ptWinReanchorPoint(edit->cornerA, newSpaceInOld);
    edit->planeY = edit->cornerA.y;
    edit->refYaw = ptWinReanchorYaw(edit->refYaw, newSpaceInOld.orientation);
    if (edit->startRect.hasRegion) {
        ptWinReanchorOnRecentre(&edit->startRect, newSpaceInOld);
    }
    if (edit->baseRect.hasRegion) {
        ptWinReanchorOnRecentre(&edit->baseRect, newSpaceInOld);
    }
    edit->grabStartHandPos = ptWinReanchorPoint(edit->grabStartHandPos, newSpaceInOld);
    edit->grabStartHandYaw = ptWinReanchorYaw(edit->grabStartHandYaw, newSpaceInOld.orientation);
    if (edit->hasBeamHit) {
        edit->beamHit = ptWinReanchorPoint(edit->beamHit, newSpaceInOld);
    }
}

XrPosef ptWinComposePoseDeltaFromStage(XrPosef oldStageInLocal, XrPosef newStageInLocal) {
    // T_oldLocal_from_newLocal = T_oldLocal_from_stage * inv(T_newLocal_from_stage)
    XrQuaternionf qOld = quatNorm(oldStageInLocal.orientation);
    XrQuaternionf qNewInv = quatConj(quatNorm(newStageInLocal.orientation));
    XrQuaternionf qDelta = quatNorm(quatMul(qOld, qNewInv));
    Vec3 tNew = { newStageInLocal.position.x, newStageInLocal.position.y, newStageInLocal.position.z };
    Vec3 rotTNew = quatRotate(qDelta, tNew);
    XrPosef delta;
    delta.orientation = qDelta;
    delta.position.x = oldStageInLocal.position.x - rotTNew.x;
    delta.position.y = oldStageInLocal.position.y - rotTNew.y;
    delta.position.z = oldStageInLocal.position.z - rotTNew.z;
    return delta;
}

void ptWinRecentreReset(PtWinRecentreClock* clock) {
    if (clock == NULL) {
        return;
    }
    memset(clock, 0, sizeof(*clock));
    clock->newSpaceInOld.orientation.w = 1.0f;
    clock->oldStageInLocal.orientation.w = 1.0f;
}

void ptWinRecentreSchedule(PtWinRecentreClock* clock, int64_t changeTime, int64_t holdTime,
                           int poseValid, XrPosef newSpaceInOld,
                           int hasOldStage, XrPosef oldStageInLocal) {
    if (clock == NULL) {
        return;
    }
    clock->pending = 1;
    clock->changeTime = changeTime;
    clock->holdTime = holdTime;
    clock->applyTime = changeTime > holdTime ? changeTime : holdTime;
    clock->poseValid = poseValid ? 1 : 0;
    clock->newSpaceInOld = newSpaceInOld;
    clock->hasOldStage = hasOldStage ? 1 : 0;
    clock->oldStageInLocal = oldStageInLocal;
}

int ptWinRecentreTick(PtWinRecentreClock* clock, int64_t displayTime,
                      int hasNewStage, XrPosef newStageInLocal,
                      PtWinRect* rect, PtWinEditState* edit) {
    if (clock == NULL || !clock->pending) {
        return 0;
    }
    // Enforce the same 100 ms hold xr_session.c uses for head aim when changeTime
    // arrives as 0 or ahead of when the runtime actually switches LOCAL space.
    if (clock->applyTime > 0 && displayTime > 0 && displayTime < clock->applyTime) {
        return 0;
    }
    XrPosef delta;
    if (clock->poseValid) {
        delta = clock->newSpaceInOld;
    } else if (clock->hasOldStage) {
        if (!hasNewStage) {
            return 0;
        }
        delta = ptWinComposePoseDeltaFromStage(clock->oldStageInLocal, newStageInLocal);
        // Never clear pending on an identity delta computed from stale pre-switch
        // STAGE-in-LOCAL data; wait until the real jump lands.
        if (ptWinPoseIsNearIdentity(delta, 1e-3f, 1e-3f)) {
            return 0;
        }
    } else {
        clock->pending = 0;
        return 0;
    }
    clock->pending = 0;
    if (rect != NULL && rect->hasRegion) {
        ptWinReanchorOnRecentre(rect, delta);
    }
    if (edit != NULL && edit->mode != PT_EDIT_OFF) {
        ptWinEditReanchorOnRecentre(edit, delta);
    }
    return 1;
}

// --- Interactive edit state machine ---

void ptWinEditInit(PtWinEditState* edit) {
    if (edit == NULL) {
        return;
    }
    memset(edit, 0, sizeof(*edit));
    edit->mode = PT_EDIT_OFF;
    edit->editHand = -1;
    edit->hoverCorner = -1;
    edit->activeCorner = -1;
}

void ptWinEditBegin(PtWinEditState* edit, PtWinRect* rect,
                    int headValid, XrPosef headPose) {
    if (edit == NULL || rect == NULL) {
        return;
    }
    // Capture exact state BEFORE seeding any default rect or enabling, so
    // cancel restores the pre-edit state (including hasRegion == 0).
    PtWinRect initial = *rect;
    ptWinEditInit(edit);
    edit->startRect = initial;
    if (!rect->hasRegion && headValid) {
        ptWinDefaultFromHead(headPose, rect);
    } else if (!rect->hasRegion) {
        rect->hasRegion = 1;
        ptWinClampRect(rect);
    }
    rect->enabled = 1;
    edit->mode = PT_EDIT_READY;
    edit->planeY = rect->center.y;
    edit->refYaw = rect->yaw;
    edit->baseRect = *rect;
}

void ptWinEditStop(PtWinEditState* edit, PtWinRect* rect, int commit) {
    if (edit == NULL) {
        return;
    }
    if (!commit && rect != NULL && edit->mode != PT_EDIT_OFF) {
        *rect = edit->startRect;
    }
    ptWinEditInit(edit);
}

static void applyEditStickHeight(PtWinEditState* edit, PtWinRect* rect,
                                 const PtWinEditInput* in, PtWinEditResult* out) {
    if (in->uiBlocked || !rect->hasRegion || !isfinite(in->stickY)
            || !isfinite(in->dt) || in->dt <= 0.0f) {
        edit->heightAdjusting = 0;
        edit->heightLimitHit = 0;
        return;
    }
    float ay = fabsf(in->stickY);
    if (ay <= PT_WIN_HEIGHT_STICK_DEADZONE) {
        edit->heightAdjusting = 0;
        edit->heightLimitHit = 0;
        return;
    }
    edit->heightAdjusting = 1;
    float norm = (ay - PT_WIN_HEIGHT_STICK_DEADZONE) / (1.0f - PT_WIN_HEIGHT_STICK_DEADZONE);
    if (norm > 1.0f) {
        norm = 1.0f;
    }
    float dt = in->dt > 0.1f ? 0.1f : in->dt;
    float prevH = ptWinClampHeight(rect->boxHeight);
    float delta = copysignf(norm * PT_WIN_HEIGHT_STICK_SPEED_MPS * dt, in->stickY);
    float rawNext = prevH + delta;
    float nextH = ptWinClampHeight(rawNext);
    int atLimit = (rawNext <= PT_WIN_BOX_HEIGHT_MIN_M && in->stickY < 0.0f)
            || (rawNext >= PT_WIN_BOX_HEIGHT_MAX_M && in->stickY > 0.0f);
    if (fabsf(nextH - prevH) > 1e-6f) {
        rect->boxHeight = nextH;
        edit->baseRect.boxHeight = nextH;
        if (out != NULL) {
            out->rectChanged = 1;
        }
    }
    if (atLimit) {
        if (!edit->heightLimitHit) {
            edit->heightLimitHit = 1;
            if (out != NULL && out->hapticKind < 1) {
                out->hapticKind = 1;
            }
        }
    } else {
        edit->heightLimitHit = 0;
    }
}

void ptWinEditStep(PtWinEditState* edit, PtWinRect* rect,
                   const PtWinEditInput* in, PtWinEditResult* out) {
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (edit == NULL || rect == NULL || in == NULL || edit->mode == PT_EDIT_OFF) {
        return;
    }

    edit->hoverCorner = -1;
    edit->hoverBody = 0;
    edit->hasBeamHit = 0;
    edit->heightAdjusting = 0;

    if (in->cancelEdge) {
        ptWinEditStop(edit, rect, 0);
        if (out != NULL) {
            out->cancelled = 1;
        }
        return;
    }

    if (in->commitEdge) {
        ptWinEditStop(edit, rect, 1);
        if (out != NULL) {
            out->committed = 1;
            out->hapticKind = 2;
        }
        return;
    }

    // Grab-move active: translate by hand delta in 3D (so both horizontal position
    // and desk height can be fine-tuned), allow subtle yaw rotation with wrist,
    // and still permit thumbstick up/down box height adjustment.
    if (edit->mode == PT_EDIT_GRAB_MOVE) {
        if (!in->gripDown || !in->gripValid) {
            edit->mode = PT_EDIT_READY;
            edit->baseRect = *rect;
            if (out != NULL) {
                out->rectChanged = 1;
                out->hapticKind = 1;
            }
            return;
        }
        Vec3 curPos = { in->gripPose.position.x, in->gripPose.position.y, in->gripPose.position.z };
        float curYaw = ptWinHeadYaw(in->gripPose.orientation);
        float dYaw = ptWinWrapPi(curYaw - edit->grabStartHandYaw);
        *rect = edit->baseRect;
        rect->center.x += curPos.x - edit->grabStartHandPos.x;
        rect->center.y += curPos.y - edit->grabStartHandPos.y;
        rect->center.z += curPos.z - edit->grabStartHandPos.z;
        rect->yaw = ptWinWrapPi(edit->baseRect.yaw + dYaw);
        applyEditStickHeight(edit, rect, in, out);
        ptWinClampRect(rect);
        edit->planeY = rect->center.y;
        edit->hasBeamHit = 1;
        edit->beamHit = rect->center;
        if (out != NULL) {
            out->rectChanged = 1;
        }
        return;
    }

    // Corner resize active: track ray/desk point on base plane and keep opposite corner anchored.
    if (edit->mode == PT_EDIT_RESIZE_CORNER) {
        edit->hoverCorner = edit->activeCorner;
        if (!in->triggerDown || !in->aimValid) {
            edit->mode = PT_EDIT_READY;
            edit->activeCorner = -1;
            edit->baseRect = *rect;
            if (out != NULL) {
                out->rectChanged = 1;
                out->hapticKind = 1;
            }
            return;
        }
        Vec3 pt;
        if (ptWinDeskPointFromAim(in->aimPose, edit->baseRect.center.y, &pt)) {
            ptWinResizeFromCorner(&edit->baseRect, edit->activeCorner, pt, rect);
            edit->hasBeamHit = 1;
            edit->beamHit = ptWinCornerWorld(rect, edit->activeCorner);
            if (out != NULL) {
                out->rectChanged = 1;
            }
        }
        return;
    }

    // Corner-1 held drag (controller-on-desk drag or start of two-corner click-click).
    if (edit->mode == PT_EDIT_PLACE_DRAG) {
        Vec3 pt = edit->cornerA;
        float keepHeight = ptWinClampHeight(edit->baseRect.boxHeight);
        if (in->aimValid && ptWinDeskPointFromAim(in->aimPose, edit->planeY, &pt)) {
            float d = hypotf(pt.x - edit->cornerA.x, pt.z - edit->cornerA.z);
            if (d > edit->maxDragDist) {
                edit->maxDragDist = d;
            }
            edit->hasBeamHit = 1;
            edit->beamHit = pt;
            if (d >= 0.02f) {
                ptWinFromTwoCorners(edit->cornerA, pt, edit->refYaw, rect);
                rect->boxHeight = keepHeight;
                if (out != NULL) {
                    out->rectChanged = 1;
                }
            }
        }
        if (!in->triggerDown) {
            if (edit->maxDragDist >= PT_WIN_DRAG_COMMIT_DIST_M) {
                // Dragged out a rectangle on the desk plane: commit cleanly.
                ptWinFromTwoCorners(edit->cornerA, pt, edit->refYaw, rect);
                rect->boxHeight = keepHeight;
                ptWinEditStop(edit, rect, 1);
                if (out != NULL) {
                    out->rectChanged = 1;
                    out->committed = 1;
                    out->hapticKind = 2;
                }
            } else {
                // Quick trigger click: lock corner A and wait for opposite corner B.
                edit->mode = PT_EDIT_PLACE_CORNER2;
                if (out != NULL) {
                    out->hapticKind = 1;
                }
            }
        }
        return;
    }

    // Waiting for second opposite corner click.
    if (edit->mode == PT_EDIT_PLACE_CORNER2) {
        Vec3 pt;
        float keepHeight = ptWinClampHeight(edit->baseRect.boxHeight);
        if (in->aimValid && ptWinDeskPointFromAim(in->aimPose, edit->planeY, &pt)) {
            edit->hasBeamHit = 1;
            edit->beamHit = pt;
            ptWinFromTwoCorners(edit->cornerA, pt, edit->refYaw, rect);
            rect->boxHeight = keepHeight;
            if (out != NULL) {
                out->rectChanged = 1;
            }
            if (in->triggerEdge && !in->uiBlocked) {
                ptWinEditStop(edit, rect, 1);
                if (out != NULL) {
                    out->rectChanged = 1;
                    out->committed = 1;
                    out->hapticKind = 2;
                }
            }
        }
        return;
    }

    // PT_EDIT_READY: glowing outline + corner handles visible.
    // Thumbstick up/down adjusts box height (0.15-1.0 m); grip grabs and moves;
    // trigger on a corner resizes; trigger elsewhere starts two-corner /
    // controller-on-desk placement with height lowered to the controller bottom.
    if (in->uiBlocked) {
        return;
    }

    applyEditStickHeight(edit, rect, in, out);

    if (in->gripEdge && in->gripValid && rect->hasRegion) {
        edit->mode = PT_EDIT_GRAB_MOVE;
        edit->baseRect = *rect;
        edit->grabStartHandPos = (Vec3){
            in->gripPose.position.x, in->gripPose.position.y, in->gripPose.position.z
        };
        edit->grabStartHandYaw = ptWinHeadYaw(in->gripPose.orientation);
        edit->hasBeamHit = 1;
        edit->beamHit = rect->center;
        if (out != NULL) {
            out->hapticKind = 1;
        }
        return;
    }

    if (!in->aimValid) {
        return;
    }

    Vec3 deskPt;
    int onPlane = rect->hasRegion && ptWinDeskPointFromAim(in->aimPose, rect->center.y, &deskPt);
    if (onPlane) {
        edit->hasBeamHit = 1;
        edit->beamHit = deskPt;
        edit->hoverCorner = ptWinHitTestCorner(rect, deskPt);
        edit->hoverBody = ptWinHitTestBody(rect, deskPt, 0.03f);
    }

    if (in->triggerEdge) {
        if (edit->hoverCorner >= 0) {
            edit->mode = PT_EDIT_RESIZE_CORNER;
            edit->activeCorner = edit->hoverCorner;
            edit->baseRect = *rect;
            if (out != NULL) {
                out->hapticKind = 1;
            }
            return;
        }
        // Start two-corner / controller-on-desk placement: capture desk plane Y
        // lowered from controller grip/aim pose down to the controller bottom.
        edit->mode = PT_EDIT_PLACE_DRAG;
        edit->planeY = ptWinDeskYFromPlacementPose(in->aimPose,
                                                   in->gripValid, in->gripPose,
                                                   in->isController, in->leftHand,
                                                   in->controllerBounds);
        edit->cornerA = (Vec3){
            in->aimPose.position.x, edit->planeY, in->aimPose.position.z
        };
        edit->refYaw = in->headValid ? ptWinHeadYaw(in->headPose.orientation) : rect->yaw;
        edit->maxDragDist = 0.0f;
        edit->baseRect = *rect;
        edit->hasBeamHit = 1;
        edit->beamHit = edit->cornerA;
        if (out != NULL) {
            out->hapticKind = 1;
        }
    }
}
