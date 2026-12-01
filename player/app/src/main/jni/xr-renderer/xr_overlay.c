// Pure C shared overlay surface geometry, stereoscopic layered-float math,
// cross-screen danmaku zone solver & direct manipulation, 64-bin depth 98th-percentile
// histogram, and §6.5 layer budget accounting.
// Shared directly by G4/G5a (danmaku) and G3 (static subtitles).

#include "xr_overlay.h"
#include "xr_palette.h"
#include "xr_pointer_geom.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static float degToRad(float d) {
    return d * ((float)M_PI / 180.0f);
}

static float radToDeg(float r) {
    return r * (180.0f / (float)M_PI);
}

static XrPosef localOffset(XrPosef base, Vec3 local) {
    Vec3 off = quatRotate(base.orientation, local);
    XrPosef out;
    out.orientation = base.orientation;
    out.position.x = base.position.x + off.x;
    out.position.y = base.position.y + off.y;
    out.position.z = base.position.z + off.z;
    return out;
}

float overlayDisparityToDistM(float phiDeg, float screenDistM) {
    float d = screenDistM > 0.25f ? screenDistM : 0.25f;
    float phi = phiDeg > 0.0f ? phiDeg : 0.0f;
    float phiRad = degToRad(phi);
    float invDist = (phiRad / OVERLAY_IPD_M) + (1.0f / d);
    return invDist > 1e-4f ? (1.0f / invDist) : d;
}

float overlayMaxPhiAtDistDeg(float screenDistM) {
    // At or inside the comfort floor (and for a distance that is not a number)
    // nothing floats: the overlays sit on the screen plane
    if (!(screenDistM > OVERLAY_MIN_EYE_DIST_M + 1e-4f)) {
        return 0.0f;
    }
    float maxRad = OVERLAY_IPD_M * ((1.0f / OVERLAY_MIN_EYE_DIST_M) - (1.0f / screenDistM));
    float maxDeg = radToDeg(maxRad);
    if (maxDeg < 0.0f) {
        maxDeg = 0.0f;
    }
    if (maxDeg > OVERLAY_MAX_NEAR_PHI_DEG) {
        maxDeg = OVERLAY_MAX_NEAR_PHI_DEG;
    }
    return maxDeg;
}

float overlayPctToDistM(float pct, float screenDistM) {
    float d = screenDistM > 0.25f ? screenDistM : 3.0f;
    float p = clampf(pct, 0.0f, 90.0f) * 0.01f;
    return d * (1.0f - p);
}

float overlayPctToPhiDeg(float pct, float screenDistM) {
    float d = screenDistM > 0.25f ? screenDistM : 3.0f;
    float p = clampf(pct, 0.0f, 90.0f) * 0.01f;
    if (p <= 1e-6f) {
        return 0.0f;
    }
    float phiRad = (OVERLAY_IPD_M / d) * (p / (1.0f - p));
    return radToDeg(phiRad);
}

float overlayPhiToPct(float phiDeg, float screenDistM) {
    float d = screenDistM > 0.25f ? screenDistM : 3.0f;
    if (phiDeg <= 1e-6f) {
        return 0.0f;
    }
    float dist = overlayDisparityToDistM(phiDeg, d);
    float pct = (1.0f - dist / d) * 100.0f;
    return clampf(pct, 0.0f, 90.0f);
}

float overlayMaxFloatPctAtDist(float screenDistM) {
    if (!(screenDistM > OVERLAY_MIN_EYE_DIST_M + 1e-4f)) {
        return 0.0f;
    }
    float pctDist = (1.0f - (OVERLAY_MIN_EYE_DIST_M / screenDistM)) * 100.0f;
    float maxPhiRad = degToRad(OVERLAY_MAX_NEAR_PHI_DEG);
    float pctPhi = 100.0f * maxPhiRad / ((OVERLAY_IPD_M / screenDistM) + maxPhiRad);
    float best = pctDist < pctPhi ? pctDist : pctPhi;
    return clampf(best, 0.0f, 90.0f);
}

void overlayComputeDepthLayers(float contentPhiDeg, int floatAuto,
                               int floatAutoOffsetSteps, int floatFixedSteps,
                               float layerSpreadDeg, float screenDistM,
                               OverlayDepthLayers* out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    float d = screenDistM > 0.25f ? screenDistM : 3.0f;
    float maxPhi = overlayMaxPhiAtDistDeg(d);
    out->maxPhiDeg = maxPhi;
    out->maxFloatPct = overlayMaxFloatPctAtDist(d);

    float farRaw = 0.0f;
    if (floatAuto) {
        float c = contentPhiDeg > 0.0f ? contentPhiDeg : 0.0f;
        int k = floatAutoOffsetSteps;
        if (k < -2) k = -2;
        if (k > 6) k = 6;
        farRaw = c + OVERLAY_AUTO_MARGIN_PHI_DEG + (float)k * OVERLAY_FLOAT_STEP_DEG;
        if (farRaw < 0.0f) {
            farRaw = 0.0f;
        }
    }
    else {
        int k = floatFixedSteps;
        if (k < 0) k = 0;
        if (k > 12) k = 12;
        farRaw = (float)k * OVERLAY_FLOAT_STEP_DEG;
    }

    float delta = layerSpreadDeg > 0.0f ? layerSpreadDeg : 0.0f;
    float farPhi = farRaw;
    if (farPhi > maxPhi) {
        farPhi = maxPhi;
        delta = 0.0f;
        out->clampedByDist = 1;
    }
    else if (farPhi + delta > maxPhi) {
        delta = maxPhi - farPhi;
        if (delta < 0.0f) {
            delta = 0.0f;
        }
        out->clampedByDist = 1;
    }

    out->farPhiDeg = farPhi;
    out->midPhiDeg = farPhi + delta * 0.5f;
    out->nearPhiDeg = farPhi + delta;
    out->appliedDeltaDeg = delta;
    out->farDistM = overlayDisparityToDistM(out->farPhiDeg, d);
    out->midDistM = overlayDisparityToDistM(out->midPhiDeg, d);
    out->nearDistM = overlayDisparityToDistM(out->nearPhiDeg, d);
    out->farPct = overlayPhiToPct(out->farPhiDeg, d);
    out->midPct = overlayPhiToPct(out->midPhiDeg, d);
    out->nearPct = overlayPhiToPct(out->nearPhiDeg, d);
    out->appliedSpreadPct = (out->nearPct - out->farPct) * 0.5f;
}

void overlayComputeDepthLayersPct(float contentPhiDeg, int floatAuto,
                                  float floatPct, float spreadPct,
                                  float screenDistM, int position,
                                  int debugLiftInsideCap,
                                  OverlayDepthLayers* out) {
    overlayComputeDepthLayersPctForViewer(contentPhiDeg, floatAuto, floatPct, spreadPct,
                                          screenDistM, screenDistM, position,
                                          debugLiftInsideCap, out);
}

void overlayComputeDepthLayersPctForViewer(float contentPhiDeg, int floatAuto,
                                           float floatPct, float spreadPct,
                                           float screenDistM, float viewerDistM,
                                           int position, int debugLiftInsideCap,
                                           OverlayDepthLayers* out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    float d = screenDistM > 0.25f ? screenDistM : 3.0f;
    if (position == DANMAKU_POS_SURROUND) {
        // S1: Surround band sits at real great-circle sphere radius R (no extra stereoscopic pop-out).
        float r = overlaySurroundRadiusM(d);
        out->farDistM = r;
        out->midDistM = r;
        out->nearDistM = r;
        out->farPhiDeg = 0.0f;
        out->midPhiDeg = 0.0f;
        out->nearPhiDeg = 0.0f;
        out->farPct = 0.0f;
        out->midPct = 0.0f;
        out->nearPct = 0.0f;
        out->appliedSpreadPct = 0.0f;
        out->appliedDeltaDeg = 0.0f;
        out->maxFloatPct = 0.0f;
        out->maxPhiDeg = 0.0f;
        return;
    }

    float fMax = overlayMaxFloatPctAtDist(d);
    float maxPhi = overlayMaxPhiAtDistDeg(d);
    // M1: Enforce the 1.50 m comfort floor and 1.5 deg vergence cap against the real viewer
    // distance even when screenPlacedDistM is larger (e.g. viewer leaned forward toward screen).
    if (viewerDistM > 0.0f) {
        float vd = viewerDistM > 0.05f ? viewerDistM : 0.05f;
        float viewerMaxPct = overlayMaxFloatPctAtDist(vd);
        float maxSafePopM = vd * (viewerMaxPct * 0.01f);
        float fMaxViewer = clampf((maxSafePopM / d) * 100.0f, 0.0f, 90.0f);
        if (fMaxViewer < fMax) {
            fMax = fMaxViewer;
        }
        float vMaxPhi = overlayMaxPhiAtDistDeg(vd);
        if (vMaxPhi < maxPhi) {
            maxPhi = vMaxPhi;
        }
    }
    out->maxFloatPct = fMax;
    out->maxPhiDeg = maxPhi;

    float f = clampf(floatPct, 0.0f, OVERLAY_FLOAT_PCT_MAX);
    float s = clampf(spreadPct, 0.0f, OVERLAY_SPREAD_DEEP_PCT);

    // §6.13: INSIDE caps display float <= 10% and spread <= 5% (SHALLOW) unless debug lifted.
    if (position == DANMAKU_POS_INSIDE && !debugLiftInsideCap) {
        if (f > OVERLAY_INSIDE_MAX_FLOAT_PCT + 1e-4f) {
            f = OVERLAY_INSIDE_MAX_FLOAT_PCT;
            out->clampedByInside = 1;
        }
        if (s > OVERLAY_INSIDE_MAX_SPREAD_PCT + 1e-4f) {
            s = OVERLAY_INSIDE_MAX_SPREAD_PCT;
            out->clampedByInside = 1;
        }
    }

    // Never push far layer behind the video screen (far >= 0%): cap symmetric spread at f.
    if (s > f) {
        s = f;
    }

    // §6.13 auto mode: if 3D content inside picture-overlap band approaches closer than
    // far - 0.15 deg, push all 3 layers forward together so far sits >= content + 0.15 deg.
    float fOrig = f;
    float reqFarPct = 0.0f;
    int autoPushed = 0;
    if (floatAuto && contentPhiDeg > 1e-4f) {
        float reqFarPhi = contentPhiDeg + OVERLAY_AUTO_MARGIN_PHI_DEG;
        reqFarPct = overlayPhiToPct(reqFarPhi, d);
        if (f - s < reqFarPct) {
            f = reqFarPct + s;
            autoPushed = 1;
        }
    }

    float far = f - s;
    float mid = f;
    float near = f + s;

    // §6.13 exact 3-step comfort clamp (d_near >= 1.50 m and phi_near <= 1.5 deg):
    // 1. Halve spread s (anchoring far layer when auto-pushed, else symmetric around mid)
    // 2. Push all 3 back together keeping halved s (respecting reqFarPct if auto)
    // 3. Stack all 3 at ceiling with s = 0
    if (fMax <= 1e-4f) {
        if (near > 1e-4f) {
            out->clampedByDist = 1;
        }
        far = mid = near = 0.0f;
        s = 0.0f;
    }
    else if (near > fMax + 1e-4f) {
        out->clampedByDist = 1;
        // Step 1: halve spread (B3: auto-push anchors the far layer rather than spreading around pushed mid)
        s *= 0.5f;
        if (autoPushed) {
            far = reqFarPct;
            if (fOrig - s > far) {
                far = fOrig - s;
            }
            mid = far + s;
            near = far + 2.0f * s;
        }
        else {
            far = f - s;
            mid = f;
            near = f + s;
        }

        if (near > fMax + 1e-4f) {
            // Step 2: push all 3 back together keeping halved s
            near = fMax;
            mid = fMax - s;
            far = fMax - 2.0f * s;
            if (far < 0.0f) {
                // Step 3: even halved s does not fit -> stack all 3 at ceiling (s = 0)
                far = mid = near = fMax;
                s = 0.0f;
            }
            if (floatAuto && reqFarPct > 1e-4f && far < reqFarPct - 1e-4f) {
                if (reqFarPct >= fMax - 1e-4f || (fMax - reqFarPct) < 2.0f * s - 1e-4f) {
                    // Step 3: stack all 3 at ceiling (s = 0)
                    far = mid = near = fMax;
                    s = 0.0f;
                }
                else {
                    far = reqFarPct;
                    mid = far + s;
                    near = far + 2.0f * s;
                }
            }
        }
    }

    if (far < 0.0f) far = 0.0f;
    if (mid < far) mid = far;
    if (near < mid) near = mid;
    if (near > fMax) near = fMax;

    out->farPct = far;
    out->midPct = mid;
    out->nearPct = near;
    out->appliedSpreadPct = (near - far) * 0.5f;

    out->farDistM = overlayPctToDistM(far, d);
    out->midDistM = overlayPctToDistM(mid, d);
    out->nearDistM = overlayPctToDistM(near, d);

    out->farPhiDeg = overlayPctToPhiDeg(far, d);
    out->midPhiDeg = overlayPctToPhiDeg(mid, d);
    out->nearPhiDeg = overlayPctToPhiDeg(near, d);
    out->appliedDeltaDeg = out->nearPhiDeg - out->farPhiDeg;
}

float overlayResolveContentPhi(int stereoActive, int stereoSourceFormat,
                               float measuredDepthPhiDeg) {
    if (stereoSourceFormat == STEREO_SRC_SBS || stereoSourceFormat == STEREO_SRC_OU) {
        return OVERLAY_NATIVE_3D_CONTENT_PHI_DEG;
    }
    if (!stereoActive) {
        return 0.0f;
    }
    return clampf(measuredDepthPhiDeg, 0.0f, OVERLAY_MAX_NEAR_PHI_DEG);
}

float overlayStepContentDepth(float curPhiDeg, float targetPhiDeg, float dt) {
    float cur = curPhiDeg > 0.0f ? curPhiDeg : 0.0f;
    float target = targetPhiDeg > 0.0f ? targetPhiDeg : 0.0f;
    if (target >= cur) {
        return target;
    }
    if (dt <= 0.0f) {
        return cur;
    }
    float maxDrop = OVERLAY_DEPTH_RETREAT_DEG_PER_S * dt;
    float next = cur - maxDrop;
    return next < target ? target : next;
}

float overlayHistogram98Percentile(const float* depthNorm, int w, int h,
                                   float vTopFrac, float vBotFrac,
                                   float convergence, float separation,
                                   float screenFovDeg) {
    if (depthNorm == NULL || w <= 0 || h <= 0 || separation <= 0.0f || screenFovDeg <= 1.0f) {
        return 0.0f;
    }
    float topF = clampf(vTopFrac, 0.0f, 1.0f);
    float botF = clampf(vBotFrac, topF, 1.0f);
    if (botF <= topF + 1e-4f) {
        return 0.0f;
    }
    int yMin = (int)floorf((1.0f - botF) * (float)h);
    int yMax = (int)ceilf((1.0f - topF) * (float)h);
    if (yMin < 0) yMin = 0;
    if (yMax > h) yMax = h;
    if (yMin >= yMax) {
        return 0.0f;
    }

    int bins[OVERLAY_HIST_BINS];
    memset(bins, 0, sizeof(bins));
    int total = 0;
    for (int y = yMin; y < yMax; y++) {
        const float* row = depthNorm + (size_t)y * (size_t)w;
        for (int x = 0; x < w; x++) {
            float v = clampf(row[x], 0.0f, 1.0f);
            int b = (int)(v * (float)(OVERLAY_HIST_BINS - 1) + 0.5f);
            if (b < 0) b = 0;
            if (b >= OVERLAY_HIST_BINS) b = OVERLAY_HIST_BINS - 1;
            bins[b]++;
            total++;
        }
    }
    if (total <= 0) {
        return 0.0f;
    }
    int targetCount = (total * 98 + 99) / 100;
    int accum = 0;
    int p98Bin = 0;
    for (int b = 0; b < OVERLAY_HIST_BINS; b++) {
        accum += bins[b];
        if (accum >= targetCount) {
            p98Bin = b;
            break;
        }
    }
    float d98 = (float)p98Bin / (float)(OVERLAY_HIST_BINS - 1);
    float popOutNorm = d98 - convergence;
    if (popOutNorm <= 0.0f) {
        return 0.0f;
    }
    float phiDeg = 2.0f * separation * popOutNorm * screenFovDeg;
    return clampf(phiDeg, 0.0f, OVERLAY_MAX_NEAR_PHI_DEG);
}

float overlayEyeShiftNormU(float deltaPhiDeg, float surfaceWidthDeg, int eyeIndex) {
    if (surfaceWidthDeg <= 1.0f || fabsf(deltaPhiDeg) < 1e-5f) {
        return 0.0f;
    }
    float halfShift = (deltaPhiDeg * 0.5f) / surfaceWidthDeg;
    return eyeIndex == 0 ? halfShift : -halfShift;
}

int overlayComputeSurface(XrPosef screenPose, float screenWidth, float screenHeight,
                          float screenRadius, int screenCurved, int cylinderSupported,
                          int roomOn, int curveMode, float customCurvePct,
                          float screenDistM, float vTopFrac, float vBotFrac,
                          float popOutM, OverlaySurfaceGeom* out) {
    if (out == NULL || screenWidth <= 1e-4f || screenHeight <= 1e-4f) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    float topF = clampf(vTopFrac, 0.0f, 1.0f);
    float botF = clampf(vBotFrac, topF, 1.0f);
    float fracH = botF - topF;
    if (fracH <= 1e-4f) {
        return 0;
    }
    float pop = popOutM > 0.0f ? popOutM : 0.0f;
    float d = screenDistM > 0.25f ? screenDistM : 3.0f;

    float drawnW = screenWidth;
    float drawnH = screenHeight;
    float screenHalfAngle = 0.0f;
    float screenChordZ = 0.0f;
    if (screenCurved && screenRadius > 1e-4f) {
        float fit = cylinderFit(screenWidth, screenRadius);
        drawnW = screenWidth * fit;
        drawnH = screenHeight * fit;
        screenHalfAngle = cylinderAngle(screenWidth, screenRadius) * 0.5f;
        screenChordZ = screenCurvedChordZ(screenRadius, screenHalfAngle);
    }

    float regionCenterFracFromTop = 0.5f * (topF + botF);
    float yCenter = (0.5f - regionCenterFracFromTop) * drawnH;
    float regionH = drawnH * fracH;

    int canCurve = cylinderSupported && !roomOn;
    float desiredCurve = 0.0f;
    int followCoaxial = 0;
    if (canCurve) {
        if (curveMode == OVERLAY_CURVE_FOLLOW) {
            followCoaxial = screenCurved && screenRadius > 1e-4f;
        }
        else if (curveMode == OVERLAY_CURVE_CUSTOM) {
            desiredCurve = clampf(customCurvePct / 100.0f, 0.0f, 1.0f);
        }
    }

    if (followCoaxial) {
        float angle = cylinderAngle(screenWidth, screenRadius);
        float r = screenRadius - (OVERLAY_PROUD_M + pop);
        if (r < 0.05f) {
            r = 0.05f;
        }
        float scale = r / screenRadius;
        float scaledH = regionH * scale;
        float scaledY = yCenter * scale;
        float arcW = r * angle;
        if (scaledH <= 1e-4f || arcW <= 1e-4f) {
            return 0;
        }
        Vec3 axisLocal = { 0.0f, scaledY, screenRadius };
        out->useCylinder = 1;
        out->axisPose = localOffset(screenPose, axisLocal);
        out->radius = r;
        out->centralAngle = angle;
        out->aspectRatio = arcW / scaledH;
        return 1;
    }

    if (canCurve && desiredCurve > SCREEN_CURVE_EPS) {
        float ovRadius = d / desiredCurve;
        float screenAngle = screenCurved && screenRadius > 1e-4f
                ? cylinderAngle(screenWidth, screenRadius)
                : 2.0f * atanf(drawnW * 0.5f / d);
        float ovAngle = clampf(screenAngle, 1e-3f, CYLINDER_MAX_ANGLE);
        float ovHalfAngle = ovAngle * 0.5f;
        float ovChordZ = screenCurvedChordZ(ovRadius, ovHalfAngle);

        float clearance = OVERLAY_PROUD_M + pop;
        float zCenter = clearance;
        float denom = 1.0f - (ovChordZ / d);
        if (denom > 0.1f) {
            float zEdgeNeeded = (screenChordZ + clearance - ovChordZ) / denom;
            if (zEdgeNeeded > zCenter) {
                zCenter = zEdgeNeeded;
            }
        }
        else if (screenChordZ + clearance > zCenter) {
            zCenter = screenChordZ + clearance;
        }
        float scale = (d - zCenter) / d;
        if (scale < 0.25f) {
            scale = 0.25f;
        }
        float r = ovRadius * scale;
        if (r < 0.05f) {
            r = 0.05f;
        }
        float arcW = r * ovAngle;
        float scaledH = regionH * scale;
        float scaledY = yCenter * scale;
        Vec3 axisLocal = { 0.0f, scaledY, zCenter + r };
        out->useCylinder = 1;
        out->axisPose = localOffset(screenPose, axisLocal);
        out->radius = r;
        out->centralAngle = ovAngle;
        out->aspectRatio = arcW / scaledH;
        return 1;
    }

    float zFront = screenChordZ + OVERLAY_PROUD_M + pop;
    float scale = (d - zFront) / d;
    if (scale < 0.25f) {
        scale = 0.25f;
    }
    float chordW = (screenCurved && screenRadius > 1e-4f)
            ? (2.0f * screenRadius * sinf(screenHalfAngle))
            : drawnW;
    float quadW = (screenCurved && screenRadius > 1e-4f)
            ? chordW * ((d - zFront) / (d - screenChordZ > 0.1f ? (d - screenChordZ) : d))
            : drawnW * scale;
    float quadH = regionH * scale;
    float quadY = yCenter * scale;
    Vec3 quadLocal = { 0.0f, quadY, zFront };
    out->useCylinder = 0;
    out->quadPose = localOffset(screenPose, quadLocal);
    out->quadWidth = quadW;
    out->quadHeight = quadH;
    out->aspectRatio = quadH > 1e-4f ? (quadW / quadH) : 1.0f;
    return 1;
}

void overlayScaleSubtitleSurfaceBottomAnchored(XrPosef screenPose, OverlaySurfaceGeom* surf,
                                               float scale) {
    if (surf == NULL || scale <= 1.0005f) {
        return;
    }
    float s = scale > SUBTITLE_MAX_DIST_SCALE ? SUBTITLE_MAX_DIST_SCALE : scale;
    Vec3 upWorld = quatRotate(screenPose.orientation, (Vec3){ 0.0f, 1.0f, 0.0f });
    if (surf->useCylinder) {
        if (surf->centralAngle <= 1e-4f || surf->aspectRatio <= 1e-4f || surf->radius <= 1e-4f) {
            return;
        }
        float oldAngle = surf->centralAngle;
        float oldH = (surf->radius * oldAngle) / surf->aspectRatio;
        float newAngle = oldAngle * s;
        if (newAngle > CYLINDER_MAX_ANGLE) {
            newAngle = CYLINDER_MAX_ANGLE;
        }
        float effScale = newAngle / oldAngle;
        float newH = oldH * effScale;
        float dy = 0.5f * (newH - oldH);
        surf->axisPose.position.x += upWorld.x * dy;
        surf->axisPose.position.y += upWorld.y * dy;
        surf->axisPose.position.z += upWorld.z * dy;
        surf->centralAngle = newAngle;
        surf->aspectRatio = newH > 1e-4f ? ((surf->radius * newAngle) / newH) : surf->aspectRatio;
    }
    else {
        if (surf->quadWidth <= 1e-4f || surf->quadHeight <= 1e-4f) {
            return;
        }
        float oldH = surf->quadHeight;
        float newW = surf->quadWidth * s;
        float newH = oldH * s;
        float dy = 0.5f * (newH - oldH);
        surf->quadPose.position.x += upWorld.x * dy;
        surf->quadPose.position.y += upWorld.y * dy;
        surf->quadPose.position.z += upWorld.z * dy;
        surf->quadWidth = newW;
        surf->quadHeight = newH;
        surf->aspectRatio = newH > 1e-4f ? (newW / newH) : surf->aspectRatio;
    }
}

static float stripHeightDeg(int rows, float fontDeg) {
    int r = rows < 1 ? 1 : (rows > OVERLAY_STRIP_MAX_ROWS ? OVERLAY_STRIP_MAX_ROWS : rows);
    return (float)r * (fontDeg * OVERLAY_TRACK_PITCH_RATIO) + OVERLAY_STRIP_PAD_DEG;
}

float overlayStripDistanceScale(float screenDistM) {
    float d = screenDistM > 0.25f ? screenDistM : OVERLAY_STRIP_REF_DIST_M;
    return clampf(OVERLAY_STRIP_REF_DIST_M / d, 0.25f, 2.5f);
}

static int computeTrackCountFromDeg(float usableDeg, float fontDeg) {
    float pitch = fontDeg * OVERLAY_TRACK_PITCH_RATIO;
    if (usableDeg <= OVERLAY_STRIP_PAD_DEG || pitch <= 0.1f) {
        return 1;
    }
    int n = (int)floorf((usableDeg - OVERLAY_STRIP_PAD_DEG) / pitch);
    return n < 1 ? 1 : n;
}

// A6: Computes the screen-plane relative elevation angle (deg) whose world elevation
// from viewer origin hits worldLimitDeg (+55 deg above / -50 deg below), given screen
// centre elevation elevDeg and screen plane pitchDeg (0 = vertical, -elevDeg = facing viewer).
// Closed-form: tan(alpha) = sin(L - E) / cos(L + P).
static float computeScreenPlaneRelLimitDeg(float elevDeg, float pitchDeg,
                                           float worldLimitDeg, int isUpper) {
    float eRad = degToRad(clampf(elevDeg, -85.0f, 85.0f));
    float pRad = degToRad(clampf(pitchDeg, -85.0f, 85.0f));
    float lRad = degToRad(worldLimitDeg);
    float num = sinf(lRad - eRad);
    float den = cosf(lRad + pRad);
    if (den <= 0.05f) {
        if (isUpper) {
            return (worldLimitDeg > elevDeg) ? 85.0f : -85.0f;
        }
        return (worldLimitDeg < elevDeg) ? -85.0f : 85.0f;
    }
    float alphaDeg = atanf(num / den) * (180.0f / (float)M_PI);
    return clampf(alphaDeg, -85.0f, 85.0f);
}

// Forward counterpart of computeScreenPlaneRelLimitDeg: world elevation (deg) from viewer
// origin of a point on the screen plane at screen-relative angle relAngleDeg (deg), given
// screen centre elevation elevDeg and plane pitch pitchDeg (0 = vertical, -elevDeg = facing).
static float computeScreenPlanePointWorldElevDeg(float elevDeg, float pitchDeg,
                                                 float relAngleDeg) {
    float eRad = degToRad(clampf(elevDeg, -85.0f, 85.0f));
    float pRad = degToRad(clampf(pitchDeg, -85.0f, 85.0f));
    float tanA = tanf(degToRad(clampf(relAngleDeg, -82.0f, 82.0f)));
    float y = sinf(eRad) + tanA * cosf(pRad);
    float zFront = cosf(eRad) + tanA * sinf(pRad);
    float worldDeg = atan2f(y, zFront) * (180.0f / (float)M_PI);
    return clampf(worldDeg, -85.0f, 85.0f);
}

// A5 + C4: Fits a strip inside available angular headroom `availDeg` while NEVER overlapping
// the picture (minimum gap = OVERLAY_STRIP_MIN_GAP_DEG * scale):
// reduces rows first (down to 1), then shrinks gap down to the non-overlap floor if needed.
static void fitStripRowsAndGapScaled(float availDeg, float reqGap, int reqRows,
                                     float fontDeg, float scale,
                                     int* outRows, float* outGap, int* outClamped) {
    int R = reqRows < OVERLAY_STRIP_MIN_ROWS ? OVERLAY_STRIP_MIN_ROWS
            : (reqRows > OVERLAY_STRIP_MAX_ROWS ? OVERLAY_STRIP_MAX_ROWS : reqRows);
    float minG = OVERLAY_STRIP_MIN_GAP_DEG * scale;
    float maxG = OVERLAY_STRIP_MAX_GAP_DEG * scale;
    float g = clampf(reqGap * scale, minG, maxG);
    int clamped = 0;
    float h = stripHeightDeg(R, fontDeg) * scale;
    if (g + h > availDeg + 1e-3f) {
        clamped = 1;
        // 1. Reduce rows first while preserving requested physical gap
        while (R > OVERLAY_STRIP_MIN_ROWS && g + h > availDeg + 1e-3f) {
            R--;
            h = stripHeightDeg(R, fontDeg) * scale;
        }
        // 2. If 1 row + requested gap still exceeds headroom, narrow gap down to floor
        if (g + h > availDeg + 1e-3f) {
            float gFit = availDeg - h;
            g = clampf(gFit, minG, g);
        }
    }
    *outRows = R;
    *outGap = g;
    *outClamped = clamped;
}

static void resolveAboveStrip(float S, float V, float picTop, float maxTopElev, float fontDeg,
                              float minW, float maxW, float reqOverhang,
                              float reqGap, int reqRows, float scale, int canCurve, int roomOn,
                              OverlayDanmakuZoneLayout* out) {
    (void)V;
    float scaledOvh = clampf(reqOverhang, OVERLAY_STRIP_MIN_OVERHANG_DEG,
                             OVERLAY_CROSS_MAX_OVERHANG_DEG) * scale;
    float reqW = S + 2.0f * scaledOvh;
    float W = clampf(reqW, minW, maxW);
    if (W < reqW - 0.1f) {
        out->clampMask |= roomOn ? DANMAKU_CLAMP_ROOM_WIDTH
                : (!canCurve ? DANMAKU_CLAMP_NO_CYL : 0);
    }
    int R = OVERLAY_STRIP_MIN_ROWS;
    float g = OVERLAY_STRIP_MIN_GAP_DEG * scale;
    int clamped = 0;
    fitStripRowsAndGapScaled(maxTopElev - picTop, reqGap, reqRows, fontDeg, scale, &R, &g, &clamped);
    if (clamped) {
        out->clampMask |= DANMAKU_CLAMP_TOP_LIMIT;
    }

    float bot = picTop + g;
    float top = bot + stripHeightDeg(R, fontDeg) * scale;
    float e = (W - S) * 0.5f;

    out->effectivePos = DANMAKU_POS_ABOVE;
    out->widthDeg = W;
    out->overhangDeg = e;
    out->minWidthDeg = minW;
    out->maxWidthDeg = maxW;
    out->botElevDeg = bot;
    out->topElevDeg = top;
    out->heightDeg = top - bot;
    out->gapDeg = g;
    out->rows = R;
    out->trackCount = R;
    out->featherDeg = OVERLAY_CROSS_FEATHER_DEG * scale;
    // A5: Minimum gap guarantees ABOVE strip NEVER overlaps the picture
    out->picOverlapTopFrac = 0.0f;
    out->picOverlapBotFrac = 0.0f;
    out->picU0 = 1.0f;
    out->picU1 = 0.0f;
    out->picV0 = 1.0f;
    out->picV1 = 0.0f;
}

static void resolveBelowStrip(float S, float picBot, float minBotElev, float fontDeg,
                              float minW, float maxW, float reqOverhang,
                              float reqGap, int reqRows, float scale, int canCurve, int stripRoomCapped,
                              OverlayDanmakuZoneLayout* out) {
    float scaledOvh = clampf(reqOverhang,
                             OVERLAY_STRIP_MIN_OVERHANG_DEG,
                             OVERLAY_CROSS_MAX_OVERHANG_DEG) * scale;
    float reqW = S + 2.0f * scaledOvh;
    float W = clampf(reqW, minW, maxW);
    if (W < reqW - 0.1f) {
        out->clampMask |= stripRoomCapped ? DANMAKU_CLAMP_ROOM_WIDTH
                : (!canCurve ? DANMAKU_CLAMP_NO_CYL : 0);
    }
    int R = OVERLAY_STRIP_MIN_ROWS;
    float g = OVERLAY_STRIP_MIN_GAP_DEG * scale;
    int clamped = 0;
    fitStripRowsAndGapScaled(picBot - minBotElev, reqGap, reqRows, fontDeg, scale, &R, &g, &clamped);
    if (clamped) {
        out->clampMask |= DANMAKU_CLAMP_BOT_LIMIT;
    }

    float top = picBot - g;
    float bot = top - stripHeightDeg(R, fontDeg) * scale;
    float e = (W - S) * 0.5f;

    out->effectivePos = DANMAKU_POS_BELOW;
    out->widthDeg = W;
    out->overhangDeg = e;
    out->minWidthDeg = minW;
    out->maxWidthDeg = maxW;
    out->topElevDeg = top;
    out->botElevDeg = bot;
    out->heightDeg = top - bot;
    out->gapDeg = g;
    out->rows = R;
    out->trackCount = R;
    out->featherDeg = OVERLAY_CROSS_FEATHER_DEG * scale;
    out->picOverlapTopFrac = 0.0f;
    out->picOverlapBotFrac = 0.0f;
    out->picU0 = 1.0f;
    out->picU1 = 0.0f;
    out->picV0 = 1.0f;
    out->picV1 = 0.0f;
}

float overlayVerticalFovDeg(float hFovDeg, float heightOverWidth) {
    float h = clampf(hFovDeg, 1.0f, 170.0f);
    float ratio = heightOverWidth > 0.05f ? heightOverWidth : (9.0f / 16.0f);
    return 2.0f * atanf(tanf(degToRad(h * 0.5f)) * ratio) * (180.0f / (float)M_PI);
}

float overlayPictureVFovDeg(float hFovDeg, float heightOverWidth, float screenWidth,
                            float screenRadius, int screenCurved, float distM) {
    if (!screenCurved || screenRadius <= 1e-4f || screenWidth <= 1e-4f || distM <= 1e-4f) {
        return overlayVerticalFovDeg(hFovDeg, heightOverWidth);
    }
    float ratio = heightOverWidth > 0.05f ? heightOverWidth : (9.0f / 16.0f);
    float drawnH = screenWidth * ratio * cylinderFit(screenWidth, screenRadius);
    float v = 2.0f * atanf(0.5f * drawnH / distM) * (180.0f / (float)M_PI);
    return clampf(v, 1.0f, 170.0f);
}

int overlayShouldInitDanmakuGl(int wantEnabled, int outlineMode) {
    (void)outlineMode;
    return wantEnabled ? 1 : 0;
}

static int selectAxisBucketWithHysteresis(int needed, int curAlloc,
                                          const int* buckets, int count) {
    int maxBucket = buckets[count - 1];
    int raw = maxBucket;
    for (int i = 0; i < count; i++) {
        if (needed <= buckets[i]) {
            raw = buckets[i];
            break;
        }
    }
    if (curAlloc <= 0) {
        return raw;
    }
    // Grow immediately whenever needed exceeds current allocation so the viewport never clips.
    if (raw > curAlloc) {
        return raw;
    }
    if (raw == curAlloc) {
        return curAlloc;
    }
    // S1: Apply ~5% shrink hysteresis so jitter near a bucket boundary never thrashes swapchains.
    int chosen = curAlloc;
    for (int i = 0; i < count; i++) {
        if (buckets[i] >= curAlloc) {
            break;
        }
        int shrinkThreshold = (int)(buckets[i] * 0.95f);
        if (needed <= shrinkThreshold) {
            chosen = buckets[i];
            break;
        }
    }
    return chosen;
}

int overlaySelectDanmakuSwapchainBucket(int neededW, int neededH,
                                        int curAllocW, int curAllocH,
                                        int dragging,
                                        int* outAllocW, int* outAllocH) {
    static const int WIDTH_BUCKETS[4] = { 2048, 2560, 2816, DANMAKU_TEX_W };
    static const int HEIGHT_BUCKETS[3] = { 384, 704, DANMAKU_TEX_H };

    int nw = neededW < 256 ? 256 : (neededW > DANMAKU_TEX_W ? DANMAKU_TEX_W : neededW);
    int nh = neededH < 64 ? 64 : (neededH > DANMAKU_TEX_H ? DANMAKU_TEX_H : neededH);

    if (curAllocW > 0 && curAllocH > 0 && dragging) {
        if (outAllocW != NULL) *outAllocW = curAllocW;
        if (outAllocH != NULL) *outAllocH = curAllocH;
        return 0;
    }

    int bw = selectAxisBucketWithHysteresis(nw, curAllocW, WIDTH_BUCKETS, 4);
    int bh = selectAxisBucketWithHysteresis(nh, curAllocH, HEIGHT_BUCKETS, 3);

    if (curAllocW > 0 && curAllocH > 0 && bw == curAllocW && bh == curAllocH) {
        if (outAllocW != NULL) *outAllocW = curAllocW;
        if (outAllocH != NULL) *outAllocH = curAllocH;
        return 0;
    }
    if (outAllocW != NULL) *outAllocW = bw;
    if (outAllocH != NULL) *outAllocH = bh;
    return 1;
}

int overlayIsDanmakuBucketDragActive(int dmZoneDragActive, int screenAdjustActive,
                                     int screenGrabMode, int paletteSliderDragging,
                                     int paletteHandRowDragging, int paletteStickRowHolding) {
    return (dmZoneDragActive || screenAdjustActive || screenGrabMode != 0
            || paletteSliderDragging || paletteHandRowDragging || paletteStickRowHolding)
            ? 1 : 0;
}

void overlayDanmakuBucketInit(DanmakuBucketState* st) {
    if (st == NULL) {
        return;
    }
    memset(st, 0, sizeof(*st));
}

int overlayDanmakuBucketShouldResize(const DanmakuBucketState* st,
                                     int neededW, int neededH, int dragging,
                                     int64_t nowNs,
                                     int* outTargetW, int* outTargetH) {
    int curW = st != NULL ? st->curW : 0;
    int curH = st != NULL ? st->curH : 0;
    int tw = curW;
    int th = curH;
    int need = overlaySelectDanmakuSwapchainBucket(neededW, neededH, curW, curH, dragging,
                                                   &tw, &th);
    if (need && st != NULL && curW > 0 && curH > 0
            && st->failedTargetW > 0 && st->failedTargetH > 0
            && tw == st->failedTargetW && th == st->failedTargetH) {
        // T5: Retry a failed bucket after back-off (5 s, then 30 s, max 3 tries), never during drag
        // (overlaySelectDanmakuSwapchainBucket already returned 0 while dragging).
        int retryAllowed = (st->failCount < OVERLAY_BUCKET_RETRY_MAX_TRIES
                            && nowNs >= st->nextRetryNs) ? 1 : 0;
        if (!retryAllowed) {
            tw = curW;
            th = curH;
            need = 0;
        }
    }
    if (outTargetW != NULL) *outTargetW = tw;
    if (outTargetH != NULL) *outTargetH = th;
    return need;
}

void overlayDanmakuBucketBeginResize(DanmakuBucketState* st, int targetW, int targetH) {
    if (st == NULL) {
        return;
    }
    if (st->curW > 0 && st->curH > 0) {
        st->prevW = st->curW;
        st->prevH = st->curH;
        st->inResize = 1;
        st->inFallback = 0;
    }
    st->curW = targetW;
    st->curH = targetH;
}

void overlayDanmakuBucketOnAllocReady(DanmakuBucketState* st) {
    if (st == NULL) {
        return;
    }
    if (!st->inFallback && st->failedTargetW == st->curW && st->failedTargetH == st->curH) {
        st->failedTargetW = 0;
        st->failedTargetH = 0;
        st->failCount = 0;
        st->nextRetryNs = 0;
    }
    st->inResize = 0;
    st->inFallback = 0;
    st->prevW = 0;
    st->prevH = 0;
}

int overlayDanmakuBucketOnAllocFail(DanmakuBucketState* st, int64_t nowNs) {
    if (st == NULL) {
        return 0;
    }
    if (st->inResize && !st->inFallback && st->prevW > 0 && st->prevH > 0) {
        if (st->failedTargetW == st->curW && st->failedTargetH == st->curH) {
            st->failCount++;
        }
        else {
            st->failedTargetW = st->curW;
            st->failedTargetH = st->curH;
            st->failCount = 1;
        }
        int64_t delayNs = st->failCount <= 1
                ? OVERLAY_BUCKET_BACKOFF_1_NS
                : OVERLAY_BUCKET_BACKOFF_2_NS;
        st->nextRetryNs = nowNs + delayNs;
        st->curW = st->prevW;
        st->curH = st->prevH;
        st->inResize = 0;
        st->inFallback = 1;
        return 1;
    }
    st->glFailed = 1;
    st->inResize = 0;
    st->inFallback = 0;
    return 0;
}

int overlayResolveSubmittedDanmakuEyes(int requestedEyes, int drawnEyes) {
    if (requestedEyes <= 0 || drawnEyes != requestedEyes) {
        return 0;
    }
    return drawnEyes > 2 ? 2 : drawnEyes;
}

void overlayPosFadeInit(DanmakuPosFadeState* st) {
    if (st == NULL) return;
    memset(st, 0, sizeof(*st));
    st->alpha = 1.0f;
}

int overlayPosFadeStep(DanmakuPosFadeState* st,
                       int hasPendingSnapshot, int pendingEnabled, int pendingPosition,
                       int currentPosition, int hasActiveItems, int clearAtlasPending,
                       float dtSec) {
    if (st == NULL) {
        return 1;
    }
    // Seek/atlas clear or turning danmaku off aborts fade immediately
    if (clearAtlasPending || (hasPendingSnapshot && !pendingEnabled)) {
        st->fadingOut = 0;
        st->effFadeActive = 0;
        st->holdLayoutDuringManual = 0;
        st->recoveringManual = 0;
        st->recoveringEff = 0;
        st->alpha = 1.0f;
        return 1;
    }
    if (!st->fadingOut) {
        if (hasPendingSnapshot && pendingEnabled && pendingPosition != currentPosition
                && hasActiveItems) {
            // T3: Take over smoothly from current alpha (never snap back to 1.0 if an
            // effective-position fade or recovery ramp is already underway).
            st->fadingOut = 1;
            st->holdLayoutDuringManual = st->effFadeActive ? 1 : 0;
            st->effFadeActive = 0;
            st->recoveringManual = 0;
            st->recoveringEff = 0;
            if (dtSec > 0.0f) {
                st->alpha = clampf(st->alpha - dtSec / OVERLAY_POS_FADE_S, 0.0f, 1.0f);
                if (st->alpha <= 0.001f) {
                    st->fadingOut = 0;
                    st->holdLayoutDuringManual = 0;
                    st->alpha = 1.0f;
                    return 1;
                }
            }
            return 0;
        }
        if (st->recoveringManual) {
            if (dtSec > 0.0f) {
                st->alpha = clampf(st->alpha + dtSec / OVERLAY_POS_FADE_S, 0.0f, 1.0f);
            }
            if (st->alpha >= 0.999f) {
                st->alpha = 1.0f;
                st->recoveringManual = 0;
            }
        }
        return 1;
    }
    // T3: Flipping back to the current position mid-manual-fade cancels fade-out and ramps
    // alpha smoothly back toward 1.0 without snapping to 1.0 for a frame.
    if (hasPendingSnapshot && pendingEnabled && pendingPosition == currentPosition) {
        st->fadingOut = 0;
        st->holdLayoutDuringManual = 0;
        st->recoveringManual = 1;
        st->recoveringEff = 0;
        if (dtSec > 0.0f) {
            st->alpha = clampf(st->alpha + dtSec / OVERLAY_POS_FADE_S, 0.0f, 1.0f);
        }
        if (st->alpha >= 0.999f) {
            st->alpha = 1.0f;
            st->recoveringManual = 0;
        }
        return 1;
    }
    if (dtSec > 0.0f) {
        st->alpha = clampf(st->alpha - dtSec / OVERLAY_POS_FADE_S, 0.0f, 1.0f);
    }
    if (st->alpha <= 0.001f) {
        st->fadingOut = 0;
        st->holdLayoutDuringManual = 0;
        st->recoveringManual = 0;
        st->alpha = 1.0f;
        return 1;
    }
    return 0;
}

void overlayPosFadeSyncEffective(DanmakuPosFadeState* st, int effectivePos) {
    if (st == NULL) {
        return;
    }
    st->hasCommittedEffPos = 1;
    st->committedEffPos = effectivePos;
    st->effFadeActive = 0;
    st->recoveringEff = 0;
    st->holdLayoutDuringManual = 0;
    if (!st->fadingOut && !st->recoveringManual) {
        st->alpha = 1.0f;
    }
}

int overlayPosFadeStepEffective(DanmakuPosFadeState* st,
                                int resolvedEffectivePos, int hasActiveItems,
                                int clearAtlasPending, int enabled, float dtSec) {
    if (st == NULL) {
        return 0;
    }
    if (st->fadingOut) {
        // Manual position-switch fade is driving alpha & holding the snapshot; also keep
        // holding the previous layout if a resize fallback occurred before or during it.
        if (st->holdLayoutDuringManual
                || (st->hasCommittedEffPos && resolvedEffectivePos != st->committedEffPos)) {
            st->holdLayoutDuringManual = 1;
            return 1;
        }
        return 0;
    }
    if (clearAtlasPending || !enabled || !st->hasCommittedEffPos) {
        st->hasCommittedEffPos = 1;
        st->committedEffPos = resolvedEffectivePos;
        st->effFadeActive = 0;
        st->recoveringEff = 0;
        st->holdLayoutDuringManual = 0;
        if (!st->recoveringManual) {
            st->alpha = 1.0f;
        }
        return 0;
    }
    if (resolvedEffectivePos == st->committedEffPos) {
        // T3: Returned to committed position mid-fade -> ramp alpha smoothly back toward 1.0
        // (never snap alpha straight to 1.0 on a single frame!).
        if (st->effFadeActive) {
            st->effFadeActive = 0;
            st->recoveringEff = 1;
        }
        if (st->recoveringEff) {
            if (dtSec > 0.0f) {
                st->alpha = clampf(st->alpha + dtSec / OVERLAY_POS_FADE_S, 0.0f, 1.0f);
            }
            if (st->alpha >= 0.999f) {
                st->alpha = 1.0f;
                st->recoveringEff = 0;
            }
        }
        return 0;
    }
    if (!st->effFadeActive) {
        if (!hasActiveItems) {
            st->committedEffPos = resolvedEffectivePos;
            st->recoveringEff = 0;
            if (!st->recoveringManual) {
                st->alpha = 1.0f;
            }
            return 0;
        }
        // Start from current alpha (never snap to 1.0 if a recovery ramp was in progress).
        st->effFadeActive = 1;
        st->recoveringEff = 0;
        st->recoveringManual = 0;
    }
    if (dtSec > 0.0f) {
        st->alpha = clampf(st->alpha - dtSec / OVERLAY_POS_FADE_S, 0.0f, 1.0f);
    }
    if (st->alpha <= 0.001f) {
        st->effFadeActive = 0;
        st->recoveringEff = 0;
        st->committedEffPos = resolvedEffectivePos;
        st->alpha = 1.0f;
        return 0;
    }
    return 1;
}

void overlayPublishDanmakuLayout(const OverlayDanmakuZoneLayout* resolvedLayout,
                                 const OverlayDanmakuZoneLayout* heldLayout,
                                 int useHeldLayout, int hasHeldLayout,
                                 const OverlayDepthLayers* depth,
                                 OverlayDanmakuZoneLayout* outPublished) {
    if (resolvedLayout == NULL || outPublished == NULL) {
        return;
    }
    const OverlayDanmakuZoneLayout* src = (useHeldLayout && hasHeldLayout && heldLayout != NULL)
            ? heldLayout : resolvedLayout;
    *outPublished = *src;
    outPublished->clampMask &= ~(DANMAKU_CLAMP_DIST | DANMAKU_CLAMP_INSIDE);
    if (depth != NULL) {
        if (depth->clampedByDist) {
            outPublished->clampMask |= DANMAKU_CLAMP_DIST;
        }
        if (depth->clampedByInside) {
            outPublished->clampMask |= DANMAKU_CLAMP_INSIDE;
        }
    }
}

void overlayStripSideInit(DanmakuStripSideState* st) {
    if (st == NULL) {
        return;
    }
    memset(st, 0, sizeof(*st));
}

static float wrapAngleDeg180(float deg) {
    while (deg > 180.0f) deg -= 360.0f;
    while (deg <= -180.0f) deg += 360.0f;
    return deg;
}

static float surroundEffectiveRadiusM(const OverlayDanmakuZoneLayout* layout, float screenDistM) {
    if (layout != NULL && layout->surroundManual && layout->surroundRadiusM > 0.1f) {
        return clampf(layout->surroundRadiusM,
                      OVERLAY_SURROUND_DRAG_MIN_RADIUS_M,
                      OVERLAY_SURROUND_DRAG_MAX_RADIUS_M);
    }
    return overlaySurroundRadiusM(screenDistM);
}

static float surroundEffectiveYawRad(Vec3 anchorPos, XrPosef screenPose,
                                     const OverlayDanmakuZoneLayout* layout) {
    float dx = screenPose.position.x - anchorPos.x;
    float dz = screenPose.position.z - anchorPos.z;
    float screenYaw = (dx * dx + dz * dz > 1e-6f)
            ? atan2f(-dx, -dz) : screenPoseYaw(screenPose.orientation);
    if (layout != NULL && layout->surroundManual) {
        return screenYaw + degToRad(wrapAngleDeg180(layout->surroundAzOffsetDeg));
    }
    return screenYaw;
}

static XrQuaternionf surroundBandOrientation(float bandYawRad, float centerElevRad) {
    Vec3 worldUp = { 0.0f, 1.0f, 0.0f };
    Vec3 localRight = { 1.0f, 0.0f, 0.0f };
    XrQuaternionf yawQ = axisAngleQuat(worldUp, bandYawRad);
    return quatNorm(quatMul(yawQ, axisAngleQuat(localRight, centerElevRad)));
}

static float smoothstep01(float edge0, float edge1, float x) {
    if (edge1 <= edge0) {
        return x >= edge1 ? 1.0f : 0.0f;
    }
    float t = clampf((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// How far into the pole blend a direction pitched |sin| = absSin is: 0 up to
// OVERLAY_SURROUND_POLE_BLEND_FROM_DEG of pitch, 1 at OVERLAY_SURROUND_POLE_BLEND_TO_DEG
static float surroundPoleWeight(float absSin) {
    float pitchDeg = radToDeg(asinf(clampf(absSin, 0.0f, 1.0f)));
    return smoothstep01(OVERLAY_SURROUND_POLE_BLEND_FROM_DEG, OVERLAY_SURROUND_POLE_BLEND_TO_DEG,
                        pitchDeg);
}

// The head's heading on the ground, unit (x, z); 0 when degenerate. The forward vector's
// azimuth, signed by the up vector's height so it carries on the same way past straight up or
// down (pitched past 90 the forward vector points back over the head): exact for any roll.
// Near the pole, where that azimuth is lost, the up vector's azimuth, signed by which way the
// head looks (looking down the top of the head points where it faced, looking up away from it),
// which goes through the pole without a step; roll leaks in only there.
// The orientation as a unit quaternion; 0 with none (all zero, as an unset pose reads) or a
// broken one, which has no heading
static int surroundUnitHeadOri(XrQuaternionf* q) {
    float qn = q->w * q->w + q->x * q->x + q->y * q->y + q->z * q->z;
    if (!(qn > 1e-6f) || !isfinite(qn)) {
        return 0;
    }
    float qs = 1.0f / sqrtf(qn);
    q->w *= qs;
    q->x *= qs;
    q->y *= qs;
    q->z *= qs;
    return 1;
}

static int surroundHeadHeading(XrQuaternionf headOri, float* outX, float* outZ) {
    if (!surroundUnitHeadOri(&headOri)) {
        return 0;
    }
    Vec3 f = quatRotate(headOri, (Vec3){ 0.0f, 0.0f, -1.0f });
    Vec3 u = quatRotate(headOri, (Vec3){ 0.0f, 1.0f, 0.0f });
    float fh = sqrtf(f.x * f.x + f.z * f.z);
    float uh = sqrtf(u.x * u.x + u.z * u.z);
    float w = surroundPoleWeight(fabsf(f.y));
    float su = u.y >= 0.0f ? 1.0f : -1.0f;
    float sf = f.y <= 0.0f ? 1.0f : -1.0f;
    float x = 0.0f, z = 0.0f;
    if (fh > 1e-6f) {
        x += (1.0f - w) * su * f.x / fh;
        z += (1.0f - w) * su * f.z / fh;
    }
    if (uh > 1e-6f) {
        x += w * sf * u.x / uh;
        z += w * sf * u.z / uh;
    }
    float len = sqrtf(x * x + z * z);
    if (len < 1e-3f) {
        return 0;
    }
    *outX = x / len;
    *outZ = z / len;
    return 1;
}

static float surroundYawDeadband(float yaw, float prevYawRad, int prevValid) {
    if (prevValid) {
        float diff = yaw - prevYawRad;
        while (diff > (float)M_PI) diff -= 2.0f * (float)M_PI;
        while (diff <= -(float)M_PI) diff += 2.0f * (float)M_PI;
        if (fabsf(diff) < degToRad(OVERLAY_SURROUND_HEAD_YAW_DEADBAND_DEG)) {
            return prevYawRad;
        }
    }
    return yaw;
}

float overlaySurroundStepHeadYaw(XrQuaternionf headOri, float prevYawRad, int prevValid,
                                 int* outValid) {
    float hx = 0.0f, hz = 0.0f;
    if (!surroundHeadHeading(headOri, &hx, &hz)) {
        if (outValid != NULL) *outValid = prevValid ? 1 : 0;
        return prevValid ? prevYawRad : 0.0f;
    }
    if (outValid != NULL) *outValid = 1;
    return surroundYawDeadband(atan2f(-hx, -hz), prevYawRad, prevValid);
}

float overlaySurroundStepLevelYaw(XrQuaternionf headOri, Vec3 headPos, Vec3 anchorPos,
                                  const OverlayDanmakuZoneLayout* layout, float screenDistM,
                                  float prevYawRad, int prevValid, int* outValid) {
    float hx = 0.0f, hz = 0.0f;
    if (!surroundHeadHeading(headOri, &hx, &hz)) {
        if (outValid != NULL) *outValid = prevValid ? 1 : 0;
        return prevValid ? prevYawRad : 0.0f;
    }
    if (outValid != NULL) *outValid = 1;
    float heading = atan2f(-hx, -hz);
    float psi = heading;
    Vec3 o = vecSub(headPos, anchorPos);
    float e = layout != NULL
            ? degToRad(clampf(0.5f * (layout->topElevDeg + layout->botElevDeg), -80.0f, 80.0f))
            : 0.0f;
    float r = surroundEffectiveRadiusM(layout, screenDistM);
    surroundUnitHeadOri(&headOri);
    Vec3 f = quatRotate(headOri, (Vec3){ 0.0f, 0.0f, -1.0f });
    float wPole = surroundPoleWeight(fabsf(f.y));
    float wOff = (r > 0.1f && isfinite(o.x) && isfinite(o.y) && isfinite(o.z))
            ? 1.0f - smoothstep01(OVERLAY_SURROUND_LEVEL_OFFSET_FADE_FROM,
                                  OVERLAY_SURROUND_LEVEL_OFFSET_FADE_TO, sqrtf(vecDot(o, o)) / r)
            : 0.0f;
    if (layout != NULL && wOff > 0.0f && wPole < 1.0f && vecDot(o, o) > 1e-8f) {
        // The band is the great circle about the anchor whose normal is n(psi) = yaw(psi) *
        // pitch(e) * +Y. Where it crosses the gaze's column (the vertical plane through the eye
        // along the heading, normal rh) at P, its tangent T = n x (P - A) looks level iff T is
        // in the plane of the sight line d = P - E and rh: n . ((P - A) x (d x rh)) = 0. A few
        // damped Newton steps on psi from the heading (exact with the eye at the anchor), P
        // re-found after each; damped where the band is nearly flat (e -> 0) and psi barely
        // tilts it, and kept within OVERLAY_SURROUND_LEVEL_MAX_DEG of the heading. Only the
        // crossing ahead counts, and the correction fades out as it leaves the view (50 to 80
        // deg from the gaze), so psi is continuous wherever the head turns.
        Vec3 rh = { -hz, 0.0f, hx };
        Vec3 hv = { hx, 0.0f, hz };
        float wView = 0.0f;
        float se = sinf(e), ce = cosf(e);
        float maxDev = degToRad(OVERLAY_SURROUND_LEVEL_MAX_DEG);
        for (int it = 0; it < OVERLAY_SURROUND_LEVEL_ITERS; it++) {
            float sp = sinf(psi), cp = cosf(psi);
            Vec3 a1 = { -ce * sp, se, -ce * cp };
            Vec3 a2 = { cp, 0.0f, -sp };
            float al = vecDot(a1, rh), be = vecDot(a2, rh);
            float rho = sqrtf(al * al + be * be);
            float k = vecDot(o, rh) / r;
            if (rho < 1e-4f || fabsf(k) >= rho) {
                break;
            }
            float th0 = atan2f(be, al);
            float dth = acosf(k / rho);
            Vec3 best = { 0.0f, 0.0f, 0.0f };
            float bestCos = -2.0f;
            for (int sgn = -1; sgn <= 1; sgn += 2) {
                float th = th0 + (float)sgn * dth;
                float ct = cosf(th), st = sinf(th);
                Vec3 pa = { r * (ct * a1.x + st * a2.x), r * (ct * a1.y + st * a2.y),
                            r * (ct * a1.z + st * a2.z) };
                Vec3 d = vecSub(pa, o);
                float dl = sqrtf(vecDot(d, d));
                float c = dl > 1e-6f ? vecDot(d, f) / dl : -2.0f;
                if (vecDot(d, hv) > 0.0f && c > bestCos) {
                    bestCos = c;
                    best = pa;
                }
            }
            if (bestCos <= -1.5f) {
                break;
            }
            if (it == 0) {
                wView = smoothstep01(cosf(degToRad(OVERLAY_SURROUND_LEVEL_FADE_TO_DEG)),
                                     cosf(degToRad(OVERLAY_SURROUND_LEVEL_FADE_FROM_DEG)), bestCos);
                if (wView <= 0.0f) {
                    break;
                }
            }
            Vec3 d = vecSub(best, o);
            Vec3 w = vecCross(best, vecCross(d, rh));
            float wl = sqrtf(vecDot(w, w));
            if (!(wl > 1e-8f)) {
                break;
            }
            float g = se * (w.x * sp + w.z * cp) + ce * w.y;
            float gd = se * (w.x * cp - w.z * sp);
            float lam = OVERLAY_SURROUND_LEVEL_DAMP * wl;
            float step = -g * gd / (gd * gd + lam * lam);
            float next = psi + step;
            float dev = next - heading;
            while (dev > (float)M_PI) dev -= 2.0f * (float)M_PI;
            while (dev <= -(float)M_PI) dev += 2.0f * (float)M_PI;
            psi = heading + clampf(dev, -maxDev, maxDev);
            if (fabsf(step) < 1e-5f) {
                break;
            }
        }
        // Near straight up / down the heading itself blends away; levelling goes with it
        float dev = psi - heading;
        while (dev > (float)M_PI) dev -= 2.0f * (float)M_PI;
        while (dev <= -(float)M_PI) dev += 2.0f * (float)M_PI;
        psi = heading + (1.0f - wPole) * wView * wOff * dev;
    }
    return surroundYawDeadband(psi, prevYawRad, prevValid);
}

float overlaySurroundMidlineBandAngleDeg(float centerElevDeg, float azRelDeg) {
    float e = degToRad(clampf(centerElevDeg, -89.0f, 89.0f));
    float d = degToRad(azRelDeg);
    float th = radToDeg(atan2f(sinf(d) * cosf(e), cosf(d)));
    // atan2 returns the principal turn; the midline map keeps the quadrant of azRel, so the
    // unwrapped angle is within 90 deg of azRelDeg.
    return th + 360.0f * floorf((azRelDeg - th) / 360.0f + 0.5f);
}

float overlaySurroundBandAngleForAzimuth(float centerElevDeg, float phiDeg, float azRelDeg) {
    // Band point (theta, phi) in frame B: (-sin t cos p, sin p, -cos t cos p) pitched by e has
    // azimuth d with  cos d * sin t - sin d * cos e * cos t = -sin d * tan p * sin e,
    // i.e. R sin(t + g) = C with g = atan2(-sin d cos e, cos d); principal branch t = -g + asin(C/R).
    float e = degToRad(clampf(centerElevDeg, -89.0f, 89.0f));
    float p = degToRad(clampf(phiDeg, -45.0f, 45.0f));
    float d = degToRad(azRelDeg);
    float A = cosf(d);
    float B = -sinf(d) * cosf(e);
    float C = -sinf(d) * tanf(p) * sinf(e);
    float R = sqrtf(A * A + B * B);
    float corr = R > 1e-6f ? asinf(clampf(C / R, -1.0f, 1.0f)) : 0.0f;
    return overlaySurroundMidlineBandAngleDeg(centerElevDeg, azRelDeg) + radToDeg(corr);
}

void overlaySurroundBandPointWorld(float centerElevDeg, float thetaDeg, float phiDeg,
                                   float* outAzRelDeg, float* outElevDeg) {
    float e = degToRad(clampf(centerElevDeg, -89.0f, 89.0f));
    float t = degToRad(thetaDeg);
    float p = degToRad(phiDeg);
    float ce = cosf(e), se = sinf(e);
    float ct = cosf(t), st = sinf(t);
    float cp = cosf(p), sp = sinf(p);
    float x = -st * cp;
    float y = sp * ce + ct * cp * se;
    float z = sp * se - ct * cp * ce;
    if (outAzRelDeg != NULL) {
        float az = radToDeg(atan2f(-x, -z));
        // Same turn as thetaDeg (the band is a continuous curve through every azimuth).
        *outAzRelDeg = az + 360.0f * floorf((thetaDeg - az) / 360.0f + 0.5f);
    }
    if (outElevDeg != NULL) {
        *outElevDeg = radToDeg(atan2f(y, sqrtf(x * x + z * z)));
    }
}

float overlaySurroundLaneCompression(float topElevDeg, float botElevDeg) {
    float outer = fmaxf(fabsf(topElevDeg), fabsf(botElevDeg));
    float halfH = 0.5f * fabsf(topElevDeg - botElevDeg);
    float k = cosf(degToRad(clampf(outer, 0.0f, 89.0f))) / cosf(degToRad(clampf(halfH, 0.0f, 45.0f)));
    return clampf(k, 0.05f, 1.0f);
}

static void shiftEdgeProfileElev(OverlaySurroundEdgeProfile* prof, float deltaDeg) {
    if (prof == NULL || fabsf(deltaDeg) <= 1e-4f) {
        return;
    }
    for (int i = 0; i < prof->count && i < OVERLAY_SURROUND_EDGE_SAMPLES; i++) {
        prof->worldElevDeg[i] = clampf(prof->worldElevDeg[i] + deltaDeg, -89.0f, 89.0f);
    }
}

static float minEdgeProfileElev(const OverlaySurroundEdgeProfile* prof, float fallbackDeg) {
    if (prof == NULL || prof->count <= 0) {
        return fallbackDeg;
    }
    float m = prof->worldElevDeg[0];
    for (int i = 1; i < prof->count && i < OVERLAY_SURROUND_EDGE_SAMPLES; i++) {
        if (prof->worldElevDeg[i] < m) {
            m = prof->worldElevDeg[i];
        }
    }
    return m;
}

static void buildSyntheticSurroundEdgeProfiles(float S, float V, float elevDeg, float pitchDeg,
                                               float screenDistM, int screenCurved, float screenRadius,
                                               int hasStackRel, float stackBotRelDeg,
                                               OverlaySurroundEdgeProfile* outScreenProf,
                                               OverlaySurroundEdgeProfile* outStackProf) {
    float d = screenDistM > 0.25f ? screenDistM : SCREEN_DIST_DEFAULT_M;
    float elevRad = degToRad(clampf(elevDeg, -85.0f, 85.0f));
    float pitchRad = degToRad(clampf(pitchDeg, -85.0f, 85.0f));
    Vec3 anchor = { 0.0f, 0.0f, 0.0f };
    XrPosef sp;
    // Screen plane pitch convention: 0 = vertical, -elev = facing viewer (top closer -> +X rot by -pitchRad).
    sp.orientation = axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, -pitchRad);
    sp.position.x = 0.0f;
    sp.position.y = d * sinf(elevRad);
    sp.position.z = -d * cosf(elevRad);

    float tanHalfS = tanf(degToRad(S * 0.5f));
    float tanHalfV = tanf(degToRad(V * 0.5f));
    float aspectHOverW = tanHalfS > 1e-4f ? (tanHalfV / tanHalfS) : (9.0f / 16.0f);
    int effCurved = (screenCurved && screenRadius > 1e-4f) ? 1 : 0;
    float sw, sh;
    if (effCurved) {
        float curve = clampf(d / screenRadius, SCREEN_CURVE_EPS, 1.0f);
        sw = screenCurvedArcWidth(S, d, curve);
        // V is the picture's height as drawn (overlayPictureVFovDeg: the arc's width over the
        // aspect, cut down by the cylinder fit), not the flat formula's: the screen it was drawn
        // from is that height over the fit (the tan ratio is the flat formula's aspect only)
        float fit = cylinderFit(sw, screenRadius);
        sh = fit > 1e-4f ? 2.0f * d * tanHalfV / fit : sw * aspectHOverW;
    }
    else {
        sw = 2.0f * d * tanHalfS;
        sh = 2.0f * d * tanHalfV;
    }
    if (outScreenProf != NULL) {
        overlayComputeScreenBottomEdgeProfile(anchor, sp, sw, sh,
                                              effCurved ? screenRadius : 0.0f, effCurved,
                                              outScreenProf);
    }
    if (outStackProf != NULL && hasStackRel) {
        overlayComputeUnderScreenStackBottomEdgeProfile(anchor, sp, sw,
                                                        effCurved ? screenRadius : 0.0f, effCurved,
                                                        d, stackBotRelDeg, outStackProf);
    }
}

void overlayResolveDanmakuZone(const OverlayDanmakuZoneConfig* cfg,
                               OverlayDanmakuZoneLayout* out) {
    overlayResolveDanmakuZoneWithSideLatch(cfg, NULL, out);
}

void overlayResolveDanmakuZoneWithSideLatch(const OverlayDanmakuZoneConfig* cfg,
                                            DanmakuStripSideState* sideState,
                                            OverlayDanmakuZoneLayout* out) {
    if (cfg == NULL || out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));

    float S = clampf(cfg->screenFovDeg, SCREEN_DIST_FOV_MIN_DEG, SCREEN_DIST_FOV_MAX_DEG);
    float V = cfg->screenVFovDeg > 2.0f ? cfg->screenVFovDeg
            : overlayVerticalFovDeg(S, 9.0f / 16.0f);
    float fontDeg = cfg->fontDeg > 0.5f ? cfg->fontDeg : 1.4f;
    float pitch = fontDeg * OVERLAY_TRACK_PITCH_RATIO;
    // A6: Zone top/bottom angles stay screen-relative (the strip is attached to the screen's
    // top/bottom edge in screenPose's own plane orientation, facing the viewer like the screen),
    // while "does it fit" uses world elevation limits (+55 deg above / -50 deg below).
    float picTop = V * 0.5f;
    float picBot = -V * 0.5f;
    float elev = clampf(cfg->screenCenterElevDeg, -85.0f, 85.0f);
    float pitchDeg = cfg->hasScreenPitch ? clampf(cfg->screenPitchDeg, -85.0f, 85.0f) : -elev;
    float maxTopRel = computeScreenPlaneRelLimitDeg(elev, pitchDeg, OVERLAY_ABOVE_MAX_TOP_DEG, 1);
    float minBotRel = computeScreenPlaneRelLimitDeg(elev, pitchDeg, OVERLAY_BELOW_MIN_BOT_DEG, 0);

    // C4: ABOVE/BELOW strips scale angular dimensions by 3.0 / screenDistM so they keep
    // their exact physical size relative to the screen during a distance push (receding with it),
    // and keep position during a size change (screenDistM constant). Equals 1.0 at 3.0 m.
    float stripScale = overlayStripDistanceScale(cfg->screenDistM);

    // B7 (§6.13): Cylinder layers remain available in 3D rooms; room wall width cap applies
    // only to widened ABOVE/BELOW strip ends, never collapsing CROSS to 60 deg / INSIDE.
    int canCurve = cfg->cylinderSupported ? 1 : 0;
    float baseMaxW = canCurve ? OVERLAY_ZONE_MAX_WIDTH_DEG : OVERLAY_ZONE_NO_CYL_MAX_WIDTH_DEG;
    float roomCap = cfg->roomMaxWidthDeg > 1.0f ? cfg->roomMaxWidthDeg : OVERLAY_ZONE_NO_CYL_MAX_WIDTH_DEG;
    float stripAbsMaxW = baseMaxW;
    int stripRoomCapped = 0;
    if (cfg->roomOn && roomCap < stripAbsMaxW) {
        stripAbsMaxW = roomCap;
        stripRoomCapped = 1;
    }
    float maxStripW = S + 2.0f * (OVERLAY_CROSS_MAX_OVERHANG_DEG * stripScale);
    if (maxStripW > stripAbsMaxW) {
        maxStripW = stripAbsMaxW;
    }
    if (maxStripW < S) {
        maxStripW = S;
    }
    float minStripW = S + 2.0f * (OVERLAY_STRIP_MIN_OVERHANG_DEG * stripScale);
    if (minStripW > maxStripW) {
        minStripW = maxStripW;
    }

    int pos = cfg->requestedPos;
    if (pos < DANMAKU_POS_CROSS || pos > DANMAKU_POS_SURROUND) {
        pos = DANMAKU_POS_ABOVE;
    }

    // An automatic band keeps at least OVERLAY_SURROUND_RADIUS_MIN_M, so in front of a screen nearer
    // than RADIUS_MIN + SCREEN_MARGIN (1.2 m) it would sit less than the margin in front of the
    // picture, and behind it below 0.8 m. There the comments take the strip above the screen (with
    // the usual ABOVE -> BELOW side fallback), flagged DANMAKU_CLAMP_SURROUND_NEAR so the strip is
    // not dragged into the ABOVE settings; the request stays SURROUND, so the band comes back once
    // the screen is pushed past 1.2 m. A band the user placed keeps its own radius. The renderer
    // supplies the latched state from where the screen was put (hasScreenNear: below 1.10 m in,
    // 1.2 m out, never the head's sway); without it the reading is the stateless one at 1.2 m.
    int surroundNear = 0;
    int screenNear = cfg->hasScreenNear ? (cfg->screenNear != 0)
                                        : overlaySurroundAutoTooNear(cfg->screenDistM);
    if (pos == DANMAKU_POS_SURROUND && !cfg->surroundManual && screenNear) {
        pos = DANMAKU_POS_ABOVE;
        surroundNear = 1;
    }

    if (pos == DANMAKU_POS_SURROUND) {
        int r = cfg->requestedRows;
        if (r < OVERLAY_STRIP_MIN_ROWS) r = OVERLAY_STRIP_MIN_ROWS;
        if (r > OVERLAY_STRIP_MAX_ROWS) r = OVERLAY_STRIP_MAX_ROWS;
        int effRows = r;
        float centerElev = 0.0f, topElev = 0.0f, botElev = 0.0f;
        int surroundClamp = 0;
        if (cfg->surroundManual) {
            float h = stripHeightDeg(r, fontDeg);
            centerElev = clampf(cfg->surroundElevDeg,
                                OVERLAY_SURROUND_DRAG_MIN_ELEV_DEG,
                                OVERLAY_SURROUND_DRAG_MAX_ELEV_DEG);
            topElev = centerElev + h * 0.5f;
            botElev = centerElev - h * 0.5f;
            out->surroundManual = 1;
            out->surroundAzOffsetDeg = wrapAngleDeg180(cfg->surroundAzOffsetDeg);
            out->surroundRadiusM = clampf(
                    cfg->surroundRadiusM > 0.1f ? cfg->surroundRadiusM : overlaySurroundRadiusM(cfg->screenDistM),
                    OVERLAY_SURROUND_DRAG_MIN_RADIUS_M,
                    OVERLAY_SURROUND_DRAG_MAX_RADIUS_M);
        }
        else {
            OverlaySurroundEdgeProfile scrProf;
            OverlaySurroundEdgeProfile stackProf;
            memset(&scrProf, 0, sizeof(scrProf));
            memset(&stackProf, 0, sizeof(stackProf));
            int hasStack = 0;

            float computedPicBotWorld = computeScreenPlanePointWorldElevDeg(elev, pitchDeg, picBot);
            float scrBotElev = cfg->hasScreenBotWorldElev
                    ? cfg->screenBotWorldElevDeg : computedPicBotWorld;

            int needSynthScr = !cfg->hasScreenBotProfile || cfg->screenBotProfile.count <= 0;
            int needSynthStack = 0;
            float stackBotRel = picBot;
            if (cfg->hasUnderScreenStackBotProfile && cfg->underScreenStackBotProfile.count > 0) {
                stackProf = cfg->underScreenStackBotProfile;
                hasStack = 1;
            }
            else if (cfg->hasUnderScreenStackBotWorldElev || cfg->belowTopOffsetDeg > 1e-4f) {
                hasStack = 1;
                needSynthStack = 1;
                if (cfg->belowTopOffsetDeg > 1e-4f) {
                    float subBotRel = picBot - cfg->belowTopOffsetDeg;
                    float barBotRel = overlayComputeControlBarBottomRelDeg(
                            0, DANMAKU_POS_SURROUND, 0.0f, 1, subBotRel, S, V, 1.0f);
                    stackBotRel = barBotRel < subBotRel ? barBotRel : subBotRel;
                }
                else {
                    stackBotRel = computeScreenPlaneRelLimitDeg(
                            elev, pitchDeg, cfg->underScreenStackBotWorldElevDeg, 0);
                }
            }

            if (needSynthScr || needSynthStack) {
                buildSyntheticSurroundEdgeProfiles(
                        S, V, elev, pitchDeg, cfg->screenDistM,
                        cfg->screenCurved, cfg->screenRadius,
                        needSynthStack, stackBotRel,
                        needSynthScr ? &scrProf : NULL,
                        needSynthStack ? &stackProf : NULL);
            }
            if (!needSynthScr) {
                scrProf = cfg->screenBotProfile;
            }
            else if (cfg->hasScreenBotWorldElev) {
                float synthMin = minEdgeProfileElev(&scrProf, scrBotElev);
                shiftEdgeProfileElev(&scrProf, scrBotElev - synthMin);
            }
            if (needSynthStack) {
                if (cfg->hasUnderScreenStackBotWorldElev) {
                    float stackSynthMin = minEdgeProfileElev(&stackProf, cfg->underScreenStackBotWorldElevDeg);
                    shiftEdgeProfileElev(&stackProf, cfg->underScreenStackBotWorldElevDeg - stackSynthMin);
                }
                else if (cfg->hasScreenBotWorldElev) {
                    // Preserve any custom screenBotWorldElev offset relative to the synthetic screen.
                    float computedStackBotWorld = computeScreenPlanePointWorldElevDeg(
                            elev, pitchDeg, stackBotRel);
                    float extraDrop = computedPicBotWorld - computedStackBotWorld;
                    if (extraDrop < 0.0f) extraDrop = 0.0f;
                    float targetStackMin = scrBotElev - extraDrop;
                    float stackSynthMin = minEdgeProfileElev(&stackProf, targetStackMin);
                    shiftEdgeProfileElev(&stackProf, targetStackMin - stackSynthMin);
                }
            }

            overlayComputeSurroundVerticalBoundsFromProfiles(
                    &scrProf, hasStack ? &stackProf : NULL,
                    r, fontDeg, &effRows,
                    &centerElev, &topElev, &botElev);
            surroundClamp = (effRows < r || centerElev <= OVERLAY_SURROUND_MIN_CENTER_DEG + 1e-3f)
                    ? DANMAKU_CLAMP_BOT_LIMIT : 0;
            out->surroundManual = 0;
            out->surroundAzOffsetDeg = 0.0f;
            out->surroundRadiusM = overlaySurroundRadiusM(cfg->screenDistM);
        }
        out->effectivePos = DANMAKU_POS_SURROUND;
        out->clampMask = surroundClamp;
        out->widthDeg = OVERLAY_SURROUND_SPAN_DEG;
        out->overhangDeg = 0.0f;
        out->minWidthDeg = OVERLAY_SURROUND_SPAN_DEG;
        out->maxWidthDeg = OVERLAY_SURROUND_SPAN_DEG;
        out->topElevDeg = topElev;
        out->botElevDeg = botElev;
        out->heightDeg = topElev - botElev;
        out->gapDeg = 0.0f;
        out->rows = effRows;
        out->trackCount = effRows;
        out->featherDeg = OVERLAY_SURROUND_FEATHER_DEG;
        out->picOverlapTopFrac = 0.0f;
        out->picOverlapBotFrac = 0.0f;
        out->picU0 = 1.0f;
        out->picU1 = 0.0f;
        out->picV0 = 1.0f;
        out->picV1 = 0.0f;
        out->isViewerCylinder = canCurve ? 1 : 0;

        int texW = DANMAKU_TEX_W;
        float paddedH = out->heightDeg + OVERLAY_ZONE_TEX_MARGIN_DEG;
        out->texMarginV = (OVERLAY_ZONE_TEX_MARGIN_DEG * 0.5f) / paddedH;
        float density = (float)texW / OVERLAY_SURROUND_SPAN_DEG;
        int texH = (int)roundf(density * paddedH);
        if (texH < 64) texH = 64;
        if (texH > DANMAKU_TEX_H) texH = DANMAKU_TEX_H;
        texH = (texH + 3) & ~3;
        if (texH > DANMAKU_TEX_H) texH = DANMAKU_TEX_H;
        out->texW = texW;
        out->texH = texH;
        return;
    }

    // §6.13: CROSS needs at least S + 8 deg. On flat-only headsets (max 60 deg) where
    // S + 8 > 60 deg, fall back to INSIDE display with DANMAKU_CLAMP_NO_CYL.
    if (pos == DANMAKU_POS_CROSS
            && (!canCurve && (S + 2.0f * OVERLAY_CROSS_MIN_OVERHANG_DEG > baseMaxW + 1e-3f))) {
        pos = DANMAKU_POS_INSIDE;
        out->clampMask |= DANMAKU_CLAMP_NO_CYL;
    }

    if (pos == DANMAKU_POS_INSIDE || pos == DANMAKU_POS_CROSS) {
        float W = S;
        float minW = S;
        float maxW = S;
        if (pos == DANMAKU_POS_CROSS) {
            minW = S + 2.0f * OVERLAY_CROSS_MIN_OVERHANG_DEG;
            maxW = S + 2.0f * OVERLAY_CROSS_MAX_OVERHANG_DEG;
            if (maxW > baseMaxW) {
                maxW = baseMaxW;
            }
            if (maxW < minW) {
                maxW = minW;
            }
            float reqW = S + 2.0f * clampf(cfg->requestedOverhangDeg,
                                           OVERLAY_CROSS_MIN_OVERHANG_DEG,
                                           OVERLAY_CROSS_MAX_OVERHANG_DEG);
            W = clampf(reqW, minW, maxW);
            if (W < reqW - 0.1f && !canCurve) {
                out->clampMask |= DANMAKU_CLAMP_NO_CYL;
            }
        }
        float e = (W - S) * 0.5f;

        // Shared area vertical span (top track <= +18 deg, bottom avoids 6.5 deg subtitle band)
        float maxNonSub = V - OVERLAY_SUBTITLE_SAFE_DEG;
        if (maxNonSub < pitch + OVERLAY_STRIP_PAD_DEG) {
            maxNonSub = pitch + OVERLAY_STRIP_PAD_DEG;
        }
        float areaSpan = maxNonSub;
        if (cfg->area == 2 /* QUARTER */) {
            areaSpan = V * 0.25f;
            if (areaSpan > maxNonSub) areaSpan = maxNonSub;
        }
        else if (cfg->area == 1 /* HALF */) {
            areaSpan = V * 0.50f;
            if (areaSpan > maxNonSub) areaSpan = maxNonSub;
        }
        if (areaSpan < pitch + OVERLAY_STRIP_PAD_DEG) {
            areaSpan = pitch + OVERLAY_STRIP_PAD_DEG;
        }

        float top = picTop < OVERLAY_CROSS_MAX_TOP_DEG ? picTop : OVERLAY_CROSS_MAX_TOP_DEG;
        float bot = picTop - areaSpan;
        if (top - bot < pitch + OVERLAY_STRIP_PAD_DEG) {
            bot = top - (pitch + OVERLAY_STRIP_PAD_DEG);
        }
        float zoneH = top - bot;
        int tracks = computeTrackCountFromDeg(zoneH, fontDeg);

        out->effectivePos = pos;
        out->widthDeg = W;
        out->overhangDeg = e;
        out->minWidthDeg = minW;
        out->maxWidthDeg = maxW;
        out->topElevDeg = top;
        out->botElevDeg = bot;
        out->heightDeg = zoneH;
        out->gapDeg = 0.0f;
        out->rows = tracks;
        out->trackCount = tracks;
        out->featherDeg = pos == DANMAKU_POS_INSIDE ? OVERLAY_EDGE_FEATHER_DEG
                : OVERLAY_CROSS_FEATHER_DEG;

        out->picOverlapTopFrac = clampf((picTop - top) / V, 0.0f, 1.0f);
        out->picOverlapBotFrac = clampf((picTop - bot) / V, out->picOverlapTopFrac, 1.0f);
        out->picU0 = e / W;
        out->picU1 = (e + S) / W;
        out->picV0 = 0.0f;
        out->picV1 = 1.0f;
    }
    else if (pos == DANMAKU_POS_ABOVE || pos == DANMAKU_POS_BELOW) {
        // A5 + C4 + T1: Strip NEVER overlaps picture (min gap = 1 deg * stripScale).
        // BELOW stacks below the full stable below-screen subtitle reserve (`belowTopOffsetDeg`).
        // With `sideState`, the side is decided using the full stable reserve and KEPT until the
        // screen itself moves (with 2 deg hysteresis on flipping back to the requested side), so
        // mid-playback cue/reserve changes never flip BELOW <-> ABOVE.
        float belowOffset = cfg->belowTopOffsetDeg > 0.0f ? cfg->belowTopOffsetDeg : 0.0f;
        float belowAnchor = picBot - belowOffset;
        float minNeeded = (stripHeightDeg(1, fontDeg) + OVERLAY_STRIP_MIN_GAP_DEG) * stripScale;
        float availAbove = maxTopRel - picTop;
        float availBelow = belowAnchor - minBotRel;
        float hystDeg = OVERLAY_STRIP_SIDE_HYST_DEG;

        int chosenSide = pos;
        if (sideState == NULL) {
            if (pos == DANMAKU_POS_ABOVE) {
                if (availAbove < minNeeded - 1e-3f && availBelow >= minNeeded - 1e-3f) {
                    chosenSide = DANMAKU_POS_BELOW;
                }
            }
            else {
                if (availBelow < minNeeded - 1e-3f && availAbove >= minNeeded - 1e-3f) {
                    chosenSide = DANMAKU_POS_ABOVE;
                }
            }
        }
        else {
            float curDist = cfg->screenDistM > 0.25f ? cfg->screenDistM : SCREEN_DIST_DEFAULT_M;
            int needInit = (!sideState->initialized || sideState->requestedPos != pos) ? 1 : 0;
            int screenMoved = needInit
                    || fabsf(S - sideState->lastScreenFovDeg) > 0.05f
                    || fabsf(V - sideState->lastScreenVFovDeg) > 0.05f
                    || fabsf(elev - sideState->lastScreenCenterElevDeg) > 0.05f
                    || fabsf(pitchDeg - sideState->lastScreenPitchDeg) > 0.05f
                    || fabsf(curDist - sideState->lastScreenDistM) > 0.01f;
            // U2: Re-decide whenever belowTopOffsetDeg changes by > 0.5 deg (subtitles toggled,
            // position switched, track loaded later, or sticky slot expansion) so the BELOW strip
            // is never squeezed past -50 deg nor left stuck on its fallback side.
            int reserveChanged = (!needInit
                    && fabsf(belowOffset - sideState->lastBelowTopOffsetDeg)
                       > OVERLAY_STRIP_RESERVE_REDECIDE_DEG) ? 1 : 0;
            if (needInit || reserveChanged) {
                if (pos == DANMAKU_POS_ABOVE) {
                    if (availAbove < minNeeded - 1e-3f && availBelow >= minNeeded - 1e-3f) {
                        chosenSide = DANMAKU_POS_BELOW;
                    }
                }
                else {
                    if (availBelow < minNeeded - 1e-3f && availAbove >= minNeeded - 1e-3f) {
                        chosenSide = DANMAKU_POS_ABOVE;
                    }
                }
            }
            else if (!screenMoved) {
                // Screen and reserve unchanged: preserve latched side mid-playback.
                chosenSide = (sideState->latchedSide == DANMAKU_POS_ABOVE
                              || sideState->latchedSide == DANMAKU_POS_BELOW)
                        ? sideState->latchedSide : pos;
            }
            else {
                // Screen moved: apply 2 deg hysteresis when returning to the requested side.
                chosenSide = sideState->latchedSide;
                if (pos == DANMAKU_POS_BELOW) {
                    if (chosenSide == DANMAKU_POS_BELOW) {
                        if (availBelow < minNeeded - 1e-3f && availAbove >= minNeeded - 1e-3f) {
                            chosenSide = DANMAKU_POS_ABOVE;
                        }
                    }
                    else {
                        if (availBelow >= minNeeded + hystDeg - 1e-3f
                                || (availAbove < minNeeded - 1e-3f && availBelow >= minNeeded - 1e-3f)) {
                            chosenSide = DANMAKU_POS_BELOW;
                        }
                    }
                }
                else {
                    if (chosenSide == DANMAKU_POS_ABOVE) {
                        if (availAbove < minNeeded - 1e-3f && availBelow >= minNeeded - 1e-3f) {
                            chosenSide = DANMAKU_POS_BELOW;
                        }
                    }
                    else {
                        if (availAbove >= minNeeded + hystDeg - 1e-3f
                                || (availBelow < minNeeded - 1e-3f && availAbove >= minNeeded - 1e-3f)) {
                            chosenSide = DANMAKU_POS_ABOVE;
                        }
                    }
                }
            }
            if (needInit || screenMoved || reserveChanged) {
                sideState->initialized = 1;
                sideState->requestedPos = pos;
                sideState->latchedSide = chosenSide;
                sideState->lastScreenFovDeg = S;
                sideState->lastScreenVFovDeg = V;
                sideState->lastScreenCenterElevDeg = elev;
                sideState->lastScreenPitchDeg = pitchDeg;
                sideState->lastScreenDistM = curDist;
                sideState->lastBelowTopOffsetDeg = belowOffset;
            }
        }

        if (chosenSide == DANMAKU_POS_BELOW) {
            float reqGap = cfg->requestedGapDeg;
            if (pos == DANMAKU_POS_ABOVE) {
                out->clampMask |= DANMAKU_CLAMP_FALLBACK_BELOW | DANMAKU_CLAMP_TOP_LIMIT;
                reqGap = OVERLAY_STRIP_DEFAULT_GAP_DEG;
            }
            resolveBelowStrip(S, belowAnchor, minBotRel, fontDeg, minStripW, maxStripW,
                              cfg->requestedOverhangDeg, reqGap,
                              cfg->requestedRows, stripScale, canCurve, stripRoomCapped, out);
        }
        else {
            float reqGap = cfg->requestedGapDeg;
            if (pos == DANMAKU_POS_BELOW) {
                out->clampMask |= DANMAKU_CLAMP_FALLBACK_ABOVE | DANMAKU_CLAMP_BOT_LIMIT;
                reqGap = OVERLAY_STRIP_DEFAULT_GAP_DEG;
            }
            resolveAboveStrip(S, V, picTop, maxTopRel, fontDeg, minStripW, maxStripW,
                              cfg->requestedOverhangDeg, reqGap,
                              cfg->requestedRows, stripScale, canCurve, stripRoomCapped, out);
        }
    }

    int isStripPos = (out->effectivePos == DANMAKU_POS_ABOVE
                      || out->effectivePos == DANMAKU_POS_BELOW) ? 1 : 0;
    float effScale = isStripPos ? stripScale : 1.0f;

    // Viewer-centred cylinder whenever W > S + 10 deg * effScale and cylinder layers are supported
    out->isViewerCylinder = (canCurve
            && out->widthDeg > S + OVERLAY_ZONE_CYL_THRESHOLD_DEG * effScale + 1e-3f) ? 1 : 0;

    // B6b/S7: Flat-quad fallback maps horizontal coordinates linearly by tan(angle) rather than angle,
    // so picU0/picU1 must match tan(S/2)/tan(W/2) whenever the zone will render as a flat quad
    // (including when screenCurved != 0 but screenRadius <= 0, matching Case 2 in surface builder).
    int isCylSurface = (out->isViewerCylinder
            || (canCurve && cfg->screenCurved && cfg->screenRadius > 1e-4f)) ? 1 : 0;
    if (out->picU0 < out->picU1 && !isCylSurface) {
        float tanHalfS = tanf(degToRad(S * 0.5f));
        float tanHalfW = tanf(degToRad(out->widthDeg * 0.5f));
        float ratio = tanHalfW > 1e-4f ? clampf(tanHalfS / tanHalfW, 0.0f, 1.0f) : 1.0f;
        out->picU0 = 0.5f * (1.0f - ratio);
        out->picU1 = 0.5f * (1.0f + ratio);
    }

    // Dynamic viewport inside allocated eye swapchain (40 texel/deg up to 76.8 deg, 3072 above)
    int texW = (int)roundf(40.0f * out->widthDeg);
    if (texW < 256) texW = 256;
    if (texW > DANMAKU_TEX_W) texW = DANMAKU_TEX_W;
    texW = (texW + 3) & ~3;
    if (texW > DANMAKU_TEX_W) texW = DANMAKU_TEX_W;

    // B6c (§6.13) + C4: Add +2 deg * effScale vertical texture headroom so marginV stays
    // invariant across distance pushes on ABOVE/BELOW strips.
    float texMarginDeg = OVERLAY_ZONE_TEX_MARGIN_DEG * effScale;
    float paddedH = out->heightDeg + texMarginDeg;
    float marginV = (texMarginDeg * 0.5f) / paddedH;
    out->texMarginV = marginV;
    if (out->picV0 < out->picV1) {
        float vSpan = 1.0f - 2.0f * marginV;
        out->picV0 = marginV + out->picV0 * vSpan;
        out->picV1 = marginV + out->picV1 * vSpan;
    }

    float density = (float)texW / (out->widthDeg > 1.0f ? out->widthDeg : 50.0f);
    int texH = (int)roundf(density * paddedH);
    if (texH < 64) texH = 64;
    if (texH > DANMAKU_TEX_H) texH = DANMAKU_TEX_H;
    texH = (texH + 3) & ~3;
    if (texH > DANMAKU_TEX_H) texH = DANMAKU_TEX_H;

    out->texW = texW;
    out->texH = texH;
    if (surroundNear) {
        out->clampMask |= DANMAKU_CLAMP_SURROUND_NEAR;
    }
}

float overlaySurroundRadiusM(float screenDistM) {
    float d = screenDistM > 0.0f ? screenDistM : 3.0f;
    float r = d - OVERLAY_SURROUND_SCREEN_MARGIN_M;
    if (r > OVERLAY_SURROUND_RADIUS_MAX_M) {
        r = OVERLAY_SURROUND_RADIUS_MAX_M;
    }
    if (r < OVERLAY_SURROUND_RADIUS_MIN_M) {
        r = OVERLAY_SURROUND_RADIUS_MIN_M;
    }
    return r;
}

int overlaySurroundAutoTooNear(float screenDistM) {
    // Same reading of an unset distance as overlaySurroundRadiusM; a 1e-4 m allowance keeps the band
    // at exactly 1.2 m, where its 0.8 m radius leaves the full margin.
    float d = screenDistM > 0.0f ? screenDistM : 3.0f;
    return d < OVERLAY_SURROUND_NEAR_SCREEN_M - 1e-4f ? 1 : 0;
}

int overlaySurroundNearStep(int* latched, int* seeded, float placedDistM) {
    int dummyLatch = 0, dummySeed = 0;
    if (latched == NULL) latched = &dummyLatch;
    if (seeded == NULL) seeded = &dummySeed;
    // Unset reads as overlaySurroundRadiusM reads it
    float d = (isfinite(placedDistM) && placedDistM > 0.0f) ? placedDistM : 3.0f;
    if (!*seeded) {
        *latched = 0;
        *seeded = 1;
    }
    if (*latched) {
        if (d >= OVERLAY_SURROUND_NEAR_SCREEN_M - 1e-4f) {
            *latched = 0;
        }
    }
    else if (d < OVERLAY_SURROUND_NEAR_ENTER_M) {
        *latched = 1;
    }
    return *latched;
}

void overlaySurroundNearSave(int latched, int seeded, float setDistM, float* out) {
    if (out == NULL) {
        return;
    }
    int n = latched;
    int sd = seeded;
    out[0] = (float)overlaySurroundNearStep(&n, &sd, setDistM);
    out[1] = setDistM;
}

int overlaySurroundNearRestore(const float* saved, XrPosef screenPose, ScreenSetDist* stamp,
                               int* latched, int* seeded) {
    if (saved == NULL || !isfinite(saved[0]) || !isfinite(saved[1]) || !(saved[1] > 0.0f)) {
        return 0;
    }
    screenSetDistStamp(stamp, screenPose, saved[1]);
    if (latched != NULL) {
        *latched = saved[0] >= 0.5f ? 1 : 0;
    }
    if (seeded != NULL) {
        *seeded = 1;
    }
    return 1;
}

float overlaySurroundMaxCenterElevForAzimuth(float maxTopWorldElevDeg,
                                             float azOffsetDeg,
                                             float halfHeightDeg) {
    float eLim = degToRad(clampf(maxTopWorldElevDeg, -89.0f, 89.0f));
    float azAbsDeg = fabsf(wrapAngleDeg180(azOffsetDeg));
    if (azAbsDeg >= 89.0f) {
        return 90.0f;
    }
    float cosA = cosf(degToRad(azAbsDeg));
    float sinE = sinf(eLim);
    float cosECosA = cosf(eLim) * cosA;
    float R = sqrtf(sinE * sinE + cosECosA * cosECosA);
    float psi = atan2f(sinE, cosECosA);
    float sinH = sinf(degToRad(clampf(halfHeightDeg, 0.0f, 45.0f)));
    if (R <= sinH + 1e-6f) {
        return -90.0f;
    }
    float delta = asinf(clampf(sinH / R, -1.0f, 1.0f));
    return radToDeg(psi - delta);
}

float overlaySurroundWorldElevAtAzimuth(float centerElevDeg, float phiDeg,
                                        float azRelDeg, float* outThetaDeg) {
    float eRad = degToRad(clampf(centerElevDeg, -85.0f, 85.0f));
    float phiRad = degToRad(clampf(phiDeg, -45.0f, 45.0f));
    float azRad = degToRad(wrapAngleDeg180(azRelDeg));
    float ce = cosf(eRad);
    float se = sinf(eRad) * cosf(azRad);
    float re = sqrtf(ce * ce + se * se);
    float eMid = atan2f(se, ce);
    float ratio = re > 1e-5f ? clampf(sinf(phiRad) / re, -1.0f, 1.0f) : 0.0f;
    float worldRad = eMid + asinf(ratio);
    if (outThetaDeg != NULL) {
        float cosW = cosf(worldRad);
        float sinW = sinf(worldRad);
        float vx = -cosW * sinf(azRad);
        float vz = -cosW * cosf(azRad);
        float vBx = vx;
        float vBz = -sinW * sinf(eRad) + vz * cosf(eRad);
        *outThetaDeg = radToDeg(atan2f(vBx, -vBz));
    }
    return radToDeg(worldRad);
}

void overlayComputeScreenBottomEdgeProfile(Vec3 anchorPos, XrPosef screenPose,
                                           float screenWidth, float screenHeight,
                                           float screenRadius, int screenCurved,
                                           OverlaySurroundEdgeProfile* out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    float bandYaw = surroundEffectiveYawRad(anchorPos, screenPose, NULL);
    for (int i = 0; i < OVERLAY_SURROUND_EDGE_SAMPLES; i++) {
        float u = (float)i / (float)(OVERLAY_SURROUND_EDGE_SAMPLES - 1);
        Vec3 pt = screenPoint(u, 1.0f, screenPose, screenWidth, screenHeight,
                              screenRadius, screenCurved);
        Vec3 toPt = vecSub(pt, anchorPos);
        float horiz = sqrtf(toPt.x * toPt.x + toPt.z * toPt.z);
        if (horiz > 1e-4f || fabsf(toPt.y) > 1e-4f) {
            float elev = radToDeg(atan2f(toPt.y, horiz));
            float ptYaw = horiz > 1e-4f ? atan2f(-toPt.x, -toPt.z) : bandYaw;
            out->azOffsetDeg[out->count] = wrapAngleDeg180(radToDeg(ptYaw - bandYaw));
            out->worldElevDeg[out->count] = elev;
            out->count++;
        }
    }
}

float overlayComputeScreenBottomWorldElevDeg(Vec3 anchorPos, XrPosef screenPose,
                                             float screenWidth, float screenHeight,
                                             float screenRadius, int screenCurved,
                                             float fallbackElevDeg) {
    OverlaySurroundEdgeProfile prof;
    overlayComputeScreenBottomEdgeProfile(anchorPos, screenPose, screenWidth, screenHeight,
                                          screenRadius, screenCurved, &prof);
    return minEdgeProfileElev(&prof, fallbackElevDeg);
}

void overlayComputeUnderScreenStackBottomEdgeProfile(Vec3 anchorPos, XrPosef screenPose,
                                                     float screenWidth, float screenRadius,
                                                     int screenCurved, float screenDistM,
                                                     float stackBotRelDeg,
                                                     OverlaySurroundEdgeProfile* out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    float clampedRel = clampf(stackBotRelDeg, -82.0f, 82.0f);
    float dRef = screenDistM > 0.25f ? screenDistM : SCREEN_DIST_DEFAULT_M;
    float yLocal = dRef * tanf(degToRad(clampedRel));
    float bandYaw = surroundEffectiveYawRad(anchorPos, screenPose, NULL);
    for (int i = 0; i < OVERLAY_SURROUND_EDGE_SAMPLES; i++) {
        float u = (float)i / (float)(OVERLAY_SURROUND_EDGE_SAMPLES - 1);
        Vec3 local;
        local.y = yLocal;
        if (screenCurved && screenRadius > 1e-4f) {
            float angle = (u - 0.5f) * cylinderAngle(screenWidth, screenRadius);
            local.x = screenRadius * sinf(angle);
            local.z = screenRadius * (1.0f - cosf(angle));
        }
        else {
            local.x = (u - 0.5f) * screenWidth;
            local.z = 0.0f;
        }
        Vec3 off = quatRotate(screenPose.orientation, local);
        Vec3 pt = {
            screenPose.position.x + off.x,
            screenPose.position.y + off.y,
            screenPose.position.z + off.z
        };
        Vec3 toPt = vecSub(pt, anchorPos);
        float horiz = sqrtf(toPt.x * toPt.x + toPt.z * toPt.z);
        if (horiz > 1e-4f || fabsf(toPt.y) > 1e-4f) {
            float elev = radToDeg(atan2f(toPt.y, horiz));
            float ptYaw = horiz > 1e-4f ? atan2f(-toPt.x, -toPt.z) : bandYaw;
            out->azOffsetDeg[out->count] = wrapAngleDeg180(radToDeg(ptYaw - bandYaw));
            out->worldElevDeg[out->count] = elev;
            out->count++;
        }
    }
}

float overlayComputeUnderScreenStackBottomWorldElevDeg(Vec3 anchorPos, XrPosef screenPose,
                                                       float screenWidth, float screenRadius,
                                                       int screenCurved, float screenDistM,
                                                       float stackBotRelDeg,
                                                       float fallbackElevDeg) {
    OverlaySurroundEdgeProfile prof;
    overlayComputeUnderScreenStackBottomEdgeProfile(anchorPos, screenPose, screenWidth,
                                                    screenRadius, screenCurved, screenDistM,
                                                    stackBotRelDeg, &prof);
    return minEdgeProfileElev(&prof, fallbackElevDeg);
}

void overlayUpdateSurroundAnchor(OverlaySurroundAnchor* st, Vec3 headPos,
                                 int headValid, int forceReanchor) {
    if (st == NULL || !headValid) {
        return;
    }
    if (!st->valid || forceReanchor) {
        st->pos = headPos;
        st->valid = 1;
        return;
    }
    Vec3 delta = vecSub(headPos, st->pos);
    float distSq = vecDot(delta, delta);
    if (distSq > OVERLAY_SURROUND_REANCHOR_DIST_M * OVERLAY_SURROUND_REANCHOR_DIST_M) {
        st->pos = headPos;
    }
}

static float maxSurroundCenterForProfiles(const OverlaySurroundEdgeProfile* screenBotProfile,
                                          const OverlaySurroundEdgeProfile* stackBotProfile,
                                          float halfHeightDeg, float gazeMarginDeg) {
    // The band is levelled at the head yaw; for e < 0 its top rises with the azimuth distance from
    // that yaw, so the band levelled anywhere within +-gazeMarginDeg of a profile point is worst at
    // the two ends (azimuth offset +- margin).
    float bestCenter = OVERLAY_SURROUND_DEFAULT_CENTER_DEG;
    const OverlaySurroundEdgeProfile* profs[2] = { screenBotProfile, stackBotProfile };
    const float clearance[2] = { OVERLAY_SURROUND_SCREEN_CLEARANCE_DEG, OVERLAY_SURROUND_STACK_CLEARANCE_DEG };
    for (int p = 0; p < 2; p++) {
        const OverlaySurroundEdgeProfile* prof = profs[p];
        if (prof == NULL) {
            continue;
        }
        for (int i = 0; i < prof->count && i < OVERLAY_SURROUND_EDGE_SAMPLES; i++) {
            float maxTop = prof->worldElevDeg[i] - clearance[p];
            for (int s = -1; s <= 1; s += 2) {
                float c = overlaySurroundMaxCenterElevForAzimuth(
                        maxTop, prof->azOffsetDeg[i] + (float)s * gazeMarginDeg, halfHeightDeg);
                if (c < bestCenter) {
                    bestCenter = c;
                }
            }
        }
    }
    return bestCenter;
}

void overlayComputeSurroundVerticalBoundsFromProfiles(
        const OverlaySurroundEdgeProfile* screenBotProfile,
        const OverlaySurroundEdgeProfile* stackBotProfile,
        int requestedRows, float fontDeg,
        int* outEffectiveRows,
        float* outCenterElevDeg,
        float* outTopElevDeg,
        float* outBotElevDeg) {
    int r = requestedRows;
    if (r < OVERLAY_STRIP_MIN_ROWS) r = OVERLAY_STRIP_MIN_ROWS;
    if (r > OVERLAY_STRIP_MAX_ROWS) r = OVERLAY_STRIP_MAX_ROWS;
    float f = fontDeg > 0.5f ? fontDeg : 1.4f;
    float h = stripHeightDeg(r, f);
    float center = maxSurroundCenterForProfiles(screenBotProfile, stackBotProfile, h * 0.5f,
                                                OVERLAY_SURROUND_AUTO_GAZE_MARGIN_DEG);
    if (center < OVERLAY_SURROUND_MIN_CENTER_DEG) {
        // The band sits at the -50 deg floor. The gaze margin gives way first (the floor keeps the
        // largest margin that fits, since the centre falls monotonically with the margin); only
        // when the rows do not fit even with no margin are rows dropped (T3), down to 1, before
        // the band would overlap the stack/screen.
        while (r > OVERLAY_STRIP_MIN_ROWS
                && maxSurroundCenterForProfiles(screenBotProfile, stackBotProfile,
                                                stripHeightDeg(r, f) * 0.5f, 0.0f)
                   < OVERLAY_SURROUND_MIN_CENTER_DEG - 1e-3f) {
            r--;
        }
        h = stripHeightDeg(r, f);
        center = OVERLAY_SURROUND_MIN_CENTER_DEG;
    }
    if (outEffectiveRows != NULL) *outEffectiveRows = r;
    if (outCenterElevDeg != NULL) *outCenterElevDeg = center;
    if (outTopElevDeg != NULL) *outTopElevDeg = center + h * 0.5f;
    if (outBotElevDeg != NULL) *outBotElevDeg = center - h * 0.5f;
}

void overlayComputeSurroundVerticalBoundsWithStack(float screenBotWorldElevDeg,
                                                   int hasStackBotWorldElev,
                                                   float stackBotWorldElevDeg,
                                                   int requestedRows, float fontDeg,
                                                   int* outEffectiveRows,
                                                   float* outCenterElevDeg,
                                                   float* outTopElevDeg,
                                                   float* outBotElevDeg) {
    OverlaySurroundEdgeProfile scrProf;
    memset(&scrProf, 0, sizeof(scrProf));
    scrProf.count = 1;
    scrProf.azOffsetDeg[0] = 0.0f;
    scrProf.worldElevDeg[0] = screenBotWorldElevDeg;

    OverlaySurroundEdgeProfile stackProf;
    memset(&stackProf, 0, sizeof(stackProf));
    if (hasStackBotWorldElev) {
        stackProf.count = 1;
        stackProf.azOffsetDeg[0] = 0.0f;
        stackProf.worldElevDeg[0] = stackBotWorldElevDeg;
    }
    overlayComputeSurroundVerticalBoundsFromProfiles(
            &scrProf, hasStackBotWorldElev ? &stackProf : NULL,
            requestedRows, fontDeg, outEffectiveRows,
            outCenterElevDeg, outTopElevDeg, outBotElevDeg);
}

void overlayComputeSurroundVerticalBounds(float screenBotWorldElevDeg, int rows, float fontDeg,
                                          float* outCenterElevDeg, float* outTopElevDeg,
                                          float* outBotElevDeg) {
    overlayComputeSurroundVerticalBoundsWithStack(screenBotWorldElevDeg, 0, 0.0f,
                                                  rows, fontDeg, NULL,
                                                  outCenterElevDeg, outTopElevDeg, outBotElevDeg);
}

float overlaySurroundContentYawRad(Vec3 anchorPos, XrPosef screenPose,
                                   const OverlayDanmakuZoneLayout* layout) {
    return surroundEffectiveYawRad(anchorPos, screenPose, layout);
}

int overlayComputeSurroundBandFrame(Vec3 anchorPos, XrPosef screenPose,
                                    const OverlayDanmakuZoneLayout* layout, float headYawRad,
                                    OverlaySurroundBandFrame* out) {
    if (out == NULL) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    if (layout == NULL || layout->widthDeg <= 1.0f || layout->heightDeg <= 0.1f) {
        return 0;
    }
    float halfMarginDeg = OVERLAY_ZONE_TEX_MARGIN_DEG * 0.5f;
    out->headYawRad = headYawRad;
    out->screenYawRad = surroundEffectiveYawRad(anchorPos, screenPose, NULL);
    out->contentYawRad = surroundEffectiveYawRad(anchorPos, screenPose, layout);
    out->centerElevDeg = clampf(0.5f * (layout->topElevDeg + layout->botElevDeg), -80.0f, 80.0f);
    out->halfSpanDeg = clampf(0.5f * (layout->topElevDeg - layout->botElevDeg) + halfMarginDeg,
                              0.05f, 45.0f);
    out->contentWidthDeg = clampf(layout->widthDeg, 1.0f, 179.0f);
    // The texture spans exactly the content window's midline band angles, so the 12 deg texture
    // feather fades content out at the window edges for every head yaw (no pop-in at the edges).
    float dc = wrapAngleDeg180(radToDeg(out->contentYawRad - headYawRad));
    float thL = overlaySurroundMidlineBandAngleDeg(out->centerElevDeg, dc + 0.5f * out->contentWidthDeg);
    float thR = overlaySurroundMidlineBandAngleDeg(out->centerElevDeg, dc - 0.5f * out->contentWidthDeg);
    out->bandCenterDeg = 0.5f * (thL + thR);
    out->bandWidthDeg = clampf(thL - thR, 1.0f, radToDeg(CYLINDER_MAX_ANGLE));
    out->valid = 1;
    return 1;
}

// Band texture frame: B = yaw(psi) * pitch(e), then turned about the band axis to the texture centre.
static XrQuaternionf surroundTextureOrientation(const OverlaySurroundBandFrame* bf) {
    XrQuaternionf bandOri = surroundBandOrientation(bf->headYawRad, degToRad(bf->centerElevDeg));
    XrQuaternionf spin = axisAngleQuat((Vec3){ 0.0f, 1.0f, 0.0f }, degToRad(bf->bandCenterDeg));
    return quatNorm(quatMul(bandOri, spin));
}

int overlayComputeSurroundSurfaceAtHeadYaw(Vec3 anchorPos, XrPosef screenPose, float screenDistM,
                                           int cylinderSupported,
                                           const OverlayDanmakuZoneLayout* layout,
                                           float headYawRad, OverlaySurfaceGeom* out) {
    if (out == NULL) {
        return 0;
    }
    OverlaySurroundBandFrame bf;
    if (!overlayComputeSurroundBandFrame(anchorPos, screenPose, layout, headYawRad, &bf)) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    float r = surroundEffectiveRadiusM(layout, screenDistM);
    float bandH = 2.0f * r * tanf(degToRad(bf.halfSpanDeg));
    if (bandH <= 1e-4f) {
        return 0;
    }
    float centralAngle = clampf(degToRad(bf.bandWidthDeg), 1e-3f, CYLINDER_MAX_ANGLE);
    float arcW = r * centralAngle;

    // A great-circle band is an exact section of a cylinder whose axis passes through anchorPos
    // along B*(+Y): with XR_KHR_composition_layer_cylinder it is submitted directly as a native
    // pitched cylinder layer (a head turn only changes this pose), else as segmented projection.
    XrQuaternionf texOri = surroundTextureOrientation(&bf);
    Vec3 centerOff = quatRotate(texOri, (Vec3){ 0.0f, 0.0f, -r });

    out->useCylinder = cylinderSupported ? 1 : 0;
    out->useConicalProjection = cylinderSupported ? 0 : 1;
    out->axisPose.orientation = texOri;
    out->axisPose.position.x = anchorPos.x;
    out->axisPose.position.y = anchorPos.y;
    out->axisPose.position.z = anchorPos.z;
    out->radius = r;
    out->centralAngle = centralAngle;
    out->aspectRatio = arcW / bandH;
    out->quadPose.orientation = texOri;
    out->quadPose.position.x = anchorPos.x + centerOff.x;
    out->quadPose.position.y = anchorPos.y + centerOff.y;
    out->quadPose.position.z = anchorPos.z + centerOff.z;
    out->quadWidth = arcW;
    out->quadHeight = bandH;
    out->conicalTiltRad = 0.0f;
    out->conicalBaseRadius = r;
    out->conicalHingeOffsetY = 0.0f;
    out->conicalHingeOffsetS = 0.0f;
    out->conicalBandHeight = bandH;
    out->conicalChordTolM = 0.0f;
    return 1;
}

int overlayComputeSurroundSurface(Vec3 anchorPos, XrPosef screenPose, float screenDistM,
                                  int cylinderSupported, const OverlayDanmakuZoneLayout* layout,
                                  OverlaySurfaceGeom* out) {
    return overlayComputeSurroundSurfaceAtHeadYaw(
            anchorPos, screenPose, screenDistM, cylinderSupported, layout,
            surroundEffectiveYawRad(anchorPos, screenPose, layout), out);
}

static float surroundProfileCeilingDeg(const OverlaySurroundEdgeProfile* prof,
                                       float clearanceDeg, float azDeg) {
    if (prof == NULL || prof->count <= 0) {
        return 90.0f;
    }
    int n = prof->count < OVERLAY_SURROUND_EDGE_SAMPLES ? prof->count : OVERLAY_SURROUND_EDGE_SAMPLES;
    float best = 90.0f;
    int bracketed = 0;
    for (int i = 0; i + 1 < n; i++) {
        float a0 = prof->azOffsetDeg[i];
        float a1 = prof->azOffsetDeg[i + 1];
        float lo = a0 < a1 ? a0 : a1;
        float hi = a0 < a1 ? a1 : a0;
        if (azDeg < lo || azDeg > hi) {
            continue;
        }
        float t = (hi - lo) > 1e-5f ? (azDeg - a0) / (a1 - a0) : 0.5f;
        float elev = prof->worldElevDeg[i] + (prof->worldElevDeg[i + 1] - prof->worldElevDeg[i]) * t;
        if (elev < best) {
            best = elev;
        }
        bracketed = 1;
    }
    if (n == 1 && fabsf(azDeg - prof->azOffsetDeg[0]) < 1e-4f) {
        best = prof->worldElevDeg[0];
        bracketed = 1;
    }
    if (bracketed) {
        return best - clearanceDeg;
    }
    // Outside the edge's azimuth span: the ceiling rises from the nearest end so comments
    // passing beside the screen are untouched and those entering under it fade smoothly.
    float nearest = 1e9f;
    for (int i = 0; i < n; i++) {
        float d = fabsf(azDeg - prof->azOffsetDeg[i]);
        if (d < nearest) {
            nearest = d;
            best = prof->worldElevDeg[i];
        }
    }
    return best - clearanceDeg + OVERLAY_SURROUND_CLEARANCE_TAPER * nearest;
}

float overlaySurroundClearanceCeilingDeg(const OverlaySurroundClearance* clr, float azRelScreenDeg) {
    if (clr == NULL || !clr->active) {
        return 90.0f;
    }
    float az = wrapAngleDeg180(azRelScreenDeg);
    float c = surroundProfileCeilingDeg(&clr->screenBot, OVERLAY_SURROUND_SCREEN_CLEARANCE_DEG, az);
    if (clr->hasStackBot) {
        float cs = surroundProfileCeilingDeg(&clr->stackBot, OVERLAY_SURROUND_STACK_CLEARANCE_DEG, az);
        if (cs < c) {
            c = cs;
        }
    }
    return c;
}

// Lowest clearance ceiling at any azimuth: profile interpolation never dips below the lowest
// sample and the taper beside the profiles only raises it.
static float surroundClearanceFloorDeg(const OverlaySurroundClearance* clr) {
    float f = 90.0f;
    const OverlaySurroundEdgeProfile* profs[2] = { &clr->screenBot, clr->hasStackBot ? &clr->stackBot : NULL };
    const float clearance[2] = { OVERLAY_SURROUND_SCREEN_CLEARANCE_DEG, OVERLAY_SURROUND_STACK_CLEARANCE_DEG };
    for (int p = 0; p < 2; p++) {
        if (profs[p] == NULL) {
            continue;
        }
        int n = profs[p]->count < OVERLAY_SURROUND_EDGE_SAMPLES ? profs[p]->count : OVERLAY_SURROUND_EDGE_SAMPLES;
        for (int i = 0; i < n; i++) {
            float c = profs[p]->worldElevDeg[i] - clearance[p];
            if (c < f) {
                f = c;
            }
        }
    }
    return f;
}

// Elevation above the clearance ceiling (deg, > 0 = intruding) of band point (theta, phi).
// A point below floorDeg (the lowest ceiling anywhere) cannot intrude: it returns its (negative)
// height above that floor without the profile lookup. Pass -1000 for the exact value.
static float surroundClearanceIntrusionDeg(const OverlaySurroundBandFrame* bf,
                                           const OverlaySurroundClearance* clr,
                                           float thetaDeg, float phiDeg, float floorDeg) {
    float azRel = 0.0f, elev = 0.0f;
    overlaySurroundBandPointWorld(bf->centerElevDeg, thetaDeg, phiDeg, &azRel, &elev);
    if (elev < floorDeg) {
        return elev - floorDeg;
    }
    float azScreen = azRel + radToDeg(bf->headYawRad - bf->screenYawRad);
    return elev - overlaySurroundClearanceCeilingDeg(clr, azScreen);
}

static float surroundPhiForTexV(const OverlaySurroundBandFrame* bf, float v) {
    return radToDeg(atanf((0.5f - v) * 2.0f * tanf(degToRad(bf->halfSpanDeg))));
}

void overlaySurroundClearanceBackingHole(const OverlaySurroundBandFrame* bf,
                                         const OverlaySurroundClearance* clr,
                                         float zoneVMin, float outRect[4]) {
    if (outRect == NULL) {
        return;
    }
    outRect[0] = outRect[1] = outRect[2] = outRect[3] = 0.0f;
    if (bf == NULL || !bf->valid || clr == NULL || !clr->active) {
        return;
    }
    enum { COLS = 48 };
    float phiTop = surroundPhiForTexV(bf, zoneVMin);
    float uLo = 2.0f, uHi = -1.0f, maxI = 0.0f;
    float prevU = 0.0f, prevI = 0.0f;
    for (int i = 0; i <= COLS; i++) {
        float u = (float)i / (float)COLS;
        float th = bf->bandCenterDeg + (0.5f - u) * bf->bandWidthDeg;
        float I = surroundClearanceIntrusionDeg(bf, clr, th, phiTop, -1000.0f);
        if (I > 0.0f) {
            float uIn = u;
            if (i > 0 && prevI <= 0.0f) {
                uIn = prevU + (u - prevU) * (prevI / (prevI - I));
            }
            if (uIn < uLo) uLo = uIn;
            if (u > uHi) uHi = u;
            if (I > maxI) maxI = I;
        }
        else if (i > 0 && prevI > 0.0f) {
            float uOut = prevU + (u - prevU) * (prevI / (prevI - I));
            if (uOut > uHi) uHi = uOut;
        }
        prevU = u;
        prevI = I;
    }
    if (uHi <= uLo || maxI <= 0.0f) {
        return;
    }
    // Deepens from the band's top edge with the intrusion so the hole grows in continuously.
    float paddedDeg = 2.0f * bf->halfSpanDeg;
    outRect[0] = uLo;
    outRect[1] = 0.0f;
    outRect[2] = uHi;
    outRect[3] = clampf(zoneVMin + maxI / (paddedDeg > 0.1f ? paddedDeg : 0.1f), 0.0f, 1.0f);
}

int overlaySurroundRemapInstances(const OverlaySurroundBandFrame* bf,
                                  const OverlaySurroundClearance* clr,
                                  DanmakuGpuInstance* inst, int count) {
    if (bf == NULL || !bf->valid || inst == NULL || count <= 0) {
        return 0;
    }
    float dc = wrapAngleDeg180(radToDeg(bf->contentYawRad - bf->headYawRad));
    float Wc = bf->contentWidthDeg;
    float Wb = bf->bandWidthDeg > 1.0f ? bf->bandWidthDeg : 1.0f;
    int useClr = (clr != NULL && clr->active) ? 1 : 0;
    float clrFloor = useClr ? surroundClearanceFloorDeg(clr) : 90.0f;
    int outN = 0;
    for (int i = 0; i < count; i++) {
        DanmakuGpuInstance it = inst[i];
        float x = it.rect[0], y = it.rect[1], w = it.rect[2], h = it.rect[3];
        float azC = dc + (0.5f - (x + 0.5f * w)) * Wc;
        float phiC = surroundPhiForTexV(bf, y + 0.5f * h);
        float thC = overlaySurroundBandAngleForAzimuth(bf->centerElevDeg, phiC, azC);
        float wB = w * Wc / Wb;   // the glyph keeps its band-angle (true) width
        float uC = 0.5f - (thC - bf->bandCenterDeg) / Wb;
        float xB = uC - 0.5f * wB;
        if (xB + wB <= 0.0f || xB >= 1.0f) {
            continue;
        }
        if (useClr) {
            float phiTop = surroundPhiForTexV(bf, y);
            float halfTh = 0.5f * wB * Wb;
            // A band row moves at most 1 deg of arc (so of elevation) per deg of theta: a comment
            // whose top centre sits more than halfTh below the lowest ceiling cannot intrude.
            float azRelC = 0.0f, elevC = 0.0f;
            overlaySurroundBandPointWorld(bf->centerElevDeg, thC, phiTop, &azRelC, &elevC);
            float I = elevC + halfTh - clrFloor;
            if (I >= 0.0f) {
                I = -90.0f;
                for (int k = -2; k <= 2; k++) {
                    float Ik = surroundClearanceIntrusionDeg(bf, clr, thC + 0.5f * (float)k * halfTh, phiTop,
                                                             clrFloor);
                    if (Ik > I) I = Ik;
                }
            }
            float keep = 1.0f - smoothstep01(0.0f, OVERLAY_SURROUND_CLEARANCE_FADE_DEG, I);
            if (keep <= 0.004f) {
                continue;
            }
            it.colorAlpha[3] *= keep;
        }
        it.rect[0] = xB;
        it.rect[2] = wB;
        inst[outN++] = it;
    }
    return outN;
}

static int surroundEnvClearanceKey(const OverlaySurroundClearance* clr, float* key) {
    int n = 0;
    key[n++] = clr->hasStackBot ? 1.0f : 0.0f;
    const OverlaySurroundEdgeProfile* profs[2] = { &clr->screenBot, &clr->stackBot };
    for (int p = 0; p < 2; p++) {
        int cnt = 0;
        if (p == 0 || clr->hasStackBot) {
            cnt = profs[p]->count < OVERLAY_SURROUND_EDGE_SAMPLES ? profs[p]->count
                                                                   : OVERLAY_SURROUND_EDGE_SAMPLES;
            if (cnt < 0) cnt = 0;
        }
        key[n++] = (float)cnt;
        for (int i = 0; i < cnt; i++) {
            key[n++] = profs[p]->azOffsetDeg[i];
            key[n++] = profs[p]->worldElevDeg[i];
        }
    }
    return n;
}

// Row for texture v vTop, made (evicting the least recently made row) when missing; NULL when
// every row is already in use in this call
static OverlaySurroundEnvRow* surroundEnvRowFor(OverlaySurroundRemapCache* c,
                                                const OverlaySurroundBandFrame* bf, float vTop) {
    uint32_t bits = 0;
    memcpy(&bits, &vTop, sizeof(bits));
    OverlaySurroundEnvRow* last = &c->rows[c->lastRow];
    if (last->used && last->vTopBits == bits) {
        last->stamp = c->stamp;
        return last;
    }
    for (int r = 0; r < OVERLAY_SURROUND_ENV_ROWS; r++) {
        if (c->rows[r].used && c->rows[r].vTopBits == bits) {
            c->rows[r].stamp = c->stamp;
            c->lastRow = r;
            return &c->rows[r];
        }
    }
    OverlaySurroundEnvRow* row = &c->rows[c->nextRow];
    if (row->used && row->stamp == c->stamp) {
        return NULL;
    }
    c->lastRow = c->nextRow;
    c->nextRow = (c->nextRow + 1) % OVERLAY_SURROUND_ENV_ROWS;
    row->used = 1;
    row->stamp = c->stamp;
    row->vTopBits = bits;
    row->hBits = 0xFFFFFFFFu;
    row->phiTopDeg = surroundPhiForTexV(bf, vTop);
    row->phiCenterDeg = 0.0f;
    for (int i = 0; i < OVERLAY_SURROUND_ENV_ROW_SAMPLES; i++) {
        row->elevDeg[i] = NAN;
        row->azDevDeg[i] = NAN;
    }
    return row;
}

// Sample fills are kept out of line so the reads (all but the first frame) stay small.
static __attribute__((noinline)) void surroundEnvRowFill(OverlaySurroundRemapCache* c,
                                                         OverlaySurroundEnvRow* row,
                                                         float centerElevDeg, int k) {
    float th = OVERLAY_SURROUND_ENV_ROW_STEP_DEG * (float)k;
    float az = 0.0f, elev = 0.0f;
    overlaySurroundBandPointWorld(centerElevDeg, th, row->phiTopDeg, &az, &elev);
    row->elevDeg[k] = elev;
    row->azDevDeg[k] = az - th;
    c->rowSamplesComputed++;
}

// World elevation and azimuth relative to the band yaw of the row top at band angle thetaDeg;
// 0 where the row passes so near the zenith or nadir that its azimuth turns faster than twice
// the band angle (a band centred 60 deg up or down, at its highest / lowest point)
static inline __attribute__((always_inline)) int surroundEnvRowRead(
        OverlaySurroundRemapCache* c, OverlaySurroundEnvRow* row, float centerElevDeg,
        float thetaDeg, float* outElev, float* outAz) {
    const int n = OVERLAY_SURROUND_ENV_ROW_SAMPLES;
    float p = thetaDeg * (1.0f / OVERLAY_SURROUND_ENV_ROW_STEP_DEG);
    if (!(fabsf(p) < 1e6f)) {
        return 0;
    }
    float fl = floorf(p);
    float t = p - fl;
    int i = (int)fl % n;
    if (i < 0) i += n;
    int j = i + 1 < n ? i + 1 : 0;
    if (isnan(row->elevDeg[i])) surroundEnvRowFill(c, row, centerElevDeg, i);
    if (isnan(row->elevDeg[j])) surroundEnvRowFill(c, row, centerElevDeg, j);
    float d0 = row->azDevDeg[i], d1 = row->azDevDeg[j];
    if (fabsf(d1 - d0) > OVERLAY_SURROUND_ENV_ROW_STEP_DEG) {
        return 0;
    }
    *outElev = row->elevDeg[i] + (row->elevDeg[j] - row->elevDeg[i]) * t;
    *outAz = thetaDeg + d0 + (d1 - d0) * t;
    return 1;
}

static __attribute__((noinline)) void surroundEnvCeilFill(OverlaySurroundRemapCache* c,
                                                          const OverlaySurroundClearance* clr,
                                                          int k) {
    c->ceilDeg[k] = overlaySurroundClearanceCeilingDeg(
            clr, -180.0f + OVERLAY_SURROUND_ENV_CEIL_STEP_DEG * (float)k);
    c->ceilSamplesComputed++;
}

// Clearance ceiling at screen-relative azimuth azScreenDeg (the table once it has held a frame)
static inline __attribute__((always_inline)) float surroundEnvCeilingDeg(
        OverlaySurroundRemapCache* c, const OverlaySurroundClearance* clr, float azScreenDeg) {
    if (!c->clrStable) {
        return overlaySurroundClearanceCeilingDeg(clr, azScreenDeg);
    }
    float a = wrapAngleDeg180(azScreenDeg);
    float p = (a + 180.0f) * (1.0f / OVERLAY_SURROUND_ENV_CEIL_STEP_DEG);
    int i = (int)p;
    if (i < 0) i = 0;
    if (i > OVERLAY_SURROUND_ENV_CEIL_SAMPLES - 2) i = OVERLAY_SURROUND_ENV_CEIL_SAMPLES - 2;
    float t = p - (float)i;
    t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    if (isnan(c->ceilDeg[i])) surroundEnvCeilFill(c, clr, i);
    if (isnan(c->ceilDeg[i + 1])) surroundEnvCeilFill(c, clr, i + 1);
    return c->ceilDeg[i] + (c->ceilDeg[i + 1] - c->ceilDeg[i]) * t;
}

int overlaySurroundRemapInstancesCached(const OverlaySurroundBandFrame* bf,
                                        const OverlaySurroundClearance* clr,
                                        OverlaySurroundRemapCache* cache,
                                        DanmakuGpuInstance* inst, int count) {
    int useClr = (clr != NULL && clr->active) ? 1 : 0;
    if (cache == NULL || !useClr || bf == NULL || !bf->valid) {
        return overlaySurroundRemapInstances(bf, clr, inst, count);
    }
    if (inst == NULL || count <= 0) {
        return 0;
    }
    cache->stamp++;
    // Band shape: the row tables hold for any band yaw, band centre and screen.
    float geomKey[2] = { bf->centerElevDeg, bf->halfSpanDeg };
    if (!cache->geomValid || memcmp(geomKey, cache->geomKey, sizeof(geomKey)) != 0) {
        memcpy(cache->geomKey, geomKey, sizeof(geomKey));
        cache->geomValid = 1;
        for (int r = 0; r < OVERLAY_SURROUND_ENV_ROWS; r++) {
            cache->rows[r].used = 0;
        }
        cache->nextRow = 0;
        cache->exactCalls++;
        return overlaySurroundRemapInstances(bf, clr, inst, count);
    }
    float clrKey[OVERLAY_SURROUND_ENV_CLR_KEY_MAX];
    int clrKeyCount = surroundEnvClearanceKey(clr, clrKey);
    if (!cache->clrValid || clrKeyCount != cache->clrKeyCount
        || memcmp(clrKey, cache->clrKey, sizeof(float) * (size_t)clrKeyCount) != 0) {
        memcpy(cache->clrKey, clrKey, sizeof(float) * (size_t)clrKeyCount);
        cache->clrKeyCount = clrKeyCount;
        cache->clrValid = 1;
        cache->clrStable = 0;
    }
    else if (!cache->clrStable) {
        cache->clrStable = 1;
        for (int k = 0; k < OVERLAY_SURROUND_ENV_CEIL_SAMPLES; k++) {
            cache->ceilDeg[k] = NAN;
        }
    }
    float dc = wrapAngleDeg180(radToDeg(bf->contentYawRad - bf->headYawRad));
    float Wc = bf->contentWidthDeg;
    float Wb = bf->bandWidthDeg > 1.0f ? bf->bandWidthDeg : 1.0f;
    float e = bf->centerElevDeg;
    float clrFloor = surroundClearanceFloorDeg(clr);
    float yawOffDeg = radToDeg(bf->headYawRad - bf->screenYawRad);
    int outN = 0;
    for (int i = 0; i < count; i++) {
        DanmakuGpuInstance it = inst[i];
        float x = it.rect[0], y = it.rect[1], w = it.rect[2], h = it.rect[3];
        OverlaySurroundEnvRow* row = surroundEnvRowFor(cache, bf, y);
        float phiC = 0.0f;
        if (row != NULL) {
            uint32_t hb = 0;
            memcpy(&hb, &h, sizeof(hb));
            if (row->hBits != hb) {
                row->hBits = hb;
                row->phiCenterDeg = surroundPhiForTexV(bf, y + 0.5f * h);
            }
            phiC = row->phiCenterDeg;
        }
        else {
            phiC = surroundPhiForTexV(bf, y + 0.5f * h);
        }
        float azC = dc + (0.5f - (x + 0.5f * w)) * Wc;
        float thC = overlaySurroundBandAngleForAzimuth(e, phiC, azC);
        float wB = w * Wc / Wb;
        float uC = 0.5f - (thC - bf->bandCenterDeg) / Wb;
        float xB = uC - 0.5f * wB;
        if (xB + wB <= 0.0f || xB >= 1.0f) {
            continue;
        }
        float halfTh = 0.5f * wB * Wb;
        float I = 0.0f;
        if (row == NULL) {
            float phiTop = surroundPhiForTexV(bf, y);
            float azRelC = 0.0f, elevC = 0.0f;
            overlaySurroundBandPointWorld(e, thC, phiTop, &azRelC, &elevC);
            I = elevC + halfTh - clrFloor;
            if (I >= 0.0f) {
                I = -90.0f;
                for (int k = -2; k <= 2; k++) {
                    float Ik = surroundClearanceIntrusionDeg(bf, clr, thC + 0.5f * (float)k * halfTh,
                                                             phiTop, clrFloor);
                    if (Ik > I) I = Ik;
                }
            }
        }
        else {
            float elevC = 0.0f, azC2 = 0.0f;
            if (!surroundEnvRowRead(cache, row, e, thC, &elevC, &azC2)) {
                overlaySurroundBandPointWorld(e, thC, row->phiTopDeg, &azC2, &elevC);
            }
            I = elevC + halfTh - clrFloor;
            if (I >= 0.0f) {
                // The same five samples as the exact path (the centre one is the read above);
                // once one is fully faded the rest cannot change the result.
                static const int order[5] = { 0, -2, 2, -1, 1 };
                I = -90.0f;
                for (int n = 0; n < 5 && I < OVERLAY_SURROUND_CLEARANCE_FADE_DEG; n++) {
                    int k = order[n];
                    float th = thC + 0.5f * (float)k * halfTh;
                    float elev = elevC, az = azC2, Ik = 0.0f;
                    if (k == 0 || surroundEnvRowRead(cache, row, e, th, &elev, &az)) {
                        Ik = elev < clrFloor
                                ? elev - clrFloor
                                : elev - surroundEnvCeilingDeg(cache, clr, az + yawOffDeg);
                    }
                    else {
                        Ik = surroundClearanceIntrusionDeg(bf, clr, th, row->phiTopDeg, clrFloor);
                    }
                    if (Ik > I) I = Ik;
                }
            }
        }
        float keep = 1.0f - smoothstep01(0.0f, OVERLAY_SURROUND_CLEARANCE_FADE_DEG, I);
        if (keep <= 0.004f) {
            continue;
        }
        it.colorAlpha[3] *= keep;
        it.rect[0] = xB;
        it.rect[2] = wB;
        inst[outN++] = it;
    }
    return outN;
}

static XrQuaternionf surroundQuatFromTo(Vec3 a, Vec3 b) {
    Vec3 c = vecCross(a, b);
    float d = vecDot(a, b);
    XrQuaternionf q = { c.x, c.y, c.z, 1.0f + d };
    float l = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(l > 1e-6f)) {
        XrQuaternionf id = { 0.0f, 0.0f, 0.0f, 1.0f };
        return id;
    }
    q.x /= l;
    q.y /= l;
    q.z /= l;
    q.w /= l;
    return q;
}

static Vec3 surroundBandNormal(float yawRad, float elevRad) {
    float se = sinf(elevRad), ce = cosf(elevRad);
    return (Vec3){ se * sinf(yawRad), ce, se * cosf(yawRad) };
}

float overlaySurroundTexYawStepDeg(float centerElevDeg) {
    if (!isfinite(centerElevDeg)) {
        return OVERLAY_SURROUND_TEX_YAW_STEP_MIN_DEG;
    }
    float e = degToRad(fabsf(clampf(centerElevDeg, -80.0f, 80.0f)));
    float se = sinf(e);
    float ce = cosf(e);
    // Worst-case world-azimuth shift per deg of texYaw lag under rigid normal-to-normal rotation:
    // midline sin^2(e) plus off-midline row shear conservatively bounded across 1..5 rows.
    float sens = se * se + 0.25f * se / (ce > 0.12f ? ce : 0.12f);
    if (sens <= 1e-6f) {
        return OVERLAY_SURROUND_TEX_YAW_STEP_MAX_DEG;
    }
    return clampf(OVERLAY_SURROUND_TEX_YAW_POP_DEG / sens,
                  OVERLAY_SURROUND_TEX_YAW_STEP_MIN_DEG, OVERLAY_SURROUND_TEX_YAW_STEP_MAX_DEG);
}

float overlaySurroundStepTexYaw(float levelYawRad, float centerElevDeg, float prevTexYawRad,
                                int prevValid) {
    if (!isfinite(levelYawRad)) {
        return prevValid ? prevTexYawRad : 0.0f;
    }
    if (prevValid && isfinite(prevTexYawRad)) {
        float diff = levelYawRad - prevTexYawRad;
        while (diff > (float)M_PI) diff -= 2.0f * (float)M_PI;
        while (diff <= -(float)M_PI) diff += 2.0f * (float)M_PI;
        if (fabsf(diff) <= degToRad(overlaySurroundTexYawStepDeg(centerElevDeg))) {
            return prevTexYawRad;
        }
    }
    return levelYawRad;
}

void overlaySurroundApplyLevelResidual(OverlaySurfaceGeom* s, Vec3 anchorPos,
                                       float centerElevDeg, float texYawRad, float levelYawRad) {
    if (s == NULL || texYawRad == levelYawRad || !isfinite(texYawRad) || !isfinite(levelYawRad)
        || !isfinite(centerElevDeg)) {
        return;
    }
    float e = degToRad(clampf(centerElevDeg, -80.0f, 80.0f));
    XrQuaternionf q = surroundQuatFromTo(surroundBandNormal(texYawRad, e),
                                         surroundBandNormal(levelYawRad, e));
    s->axisPose.orientation = quatNorm(quatMul(q, s->axisPose.orientation));
    s->quadPose.orientation = quatNorm(quatMul(q, s->quadPose.orientation));
    Vec3 off = { s->quadPose.position.x - anchorPos.x, s->quadPose.position.y - anchorPos.y,
                 s->quadPose.position.z - anchorPos.z };
    Vec3 r = quatRotate(q, off);
    s->quadPose.position.x = anchorPos.x + r.x;
    s->quadPose.position.y = anchorPos.y + r.y;
    s->quadPose.position.z = anchorPos.z + r.z;
}

int overlayBuildSurroundFlatSegments(const OverlaySurfaceGeom* cylSurf,
                                     OverlaySurroundSegment* outSegs, int maxSegs) {
    if (cylSurf == NULL || outSegs == NULL || maxSegs <= 0
            || cylSurf->radius <= 1e-4f || cylSurf->centralAngle <= 1e-4f
            || cylSurf->aspectRatio <= 1e-4f) {
        return 0;
    }
    float spanDeg = cylSurf->centralAngle * (180.0f / (float)M_PI);
    float maxSegDeg = OVERLAY_SURROUND_FLAT_SEG_MAX_DEG;
    if (cylSurf->useConicalProjection && cylSurf->conicalChordTolM > 1e-5f
            && cylSurf->conicalBaseRadius > 0.05f) {
        // Bound tangent-to-arc deviation r * (1 / cos(halfA) - 1) <= conicalChordTolM
        float cosMax = 1.0f / (1.0f + cylSurf->conicalChordTolM / cylSurf->conicalBaseRadius);
        if (cosMax < 1.0f && cosMax > 0.5f) {
            float adaptiveDeg = 2.0f * acosf(cosMax) * (180.0f / (float)M_PI);
            if (adaptiveDeg < maxSegDeg) {
                maxSegDeg = adaptiveDeg;
            }
        }
    }
    int n = (int)ceilf((spanDeg / maxSegDeg) - 1e-4f);
    if (n < 1) n = 1;
    if (n > maxSegs) n = maxSegs;
    if (n > OVERLAY_SURROUND_MAX_SEGMENTS) n = OVERLAY_SURROUND_MAX_SEGMENTS;

    float segAngle = cylSurf->centralAngle / (float)n;
    float tanHalfSeg = tanf(segAngle * 0.5f);
    Vec3 localUp = { 0.0f, 1.0f, 0.0f };
    Vec3 localRight = { 1.0f, 0.0f, 0.0f };

    if (cylSurf->useConicalProjection && cylSurf->conicalBandHeight > 1e-4f
            && cylSurf->conicalBaseRadius > 1e-4f) {
        // Watertight flat segments around axisPose's +Y axis (rectangular great-circle SURROUND
        // band when conicalTiltRad == 0, or conical frustum for hinged curved ABOVE/BELOW strips):
        // Each segment yaws by localYaw about axisPose +Y, then pitches by conicalTiltRad
        // about its own local +X (zero roll relative to axisPose). Circle radius at signed
        // distance t from hinge/midline circle along segment +Y is R(t) = baseR - t * sin(tilt).
        float tilt = cylSurf->conicalTiltRad;
        float ct = cosf(tilt);
        float st = sinf(tilt);
        float baseR = cylSurf->conicalBaseRadius;
        float s = cylSurf->conicalHingeOffsetS;
        float segH = cylSurf->conicalBandHeight;
        float tTop = s + segH * 0.5f;
        float tBot = s - segH * 0.5f;
        float rMid = baseR - s * st;
        float rTop = baseR - tTop * st;
        float rBot = baseR - tBot * st;
        if (rMid < 0.05f) rMid = 0.05f;
        if (rTop < 0.05f) rTop = 0.05f;
        if (rBot < 0.05f) rBot = 0.05f;
        float yMidLocal = cylSurf->conicalHingeOffsetY + s * ct;
        float segW = 2.0f * rMid * tanHalfSeg;
        float topW = 2.0f * rTop * tanHalfSeg;
        float botW = 2.0f * rBot * tanHalfSeg;
        XrQuaternionf pitchQ = axisAngleQuat(localRight, tilt);

        for (int i = 0; i < n; i++) {
            float u0 = (float)i / (float)n;
            float u1 = (float)(i + 1) / (float)n;
            float uMid = 0.5f * (u0 + u1);
            // u=0 is left (+centralAngle/2 around axis +Y), u=1 is right (-centralAngle/2)
            float localYaw = (0.5f - uMid) * cylSurf->centralAngle;
            XrQuaternionf azQ = quatNorm(quatMul(cylSurf->axisPose.orientation,
                                                 axisAngleQuat(localUp, localYaw)));
            XrQuaternionf segOri = quatNorm(quatMul(azQ, pitchQ));
            Vec3 localPos = {
                -rMid * sinf(localYaw),
                yMidLocal,
                -rMid * cosf(localYaw)
            };
            Vec3 worldOff = quatRotate(cylSurf->axisPose.orientation, localPos);
            outSegs[i].pose.orientation = segOri;
            outSegs[i].pose.position.x = cylSurf->axisPose.position.x + worldOff.x;
            outSegs[i].pose.position.y = cylSurf->axisPose.position.y + worldOff.y;
            outSegs[i].pose.position.z = cylSurf->axisPose.position.z + worldOff.z;
            outSegs[i].width = segW;
            outSegs[i].topWidth = topW;
            outSegs[i].botWidth = botW;
            outSegs[i].height = segH;
            outSegs[i].u0 = u0;
            outSegs[i].u1 = u1;
        }
        return n;
    }

    float r = cylSurf->radius;
    float segW = 2.0f * r * tanHalfSeg;
    float segH = (r * cylSurf->centralAngle) / cylSurf->aspectRatio;
    Vec3 forwardAtR = { 0.0f, 0.0f, -r };

    for (int i = 0; i < n; i++) {
        float u0 = (float)i / (float)n;
        float u1 = (float)(i + 1) / (float)n;
        float uMid = 0.5f * (u0 + u1);
        float localYaw = (0.5f - uMid) * cylSurf->centralAngle;
        XrQuaternionf segOri = quatNorm(quatMul(cylSurf->axisPose.orientation,
                                                axisAngleQuat(localUp, localYaw)));
        Vec3 off = quatRotate(segOri, forwardAtR);
        outSegs[i].pose.orientation = segOri;
        outSegs[i].pose.position.x = cylSurf->axisPose.position.x + off.x;
        outSegs[i].pose.position.y = cylSurf->axisPose.position.y + off.y;
        outSegs[i].pose.position.z = cylSurf->axisPose.position.z + off.z;
        outSegs[i].width = segW;
        outSegs[i].topWidth = segW;
        outSegs[i].botWidth = segW;
        outSegs[i].height = segH;
        outSegs[i].u0 = u0;
        outSegs[i].u1 = u1;
    }
    return n;
}

int overlayBuildSurroundProjVertices(const OverlaySurroundSegment* segs, int segCount,
                                     int drawTexW, int drawTexH, int projSrcW, int projSrcH,
                                     float* outVerts, int maxVertFloats) {
    if (segs == NULL || outVerts == NULL || segCount <= 0
            || segCount * 4 * 6 > maxVertFloats) {
        return 0;
    }
    float uScale = projSrcW > 0 ? ((float)drawTexW / (float)projSrcW) : 1.0f;
    float vScale = projSrcH > 0 ? ((float)drawTexH / (float)projSrcH) : 1.0f;
    for (int i = 0; i < segCount; i++) {
        const OverlaySurroundSegment* s = &segs[i];
        float topW = s->topWidth > 1e-4f ? s->topWidth : s->width;
        float botW = s->botWidth > 1e-4f ? s->botWidth : s->width;
        float hwt = topW * 0.5f;
        float hwb = botW * 0.5f;
        float hh = s->height * 0.5f;
        Vec3 localCorners[4] = {
            { -hwt,  hh, 0.0f }, // top-left
            {  hwt,  hh, 0.0f }, // top-right
            { -hwb, -hh, 0.0f }, // bottom-left
            {  hwb, -hh, 0.0f }  // bottom-right
        };
        float uvqCorners[4][3] = {
            { s->u0 * uScale * topW, vScale * topW, topW },
            { s->u1 * uScale * topW, vScale * topW, topW },
            { s->u0 * uScale * botW, 0.0f,          botW },
            { s->u1 * uScale * botW, 0.0f,          botW }
        };
        float* vDst = outVerts + i * 4 * 6;
        for (int c = 0; c < 4; c++) {
            Vec3 rot = quatRotate(s->pose.orientation, localCorners[c]);
            vDst[c * 6 + 0] = s->pose.position.x + rot.x;
            vDst[c * 6 + 1] = s->pose.position.y + rot.y;
            vDst[c * 6 + 2] = s->pose.position.z + rot.z;
            vDst[c * 6 + 3] = uvqCorners[c][0];
            vDst[c * 6 + 4] = uvqCorners[c][1];
            vDst[c * 6 + 5] = uvqCorners[c][2];
        }
    }
    return segCount;
}

static inline uint64_t overlayFnvMixU32(uint64_t h, uint32_t v) {
    h ^= (uint64_t)v;
    h *= 1099511628211ULL;
    return h;
}

static inline uint32_t overlayFloatBitsU32(float f) {
    uint32_t b = 0;
    memcpy(&b, &f, sizeof(b));
    return b;
}

uint64_t overlayDanmakuContentHash(const OverlayDanmakuContentHashIn* in) {
    if (in == NULL || in->renderLayout == NULL) {
        return 0ULL;
    }
    const OverlayDanmakuZoneLayout* renderLayout = in->renderLayout;
    uint64_t h = 14695981039346656037ULL;
    h = overlayFnvMixU32(h, (uint32_t)in->texW);
    h = overlayFnvMixU32(h, (uint32_t)in->texH);
    h = overlayFnvMixU32(h, (uint32_t)in->eyeCount);
    h = overlayFnvMixU32(h, (uint32_t)in->visible);
    h = overlayFnvMixU32(h, (uint32_t)in->showOutline);
    h = overlayFnvMixU32(h, (uint32_t)in->outlineMode);
    h = overlayFnvMixU32(h, (uint32_t)in->dragging);
    h = overlayFnvMixU32(h, (uint32_t)(in->atlasRevision & 0xFFFFFFFFu));
    h = overlayFnvMixU32(h, (uint32_t)(in->atlasRevision >> 32));
    int isSurround = (renderLayout->effectivePos == DANMAKU_POS_SURROUND) ? 1 : 0;
    h = overlayFnvMixU32(h, (uint32_t)renderLayout->effectivePos);
    h = overlayFnvMixU32(h, (uint32_t)lrintf(renderLayout->widthDeg * (isSurround ? 1000.0f : 100.0f)));
    h = overlayFnvMixU32(h, (uint32_t)lrintf(renderLayout->heightDeg * 100.0f));
    h = overlayFnvMixU32(h, (uint32_t)lrintf(renderLayout->featherDeg * 100.0f));
    h = overlayFnvMixU32(h, (uint32_t)lrintf(renderLayout->texMarginV * 10000.0f));
    h = overlayFnvMixU32(h, (uint32_t)lrintf(renderLayout->picU0 * 10000.0f));
    h = overlayFnvMixU32(h, (uint32_t)lrintf(renderLayout->picV0 * 10000.0f));
    h = overlayFnvMixU32(h, (uint32_t)lrintf(renderLayout->picU1 * 10000.0f));
    h = overlayFnvMixU32(h, (uint32_t)lrintf(renderLayout->picV1 * 10000.0f));
    h = overlayFnvMixU32(h, (uint32_t)lrintf(in->midPhiDeg * 100.0f));
    h = overlayFnvMixU32(h, (uint32_t)lrintf(in->farRelPhi * 100.0f));
    h = overlayFnvMixU32(h, (uint32_t)lrintf(in->backingAlphaCurrent * 1000.0f));
    h = overlayFnvMixU32(h, (uint32_t)lrintf(in->posFadeAlpha * 1000.0f));
    h = overlayFnvMixU32(h, (uint32_t)lrintf(in->effOpacity * 1000.0f));
    h = overlayFnvMixU32(h, (uint32_t)lrintf(in->backingFeatherU * 10000.0f));
    h = overlayFnvMixU32(h, (uint32_t)lrintf(in->backingFeatherV * 10000.0f));
    // SURROUND pairs the cached texture with a per-frame level-band surface whose orientation
    // updates with head yaw: 1/8-texel horizontal quantization (< 0.01 deg at 2048..3072 px)
    // avoids stale-texture drift while preserving 100% reuse when head yaw is still or e == 0.
    float fw = (float)in->texW * (isSurround ? 8.0f : 1.0f);
    float fh = (float)in->texH;
    for (int i = 0; i < in->visible && in->gpuInst != NULL; i++) {
        const DanmakuGpuInstance* inst = &in->gpuInst[i];
        h = overlayFnvMixU32(h, (uint32_t)lrintf(inst->rect[0] * fw));
        h = overlayFnvMixU32(h, (uint32_t)lrintf(inst->rect[1] * fh));
        h = overlayFnvMixU32(h, (uint32_t)lrintf(inst->rect[2] * fw));
        h = overlayFnvMixU32(h, (uint32_t)lrintf(inst->rect[3] * fh));
        h = overlayFnvMixU32(h, overlayFloatBitsU32(inst->uv[0]));
        h = overlayFnvMixU32(h, overlayFloatBitsU32(inst->uv[1]));
        h = overlayFnvMixU32(h, overlayFloatBitsU32(inst->uv[2]));
        h = overlayFnvMixU32(h, overlayFloatBitsU32(inst->uv[3]));
        h = overlayFnvMixU32(h, (uint32_t)lrintf(inst->colorAlpha[0] * 255.0f));
        h = overlayFnvMixU32(h, (uint32_t)lrintf(inst->colorAlpha[1] * 255.0f));
        h = overlayFnvMixU32(h, (uint32_t)lrintf(inst->colorAlpha[2] * 255.0f));
        h = overlayFnvMixU32(h, (uint32_t)lrintf(inst->colorAlpha[3] * 255.0f));
        h = overlayFnvMixU32(h, (uint32_t)lrintf(inst->phiDeg * 100.0f));
    }
    return h;
}

static int overlayPoseNearEqual(XrPosef a, XrPosef b, float posEps) {
    if (fabsf(a.position.x - b.position.x) > posEps
            || fabsf(a.position.y - b.position.y) > posEps
            || fabsf(a.position.z - b.position.z) > posEps) {
        return 0;
    }
    float dot = a.orientation.x * b.orientation.x
            + a.orientation.y * b.orientation.y
            + a.orientation.z * b.orientation.z
            + a.orientation.w * b.orientation.w;
    return fabsf(dot) > 0.9999998f;
}

int overlayDanmakuProjSwapUnchanged(const OverlayDanmakuProjSwapCheck* chk) {
    if (chk == NULL || !chk->cacheValid || chk->surface == NULL || chk->cacheSurface == NULL
            || chk->allocW != chk->cacheAllocW || chk->allocH != chk->cacheAllocH) {
        return 0;
    }
    const OverlaySurfaceGeom* a = chk->surface;
    const OverlaySurfaceGeom* b = chk->cacheSurface;
    if (a->useCylinder != b->useCylinder
            || a->useConicalProjection != b->useConicalProjection
            || !overlayPoseNearEqual(a->axisPose, b->axisPose, 1e-4f)
            || !overlayPoseNearEqual(a->quadPose, b->quadPose, 1e-4f)
            || fabsf(a->radius - b->radius) > 1e-4f
            || fabsf(a->centralAngle - b->centralAngle) > 1e-4f
            || fabsf(a->aspectRatio - b->aspectRatio) > 1e-4f
            || fabsf(a->quadWidth - b->quadWidth) > 1e-4f
            || fabsf(a->quadHeight - b->quadHeight) > 1e-4f
            || fabsf(a->conicalTiltRad - b->conicalTiltRad) > 1e-4f
            || fabsf(a->conicalBaseRadius - b->conicalBaseRadius) > 1e-4f
            || fabsf(a->conicalHingeOffsetY - b->conicalHingeOffsetY) > 1e-4f
            || fabsf(a->conicalHingeOffsetS - b->conicalHingeOffsetS) > 1e-4f
            || fabsf(a->conicalBandHeight - b->conicalBandHeight) > 1e-4f
            || fabsf(a->conicalChordTolM - b->conicalChordTolM) > 1e-5f) {
        return 0;
    }
    for (int e = 0; e < 2; e++) {
        if (chk->pv[e].visible != chk->cachePvVis[e]
                || chk->pv[e].width != chk->cachePvW[e]
                || chk->pv[e].height != chk->cachePvH[e]) {
            return 0;
        }
        if (!overlayPoseNearEqual(chk->eyePoses[e], chk->cacheEyePoses[e], 1e-4f)) {
            return 0;
        }
        if (fabsf(chk->eyeFullFovs[e].angleLeft - chk->cacheEyeFullFovs[e].angleLeft) > 1e-4f
                || fabsf(chk->eyeFullFovs[e].angleRight - chk->cacheEyeFullFovs[e].angleRight) > 1e-4f
                || fabsf(chk->eyeFullFovs[e].angleUp - chk->cacheEyeFullFovs[e].angleUp) > 1e-4f
                || fabsf(chk->eyeFullFovs[e].angleDown - chk->cacheEyeFullFovs[e].angleDown) > 1e-4f) {
            return 0;
        }
        if (chk->pv[e].visible
                && (fabsf(chk->pv[e].fov.angleLeft - chk->cacheNarrowFovs[e].angleLeft) > 1e-4f
                    || fabsf(chk->pv[e].fov.angleRight - chk->cacheNarrowFovs[e].angleRight) > 1e-4f
                    || fabsf(chk->pv[e].fov.angleUp - chk->cacheNarrowFovs[e].angleUp) > 1e-4f
                    || fabsf(chk->pv[e].fov.angleDown - chk->cacheNarrowFovs[e].angleDown) > 1e-4f)) {
            return 0;
        }
    }
    return 1;
}

static float evalFrustumPlane(Vec3 p, int planeIdx, float param) {
    switch (planeIdx) {
        case 0: return -p.z - param;         // near plane: z <= -nearZ
        case 1: return p.x + p.z * param;    // left plane: x / (-z) >= tan(left)
        case 2: return -p.x - p.z * param;   // right plane: x / (-z) <= tan(right)
        case 3: return p.y + p.z * param;    // down plane: y / (-z) >= tan(down)
        default: return -p.y - p.z * param;  // up plane: y / (-z) <= tan(up)
    }
}

static int clipPolyAgainstFrustumPlane(const Vec3* inPts, int inCount,
                                       Vec3* outPts, int maxOut,
                                       int planeIdx, float param) {
    if (inCount <= 0) {
        return 0;
    }
    int outCount = 0;
    Vec3 prev = inPts[inCount - 1];
    float dPrev = evalFrustumPlane(prev, planeIdx, param);
    for (int i = 0; i < inCount; i++) {
        Vec3 cur = inPts[i];
        float dCur = evalFrustumPlane(cur, planeIdx, param);
        int prevIn = (dPrev >= 0.0f);
        int curIn = (dCur >= 0.0f);
        if (prevIn != curIn) {
            float denom = dPrev - dCur;
            float t = (fabsf(denom) > 1e-8f) ? clampf(dPrev / denom, 0.0f, 1.0f) : 0.5f;
            if (outCount < maxOut) {
                outPts[outCount].x = prev.x + t * (cur.x - prev.x);
                outPts[outCount].y = prev.y + t * (cur.y - prev.y);
                outPts[outCount].z = prev.z + t * (cur.z - prev.z);
                outCount++;
            }
        }
        if (curIn && outCount < maxOut) {
            outPts[outCount++] = cur;
        }
        prev = cur;
        dPrev = dCur;
    }
    return outCount;
}

static void accumulateClippedSegmentBounds(const OverlaySurroundSegment* seg,
                                           Vec3 eyePos, XrQuaternionf invEyeQ,
                                           const float planeParams[5],
                                           int* ioAny,
                                           float* ioMinX, float* ioMaxX,
                                           float* ioMinY, float* ioMaxY) {
    float topW = seg->topWidth > 1e-4f ? seg->topWidth : seg->width;
    float botW = seg->botWidth > 1e-4f ? seg->botWidth : seg->width;
    float hwt = topW * 0.5f;
    float hwb = botW * 0.5f;
    float hh = seg->height * 0.5f;
    // Polygon perimeter loop order (TL -> TR -> BR -> BL) for Sutherland-Hodgman clipping
    Vec3 localCorners[4] = {
        { -hwt,  hh, 0.0f },
        {  hwt,  hh, 0.0f },
        {  hwb, -hh, 0.0f },
        { -hwb, -hh, 0.0f }
    };
    Vec3 polyA[12], polyB[12];
    int count = 4;
    for (int c = 0; c < 4; c++) {
        Vec3 wOff = quatRotate(seg->pose.orientation, localCorners[c]);
        Vec3 wPos = {
            seg->pose.position.x + wOff.x,
            seg->pose.position.y + wOff.y,
            seg->pose.position.z + wOff.z
        };
        polyA[c] = quatRotate(invEyeQ, vecSub(wPos, eyePos));
    }
    Vec3* src = polyA;
    Vec3* dst = polyB;
    for (int p = 0; p < 5; p++) {
        count = clipPolyAgainstFrustumPlane(src, count, dst, 12, p, planeParams[p]);
        if (count == 0) {
            return;
        }
        Vec3* tmp = src;
        src = dst;
        dst = tmp;
    }
    for (int i = 0; i < count; i++) {
        float negZ = -src[i].z;
        if (negZ <= 1e-5f) {
            continue;
        }
        float ax = atan2f(src[i].x, negZ);
        float ay = atan2f(src[i].y, negZ);
        if (!(*ioAny)) {
            *ioMinX = *ioMaxX = ax;
            *ioMinY = *ioMaxY = ay;
            *ioAny = 1;
        }
        else {
            if (ax < *ioMinX) *ioMinX = ax;
            if (ax > *ioMaxX) *ioMaxX = ax;
            if (ay < *ioMinY) *ioMinY = ay;
            if (ay > *ioMaxY) *ioMaxY = ay;
        }
    }
}

int overlayComputeDanmakuProjView(const OverlaySurfaceGeom* surf,
                                  XrPosef eyePose, XrFovf eyeFullFov,
                                  int recommendedEyeW, int recommendedEyeH,
                                  int maxEyeW, int maxEyeH, int glMaxTexSize,
                                  float marginDeg,
                                  OverlayDanmakuProjView* out) {
    if (surf == NULL || out == NULL) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    float fullHFovRad = eyeFullFov.angleRight - eyeFullFov.angleLeft;
    float fullVFovRad = eyeFullFov.angleUp - eyeFullFov.angleDown;
    if (fullHFovRad <= 1e-3f || fullVFovRad <= 1e-3f) {
        return 0;
    }

    OverlaySurroundSegment segs[OVERLAY_SURROUND_MAX_SEGMENTS];
    int segCount = 0;
    if (surf->useConicalProjection || surf->useCylinder) {
        segCount = overlayBuildSurroundFlatSegments(surf, segs, OVERLAY_SURROUND_MAX_SEGMENTS);
    }
    else if (surf->quadWidth > 1e-4f && surf->quadHeight > 1e-4f) {
        memset(&segs[0], 0, sizeof(segs[0]));
        segs[0].pose = surf->quadPose;
        segs[0].width = surf->quadWidth;
        segs[0].topWidth = surf->quadWidth;
        segs[0].botWidth = surf->quadWidth;
        segs[0].height = surf->quadHeight;
        segs[0].u0 = 0.0f;
        segs[0].u1 = 1.0f;
        segCount = 1;
    }
    if (segCount <= 0) {
        return 0;
    }

    Vec3 eyePos = { eyePose.position.x, eyePose.position.y, eyePose.position.z };
    XrQuaternionf invEyeQ = quatConj(eyePose.orientation);
    float planeParams[5] = {
        0.05f,
        tanf(eyeFullFov.angleLeft),
        tanf(eyeFullFov.angleRight),
        tanf(eyeFullFov.angleDown),
        tanf(eyeFullFov.angleUp)
    };
    int anyVis = 0;
    float minX = 0.0f, maxX = 0.0f, minY = 0.0f, maxY = 0.0f;
    for (int i = 0; i < segCount; i++) {
        accumulateClippedSegmentBounds(&segs[i], eyePos, invEyeQ, planeParams,
                                       &anyVis, &minX, &maxX, &minY, &maxY);
    }
    if (!anyVis) {
        out->visible = 0;
        return 0;
    }

    float marginRad = degToRad(marginDeg >= 0.0f ? marginDeg : OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG);
    float angleLeft = clampf(minX - marginRad, eyeFullFov.angleLeft, eyeFullFov.angleRight);
    float angleRight = clampf(maxX + marginRad, eyeFullFov.angleLeft, eyeFullFov.angleRight);
    float angleDown = clampf(minY - marginRad, eyeFullFov.angleDown, eyeFullFov.angleUp);
    float angleUp = clampf(maxY + marginRad, eyeFullFov.angleDown, eyeFullFov.angleUp);

    // Ensure non-degenerate angular span (>= 1 deg inside eyeFullFov)
    float minSpanRad = degToRad(1.0f);
    if (angleRight - angleLeft < minSpanRad) {
        float mid = 0.5f * (angleLeft + angleRight);
        angleLeft = clampf(mid - 0.5f * minSpanRad, eyeFullFov.angleLeft, eyeFullFov.angleRight);
        angleRight = clampf(mid + 0.5f * minSpanRad, eyeFullFov.angleLeft, eyeFullFov.angleRight);
    }
    if (angleUp - angleDown < minSpanRad) {
        float mid = 0.5f * (angleDown + angleUp);
        angleDown = clampf(mid - 0.5f * minSpanRad, eyeFullFov.angleDown, eyeFullFov.angleUp);
        angleUp = clampf(mid + 0.5f * minSpanRad, eyeFullFov.angleDown, eyeFullFov.angleUp);
    }
    if (angleRight <= angleLeft + 1e-4f || angleUp <= angleDown + 1e-4f) {
        return 0;
    }

    float fullHFovDeg = fullHFovRad * (180.0f / (float)M_PI);
    float fullVFovDeg = fullVFovRad * (180.0f / (float)M_PI);
    float fovWDeg = (angleRight - angleLeft) * (180.0f / (float)M_PI);
    float fovHDeg = (angleUp - angleDown) * (180.0f / (float)M_PI);

    int recW = recommendedEyeW > 0 ? recommendedEyeW : 2048;
    int recH = recommendedEyeH > 0 ? recommendedEyeH : 2048;
    float nativePxPerDegX = (float)recW / fullHFovDeg;
    float nativePxPerDegY = (float)recH / fullVFovDeg;

    float fullTanSpanX = tanf(eyeFullFov.angleRight) - tanf(eyeFullFov.angleLeft);
    float fullTanSpanY = tanf(eyeFullFov.angleUp) - tanf(eyeFullFov.angleDown);
    float narrowTanSpanX = tanf(angleRight) - tanf(angleLeft);
    float narrowTanSpanY = tanf(angleUp) - tanf(angleDown);

    // Meet headset native density in BOTH angular (px/deg) and tangent-plane (px/unit tan)
    // metrics without applying any extra supersampling beyond native.
    float reqW = fovWDeg * nativePxPerDegX;
    if (fullTanSpanX > 1e-4f) {
        float tanReqW = narrowTanSpanX * ((float)recW / fullTanSpanX);
        if (tanReqW > reqW) reqW = tanReqW;
    }
    float reqH = fovHDeg * nativePxPerDegY;
    if (fullTanSpanY > 1e-4f) {
        float tanReqH = narrowTanSpanY * ((float)recH / fullTanSpanY);
        if (tanReqH > reqH) reqH = tanReqH;
    }

    int maxCapW = OVERLAY_DANMAKU_PROJ_MAX_DIM;
    int maxCapH = OVERLAY_DANMAKU_PROJ_MAX_DIM;
    if (glMaxTexSize > 0 && glMaxTexSize < maxCapW) maxCapW = glMaxTexSize;
    if (glMaxTexSize > 0 && glMaxTexSize < maxCapH) maxCapH = glMaxTexSize;
    if (maxEyeW > 0 && maxEyeW < maxCapW) maxCapW = maxEyeW;
    if (maxEyeH > 0 && maxEyeH < maxCapH) maxCapH = maxEyeH;
    if (maxCapW < OVERLAY_DANMAKU_PROJ_MIN_DIM) maxCapW = OVERLAY_DANMAKU_PROJ_MIN_DIM;
    if (maxCapH < OVERLAY_DANMAKU_PROJ_MIN_DIM) maxCapH = OVERLAY_DANMAKU_PROJ_MIN_DIM;

    int w = ((int)ceilf(reqW) + 3) & ~3;
    int h = ((int)ceilf(reqH) + 3) & ~3;
    int cappedX = 0, cappedY = 0;
    if (w > maxCapW) {
        w = maxCapW;
        cappedX = 1;
    }
    if (h > maxCapH) {
        h = maxCapH;
        cappedY = 1;
    }
    if (w < OVERLAY_DANMAKU_PROJ_MIN_DIM) w = OVERLAY_DANMAKU_PROJ_MIN_DIM;
    if (h < OVERLAY_DANMAKU_PROJ_MIN_DIM) h = OVERLAY_DANMAKU_PROJ_MIN_DIM;

    // Cap total per-eye pixel area (<= 2.5 MP) so extreme head roll lowers density uniformly
    // rather than ballooning swapchain VRAM.
    int64_t area = (int64_t)w * (int64_t)h;
    if (area > (int64_t)OVERLAY_DANMAKU_PROJ_MAX_PIXELS) {
        float scale = sqrtf((float)OVERLAY_DANMAKU_PROJ_MAX_PIXELS / (float)area);
        w = ((int)floorf((float)w * scale)) & ~3;
        h = ((int)floorf((float)h * scale)) & ~3;
        if (w < OVERLAY_DANMAKU_PROJ_MIN_DIM) w = OVERLAY_DANMAKU_PROJ_MIN_DIM;
        if (h < OVERLAY_DANMAKU_PROJ_MIN_DIM) h = OVERLAY_DANMAKU_PROJ_MIN_DIM;
        cappedX = 1;
        cappedY = 1;
    }

    out->visible = 1;
    out->fov.angleLeft = angleLeft;
    out->fov.angleRight = angleRight;
    out->fov.angleDown = angleDown;
    out->fov.angleUp = angleUp;
    out->width = w;
    out->height = h;
    out->fovWDeg = fovWDeg;
    out->fovHDeg = fovHDeg;
    out->pxPerDegX = (float)w / fovWDeg;
    out->pxPerDegY = (float)h / fovHDeg;
    out->nativePxPerDegX = nativePxPerDegX;
    out->nativePxPerDegY = nativePxPerDegY;
    out->cappedX = cappedX;
    out->cappedY = cappedY;
    return 1;
}

static void computeProjPoolBucket(int wantW, int wantH, int maxCapW, int maxCapH,
                                  int* outW, int* outH) {
    int bw = ((wantW + 128) + 255) & ~255;
    int bh = ((wantH + 128) + 127) & ~127;
    if (bw > maxCapW) bw = maxCapW;
    if (bh > maxCapH) bh = maxCapH;
    if (bw < 256) bw = 256 < maxCapW ? 256 : maxCapW;
    if (bh < 128) bh = 128 < maxCapH ? 128 : maxCapH;

    if ((int64_t)bw * (int64_t)bh > (int64_t)OVERLAY_DANMAKU_PROJ_MAX_PIXELS) {
        bw = (wantW + 63) & ~63;
        bh = (wantH + 63) & ~63;
        if (bw > maxCapW) bw = maxCapW;
        if (bh > maxCapH) bh = maxCapH;
        if (bw < OVERLAY_DANMAKU_PROJ_MIN_DIM) bw = OVERLAY_DANMAKU_PROJ_MIN_DIM;
        if (bh < OVERLAY_DANMAKU_PROJ_MIN_DIM) bh = OVERLAY_DANMAKU_PROJ_MIN_DIM;
    }
    int64_t area = (int64_t)bw * (int64_t)bh;
    if (area > (int64_t)OVERLAY_DANMAKU_PROJ_MAX_PIXELS) {
        float scale = sqrtf((float)OVERLAY_DANMAKU_PROJ_MAX_PIXELS / (float)area);
        bw = ((int)floorf((float)bw * scale)) & ~3;
        bh = ((int)floorf((float)bh * scale)) & ~3;
        if (bw < OVERLAY_DANMAKU_PROJ_MIN_DIM) bw = OVERLAY_DANMAKU_PROJ_MIN_DIM;
        if (bh < OVERLAY_DANMAKU_PROJ_MIN_DIM) bh = OVERLAY_DANMAKU_PROJ_MIN_DIM;
    }
    *outW = bw;
    *outH = bh;
}

void overlayDanmakuProjPoolInit(OverlayDanmakuProjPoolState* st) {
    if (st == NULL) {
        return;
    }
    memset(st, 0, sizeof(*st));
}

int overlayStepDanmakuProjPool(OverlayDanmakuProjPoolState* st,
                               int wantW, int wantH,
                               int maxCapW, int maxCapH,
                               int dragging, int64_t nowNs,
                               int* outNewW, int* outNewH) {
    if (st == NULL) {
        return 0;
    }
    int capW = maxCapW > OVERLAY_DANMAKU_PROJ_MIN_DIM ? maxCapW : OVERLAY_DANMAKU_PROJ_MAX_DIM;
    int capH = maxCapH > OVERLAY_DANMAKU_PROJ_MIN_DIM ? maxCapH : OVERLAY_DANMAKU_PROJ_MAX_DIM;
    if (capW > OVERLAY_DANMAKU_PROJ_MAX_DIM) capW = OVERLAY_DANMAKU_PROJ_MAX_DIM;
    if (capH > OVERLAY_DANMAKU_PROJ_MAX_DIM) capH = OVERLAY_DANMAKU_PROJ_MAX_DIM;

    int ww = wantW < OVERLAY_DANMAKU_PROJ_MIN_DIM ? OVERLAY_DANMAKU_PROJ_MIN_DIM : (wantW > capW ? capW : wantW);
    int wh = wantH < OVERLAY_DANMAKU_PROJ_MIN_DIM ? OVERLAY_DANMAKU_PROJ_MIN_DIM : (wantH > capH ? capH : wantH);
    int64_t wantArea = (int64_t)ww * (int64_t)wh;
    if (wantArea > (int64_t)OVERLAY_DANMAKU_PROJ_MAX_PIXELS) {
        float s = sqrtf((float)OVERLAY_DANMAKU_PROJ_MAX_PIXELS / (float)wantArea);
        ww = ((int)floorf((float)ww * s)) & ~3;
        wh = ((int)floorf((float)wh * s)) & ~3;
        if (ww < OVERLAY_DANMAKU_PROJ_MIN_DIM) ww = OVERLAY_DANMAKU_PROJ_MIN_DIM;
        if (wh < OVERLAY_DANMAKU_PROJ_MIN_DIM) wh = OVERLAY_DANMAKU_PROJ_MIN_DIM;
        wantArea = (int64_t)ww * (int64_t)wh;
    }

    int bw = 0, bh = 0;
    computeProjPoolBucket(ww, wh, capW, capH, &bw, &bh);

    int minCap = capW < capH ? capW : capH;
    int sqSide = ((int)floorf(sqrtf((float)OVERLAY_DANMAKU_PROJ_MAX_PIXELS))) & ~3;
    if (sqSide > (minCap & ~3)) sqSide = minCap & ~3;
    if (sqSide < OVERLAY_DANMAKU_PROJ_MIN_DIM) sqSide = OVERLAY_DANMAKU_PROJ_MIN_DIM;

    if (st->allocW <= 0 || st->allocH <= 0) {
        st->allocW = bw;
        st->allocH = bh;
        st->underHalfSinceNs = 0;
        if (outNewW != NULL) *outNewW = bw;
        if (outNewH != NULL) *outNewH = bh;
        return 1;
    }

    int isSquareCap = (st->allocW == sqSide && st->allocH == sqSide) ? 1 : 0;
    if (!isSquareCap && (ww > st->allocW || wh > st->allocH)) {
        st->underHalfSinceNs = 0;
        // Combine axes monotonically while staying <= 2.5 MP; once growing both axes would
        // exceed the cap (e.g. head roll trading W/H around 45 deg), promote to a ~sqrt(cap)
        // square that covers all roll angles without per-frame grow thrash.
        int combW = st->allocW > bw ? st->allocW : bw;
        int combH = st->allocH > bh ? st->allocH : bh;
        int targetW = sqSide;
        int targetH = sqSide;
        if ((int64_t)combW * (int64_t)combH <= (int64_t)OVERLAY_DANMAKU_PROJ_MAX_PIXELS) {
            targetW = combW;
            targetH = combH;
        }
        if (targetW == st->allocW && targetH == st->allocH) {
            if (outNewW != NULL) *outNewW = st->allocW;
            if (outNewH != NULL) *outNewH = st->allocH;
            return 0;
        }
        st->allocW = targetW;
        st->allocH = targetH;
        if (outNewW != NULL) *outNewW = targetW;
        if (outNewH != NULL) *outNewH = targetH;
        return 1;
    }

    int64_t allocArea = (int64_t)st->allocW * (int64_t)st->allocH;
    int64_t bucketArea = (int64_t)bw * (int64_t)bh;
    int underShrinkThreshold = (wantArea * 2 < allocArea && bucketArea < allocArea) ? 1 : 0;
    // Also allow leaving the square roll cap after 10 s once sustained level-head demand
    // fits cleanly into a smaller landscape/portrait bucket (< 75% of cap area).
    if (!underShrinkThreshold && isSquareCap && (ww > st->allocW || wh > st->allocH)
            && wantArea * 4 < allocArea * 3 && bucketArea < allocArea) {
        underShrinkThreshold = 1;
    }
    if (underShrinkThreshold) {
        if (st->underHalfSinceNs == 0) {
            st->underHalfSinceNs = nowNs;
        }
        else if (!dragging && nowNs - st->underHalfSinceNs >= OVERLAY_DANMAKU_PROJ_SHRINK_DELAY_NS) {
            st->allocW = bw;
            st->allocH = bh;
            st->underHalfSinceNs = 0;
            if (outNewW != NULL) *outNewW = bw;
            if (outNewH != NULL) *outNewH = bh;
            return 1;
        }
    }
    else {
        st->underHalfSinceNs = 0;
    }

    if (outNewW != NULL) *outNewW = st->allocW;
    if (outNewH != NULL) *outNewH = st->allocH;
    return 0;
}

void overlayResolveDanmakuFrameState(int glReady, int surfaceValid,
                                     int visibleItems, int showOutline,
                                     int useConicalProj, int projRendered,
                                     int requestedEyes, int directDrawnEyes,
                                     OverlayDanmakuFrameState* out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!glReady || !surfaceValid || (visibleItems <= 0 && !showOutline)) {
        return;
    }
    out->zoneActive = 1;
    if (useConicalProj) {
        out->submitProjLayer = projRendered ? 1 : 0;
        out->submitDirectEyes = 0;
    }
    else {
        out->submitProjLayer = 0;
        out->submitDirectEyes = overlayResolveSubmittedDanmakuEyes(requestedEyes, directDrawnEyes);
    }
}

// Computes the hinged pitch angle around screenPose's local +X axis for an ABOVE or BELOW strip,
// keeping the hinge edge nearest the screen unchanged while aiming the strip's centre normal at
// the canonical viewer reference point (screenPlacementOrigin(), including the theater seat in
// in-room mode), clamped to +/- 35 deg. Pitch-0 bit-exactness with pre-branch coplanar poses
// holds for CROSS and INSIDE only.
static void computeStripHingeGeometry(XrPosef screenPose, float dEff, float zFront,
                                      float tanTop, float tanBot, float spanRad,
                                      int isAbove,
                                      float* outTiltRad, float* outHeight,
                                      float* outHingeY, float* outCenterOffsetS) {
    float yHinge = isAbove ? (dEff * tanBot) : (dEff * tanTop);
    Vec3 refWorld = screenPlacementOrigin();
    Vec3 screenPos = { screenPose.position.x, screenPose.position.y, screenPose.position.z };
    Vec3 refLocal = quatRotate(quatConj(screenPose.orientation), vecSub(refWorld, screenPos));
    float ry = refLocal.y;
    float rz = refLocal.z;
    if (rz - zFront <= 0.05f) {
        ry = 0.0f;
        rz = zFront + dEff;
    }
    float dy = ry - yHinge;
    float dz = rz - zFront;
    float distHinge = sqrtf(dy * dy + dz * dz);
    float halfSpan = 0.5f * spanRad;
    float height = 2.0f * distHinge * sinf(halfSpan);
    // Exact closed-form facing angle: s = +/- distHinge * sin(halfSpan) =>
    // dot(R - C(phi), T(phi)) == 0 solves to phi = atan2(-dy, dz) +/- halfSpan.
    float hingeElev = atan2f(-dy, dz);
    float rawTilt = isAbove ? (hingeElev + halfSpan) : (hingeElev - halfSpan);
    float maxTilt = degToRad(OVERLAY_STRIP_MAX_HINGE_TILT_DEG);
    float tilt = clampf(rawTilt, -maxTilt, maxTilt);

    *outTiltRad = tilt;
    *outHeight = height;
    *outHingeY = yHinge;
    *outCenterOffsetS = isAbove ? (height * 0.5f) : (-height * 0.5f);
}

static int buildHingedCurvedStrip(XrPosef screenPose, float dEff, float zCenter,
                                  float r, float ovAngle, float tanTop, float tanBot,
                                  float spanRad, int isAbove, OverlaySurfaceGeom* out) {
    float tiltRad = 0.0f, stripH = 0.0f, yHinge = 0.0f, offsetS = 0.0f;
    computeStripHingeGeometry(screenPose, dEff, zCenter, tanTop, tanBot, spanRad,
                              isAbove, &tiltRad, &stripH, &yHinge, &offsetS);
    if (stripH <= 1e-4f || r * ovAngle <= 1e-4f) {
        return 0;
    }
    float ct = cosf(tiltRad);
    float st = sinf(tiltRad);
    XrQuaternionf tiltQ = axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, tiltRad);
    XrQuaternionf centerOri = quatNorm(quatMul(screenPose.orientation, tiltQ));

    // Check whether a rigidly tilted circular cylinder keeps the curved hinge edge within 2 mm
    // of the unpitched screen-edge circle across the full width: max dev = 2 * sagitta * sin(|tilt|/2).
    float sagitta = r * (1.0f - cosf(ovAngle * 0.5f));
    float maxHingeDevM = 2.0f * sagitta * sinf(fabsf(tiltRad) * 0.5f);
    if (maxHingeDevM <= OVERLAY_STRIP_CYL_HINGE_DEV_MAX_M) {
        Vec3 axisLocal = {
            0.0f,
            yHinge + offsetS * ct - r * st,
            zCenter + offsetS * st + r * ct
        };
        out->useCylinder = 1;
        out->useConicalProjection = 0;
        out->axisPose = localOffset(screenPose, axisLocal);
        out->axisPose.orientation = centerOri;
        out->radius = r;
        out->centralAngle = ovAngle;
        out->aspectRatio = (r * ovAngle) / stripH;
        return 1;
    }

    // Rigid tilted cylinder would deviate > 2 mm along the curved hinge edge: use a watertight
    // conical frustum around screenPose's +Y axis hinged along the exact curved hinge arc.
    float rMid = r - offsetS * st;
    if (rMid < 0.05f) rMid = 0.05f;
    Vec3 axisLocal = { 0.0f, yHinge, zCenter + r };
    Vec3 centerLocal = { 0.0f, yHinge + offsetS * ct, zCenter + offsetS * st };

    out->useCylinder = 0;
    out->useConicalProjection = 1;
    out->axisPose = localOffset(screenPose, axisLocal);
    out->radius = r;
    out->centralAngle = ovAngle;
    out->aspectRatio = (rMid * ovAngle) / stripH;
    out->quadPose = localOffset(screenPose, centerLocal);
    out->quadPose.orientation = centerOri;
    out->quadWidth = rMid * ovAngle;
    out->quadHeight = stripH;
    out->conicalTiltRad = tiltRad;
    out->conicalBaseRadius = r;
    out->conicalHingeOffsetY = 0.0f;
    out->conicalHingeOffsetS = offsetS;
    out->conicalBandHeight = stripH;
    out->conicalChordTolM = 0.001f;
    return 1;
}

static int computeDanmakuZoneSurfaceInternal(XrPosef screenPose, float screenWidth, float screenHeight,
                                             float screenRadius, int screenCurved, int cylinderSupported,
                                             int roomOn, float screenDistM, float screenCenterElevDeg,
                                             float midDistM, const OverlayDanmakuZoneLayout* layout,
                                             int allowHinge, OverlaySurfaceGeom* out) {
    (void)roomOn;
    (void)screenCenterElevDeg;
    if (out == NULL || layout == NULL || screenWidth <= 1e-4f || screenHeight <= 1e-4f
            || layout->widthDeg <= 1.0f || layout->heightDeg <= 0.1f) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    float d = screenDistM > 0.25f ? screenDistM : 3.0f;
    float dMid = clampf(midDistM, 0.25f, d);
    if (dMid > d - OVERLAY_PROUD_M) {
        dMid = d - OVERLAY_PROUD_M;
        if (dMid < 0.25f) dMid = 0.25f;
    }

    // A2 + B6c + C4: layout elevations are screen-relative; expand surface vertically by the
    // exact margin matching layout->texMarginV (which equals 1 deg at 3 m and scales with C4 strips).
    float halfMarginDeg = (layout->texMarginV > 0.001f && layout->texMarginV < 0.45f)
            ? (layout->heightDeg * layout->texMarginV / (1.0f - 2.0f * layout->texMarginV))
            : (OVERLAY_ZONE_TEX_MARGIN_DEG * 0.5f);
    float topRelRad = degToRad(layout->topElevDeg + halfMarginDeg);
    float botRelRad = degToRad(layout->botElevDeg - halfMarginDeg);
    float tanTop = tanf(topRelRad);
    float tanBot = tanf(botRelRad);
    if (tanTop <= tanBot + 1e-4f) {
        return 0;
    }

    int canCurve = cylinderSupported ? 1 : 0;
    // ABOVE/BELOW strips hinge and tilt toward screenPlacementOrigin() (including toward the seat
    // in in-room mode) unless allowHinge == 0 (projection-failure coplanar fallback).
    // CROSS and INSIDE stay strictly coplanar (pitch-0 bit-exactness holds for CROSS/INSIDE only).
    int isStrip = (allowHinge
                   && (layout->effectivePos == DANMAKU_POS_ABOVE
                       || layout->effectivePos == DANMAKU_POS_BELOW)) ? 1 : 0;
    int isAbove = (layout->effectivePos == DANMAKU_POS_ABOVE) ? 1 : 0;
    float spanRad = topRelRad - botRelRad;

    // Case 1 (§6.13): Viewer-centred curved surface of radius d_mid when W > S + 10 deg
    if (layout->isViewerCylinder && canCurve) {
        float r = dMid;
        float centralAngle = clampf(degToRad(layout->widthDeg), 1e-3f, CYLINDER_MAX_ANGLE);
        if (isStrip) {
            return buildHingedCurvedStrip(screenPose, dMid, d - dMid, r, centralAngle,
                                          tanTop, tanBot, spanRad, isAbove, out);
        }
        float yCenter = 0.5f * r * (tanTop + tanBot);
        float cylH = r * (tanTop - tanBot);
        float arcW = r * centralAngle;
        if (cylH <= 1e-4f || arcW <= 1e-4f) {
            return 0;
        }
        // Coplanar viewer-centred cylinder: axis passes through screenPose + normal * D
        Vec3 axisLocal = { 0.0f, yCenter, d };
        out->useCylinder = 1;
        out->axisPose = localOffset(screenPose, axisLocal);
        out->radius = r;
        out->centralAngle = centralAngle;
        out->aspectRatio = arcW / cylH;
        return 1;
    }

    // Case 2: Screen-matching coaxial curved surface when W <= S + 10 deg and screen is curved
    if (canCurve && screenCurved && screenRadius > 1e-4f) {
        float screenAngle = cylinderAngle(screenWidth, screenRadius);
        float sFov = screenFovFromPlacement(screenWidth, d, screenRadius, 1);
        float scaleW = sFov > 1.0f ? (layout->widthDeg / sFov) : 1.0f;
        float ovAngle = clampf(screenAngle * scaleW, 1e-3f, CYLINDER_MAX_ANGLE);
        float distRatio = dMid / d;
        float r = screenRadius * distRatio;
        if (r < 0.10f) r = 0.10f;
        float zCenter = d - dMid;
        if (isStrip) {
            return buildHingedCurvedStrip(screenPose, dMid, zCenter, r, ovAngle,
                                          tanTop, tanBot, spanRad, isAbove, out);
        }
        float yCenter = 0.5f * dMid * (tanTop + tanBot);
        float cylH = dMid * (tanTop - tanBot);
        float arcW = r * ovAngle;
        if (cylH <= 1e-4f || arcW <= 1e-4f) {
            return 0;
        }
        Vec3 axisLocal = { 0.0f, yCenter, zCenter + r };
        out->useCylinder = 1;
        out->axisPose = localOffset(screenPose, axisLocal);
        out->radius = r;
        out->centralAngle = ovAngle;
        out->aspectRatio = arcW / cylH;
        return 1;
    }

    // Case 3: Flat quad at d_mid (or chord + proud if screen is curved & cylinder unavailable)
    float screenChordZ = 0.0f;
    if (screenCurved && screenRadius > 1e-4f) {
        float halfAngle = cylinderAngle(screenWidth, screenRadius) * 0.5f;
        screenChordZ = screenCurvedChordZ(screenRadius, halfAngle);
    }
    float zFront = d - dMid;
    if (zFront < screenChordZ + OVERLAY_PROUD_M) {
        zFront = screenChordZ + OVERLAY_PROUD_M;
    }
    float dQuad = d - zFront;
    if (dQuad < 0.25f) {
        dQuad = 0.25f;
        zFront = d - dQuad;
    }
    float quadW = 2.0f * dQuad * tanf(degToRad(layout->widthDeg * 0.5f));
    if (isStrip) {
        float tiltRad = 0.0f, quadH = 0.0f, yHinge = 0.0f, offsetS = 0.0f;
        computeStripHingeGeometry(screenPose, dQuad, zFront, tanTop, tanBot, spanRad,
                                  isAbove, &tiltRad, &quadH, &yHinge, &offsetS);
        if (quadW <= 1e-4f || quadH <= 1e-4f) {
            return 0;
        }
        Vec3 quadLocal = {
            0.0f,
            yHinge + offsetS * cosf(tiltRad),
            zFront + offsetS * sinf(tiltRad)
        };
        XrQuaternionf tiltQ = axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, tiltRad);
        out->useCylinder = 0;
        out->quadPose = localOffset(screenPose, quadLocal);
        out->quadPose.orientation = quatNorm(quatMul(screenPose.orientation, tiltQ));
        out->quadWidth = quadW;
        out->quadHeight = quadH;
        out->aspectRatio = quadW / quadH;
        return 1;
    }

    float quadH = dQuad * (tanTop - tanBot);
    float quadY = 0.5f * dQuad * (tanTop + tanBot);
    if (quadW <= 1e-4f || quadH <= 1e-4f) {
        return 0;
    }
    Vec3 quadLocal = { 0.0f, quadY, zFront };
    out->useCylinder = 0;
    out->quadPose = localOffset(screenPose, quadLocal);
    out->quadWidth = quadW;
    out->quadHeight = quadH;
    out->aspectRatio = quadW / quadH;
    return 1;
}

int overlayComputeDanmakuZoneSurface(XrPosef screenPose, float screenWidth, float screenHeight,
                                     float screenRadius, int screenCurved, int cylinderSupported,
                                     int roomOn, float screenDistM, float screenCenterElevDeg,
                                     float midDistM, const OverlayDanmakuZoneLayout* layout,
                                     OverlaySurfaceGeom* out) {
    return computeDanmakuZoneSurfaceInternal(screenPose, screenWidth, screenHeight,
                                            screenRadius, screenCurved, cylinderSupported,
                                            roomOn, screenDistM, screenCenterElevDeg,
                                            midDistM, layout, 1, out);
}

int overlayComputeDanmakuFallbackSurfaceAtHeadYaw(Vec3 surroundAnchorPos, XrPosef screenPose,
                                                  float screenWidth, float screenHeight,
                                                  float screenRadius, int screenCurved,
                                                  int cylinderSupported, int roomOn,
                                                  float screenDistM, float screenCenterElevDeg,
                                                  float midDistM,
                                                  const OverlayDanmakuZoneLayout* layout,
                                                  float headYawRad, OverlaySurfaceGeom* out) {
    if (out == NULL || layout == NULL || layout->widthDeg <= 1.0f || layout->heightDeg <= 0.1f) {
        return 0;
    }
    if (layout->effectivePos == DANMAKU_POS_SURROUND) {
        if (cylinderSupported) {
            // Fall back to the pitched great-circle OpenXR cylinder layer centred on anchorPos
            return overlayComputeSurroundSurfaceAtHeadYaw(surroundAnchorPos, screenPose,
                                                          screenDistM, 1, layout, headYawRad, out);
        }
        OverlaySurroundBandFrame bf;
        if (!overlayComputeSurroundBandFrame(surroundAnchorPos, screenPose, layout,
                                             headYawRad, &bf)) {
            return 0;
        }
        memset(out, 0, sizeof(*out));
        float r = surroundEffectiveRadiusM(layout, screenDistM);
        float bandH = 2.0f * r * tanf(degToRad(bf.halfSpanDeg));
        if (bandH <= 1e-4f) {
            return 0;
        }
        // Without cylinder support, fall back to a flat quad at the texture centre facing anchorPos
        float clampedW = clampf(bf.bandWidthDeg, 10.0f, OVERLAY_ZONE_NO_CYL_MAX_WIDTH_DEG);
        float quadW = 2.0f * r * tanf(degToRad(clampedW * 0.5f));
        if (quadW <= 1e-4f) {
            return 0;
        }
        XrQuaternionf texOri = surroundTextureOrientation(&bf);
        Vec3 centerOff = quatRotate(texOri, (Vec3){ 0.0f, 0.0f, -r });
        out->useCylinder = 0;
        out->useConicalProjection = 0;
        out->quadPose.orientation = texOri;
        out->quadPose.position.x = surroundAnchorPos.x + centerOff.x;
        out->quadPose.position.y = surroundAnchorPos.y + centerOff.y;
        out->quadPose.position.z = surroundAnchorPos.z + centerOff.z;
        out->quadWidth = quadW;
        out->quadHeight = bandH;
        out->aspectRatio = quadW / bandH;
        return 1;
    }
    // Non-surround strips fall back to coplanar cylinder/quad (no conical projection required)
    return computeDanmakuZoneSurfaceInternal(screenPose, screenWidth, screenHeight,
                                            screenRadius, screenCurved, cylinderSupported,
                                            roomOn, screenDistM, screenCenterElevDeg,
                                            midDistM, layout, 0, out);
}

int overlayComputeDanmakuFallbackSurface(Vec3 surroundAnchorPos, XrPosef screenPose,
                                         float screenWidth, float screenHeight,
                                         float screenRadius, int screenCurved,
                                         int cylinderSupported, int roomOn,
                                         float screenDistM, float screenCenterElevDeg,
                                         float midDistM, const OverlayDanmakuZoneLayout* layout,
                                         OverlaySurfaceGeom* out) {
    return overlayComputeDanmakuFallbackSurfaceAtHeadYaw(
            surroundAnchorPos, screenPose, screenWidth, screenHeight, screenRadius, screenCurved,
            cylinderSupported, roomOn, screenDistM, screenCenterElevDeg, midDistM, layout,
            surroundEffectiveYawRad(surroundAnchorPos, screenPose, layout), out);
}

float overlayComputeBackingTargetAlpha(int backingMode, int inRoomOrVoid, float dimmerAlpha) {
    if (backingMode == DANMAKU_BACKING_OFF) {
        return 0.0f;
    }
    if (backingMode == DANMAKU_BACKING_ON) {
        return OVERLAY_BACKING_MAX_ALPHA;
    }
    // AUTO: off in theater/void, else 0.40 * (1 - dimmerAlpha / 0.58)
    if (inRoomOrVoid) {
        return 0.0f;
    }
    float frac = 1.0f - clampf(dimmerAlpha / OVERLAY_DIMMER_REF_ALPHA, 0.0f, 1.0f);
    return OVERLAY_BACKING_MAX_ALPHA * frac;
}

float overlayStepBackingAlpha(float currentAlpha, float targetAlpha, float dtSec) {
    float cur = clampf(currentAlpha, 0.0f, OVERLAY_BACKING_MAX_ALPHA);
    float tgt = clampf(targetAlpha, 0.0f, OVERLAY_BACKING_MAX_ALPHA);
    if (dtSec <= 0.0f) {
        return cur;
    }
    float maxDelta = (OVERLAY_BACKING_MAX_ALPHA / OVERLAY_BACKING_EASE_S) * dtSec;
    float diff = tgt - cur;
    if (fabsf(diff) <= maxDelta) {
        return tgt;
    }
    return cur + (diff > 0.0f ? maxDelta : -maxDelta);
}

static float computeControlBarYieldInternal(int danmakuBelowActive, float zoneBotElevDeg,
                                            int subtitleBelowActive, float subtitleBotElevDeg,
                                            float minBotFloorDeg,
                                            float screenFovDeg, float screenVFovDeg) {
    if ((!danmakuBelowActive && !subtitleBelowActive) || screenVFovDeg <= 1.0f) {
        return 0.0f;
    }
    float S = clampf(screenFovDeg, SCREEN_DIST_FOV_MIN_DEG, SCREEN_DIST_FOV_MAX_DEG);
    float V = clampf(screenVFovDeg, 1.0f, 170.0f);
    // S6: Convert in tangent space matching addTransportLayer / screenCurvedStripYielded
    // (screenHeight = 2*D*tan(V/2), screenWidth = 2*D*tan(S/2), y_bar = (normalTopFrac - yieldV)*H)
    // so the actual angular gap between lowest below-screen overlay and bar top stays exact across all FOVs.
    float tanHalfV = tanf(degToRad(V * 0.5f));
    float twoTanHalfV = 2.0f * tanHalfV;
    if (twoTanHalfV <= 1e-5f) {
        return 0.0f;
    }
    float aspectWOverH = tanf(degToRad(S * 0.5f)) / tanHalfV;
    float marginFracH = TRANSPORT_MARGIN_FRAC * aspectWOverH;
    float barHFracH = (1.0f - 2.0f * TRANSPORT_MARGIN_FRAC)
            * ((float)TRANSPORT_HEIGHT / (float)TRANSPORT_WIDTH) * aspectWOverH;
    float normalTopFrac = -0.5f + marginFracH + barHFracH;

    // Pick lowest (most negative) bottom edge among active below-screen subtitles & BELOW danmaku.
    float lowestBotElev = 0.0f;
    float gapDeg = OVERLAY_BAR_YIELD_GAP_DEG;
    if (danmakuBelowActive && subtitleBelowActive) {
        lowestBotElev = zoneBotElevDeg < subtitleBotElevDeg ? zoneBotElevDeg : subtitleBotElevDeg;
    }
    else if (danmakuBelowActive) {
        lowestBotElev = zoneBotElevDeg;
    }
    else {
        lowestBotElev = subtitleBotElevDeg;
        gapDeg = 0.8f;
    }

    float desiredTopElev = clampf(lowestBotElev - gapDeg, -85.0f, 85.0f);
    float desiredTopFrac = tanf(degToRad(desiredTopElev)) / twoTanHalfV;
    float minBotFrac = tanf(degToRad(minBotFloorDeg)) / twoTanHalfV;
    float minTopFrac = minBotFrac + barHFracH;
    if (desiredTopFrac < minTopFrac) {
        desiredTopFrac = minTopFrac;
    }
    float yieldV = normalTopFrac - desiredTopFrac;
    if (yieldV <= 0.0f) {
        return 0.0f;
    }
    return screenClampTransportYieldVFrac(yieldV);
}

float overlayComputeControlBarYieldVFrac(int danmakuActive, int effectivePos,
                                         float zoneBotElevDeg, float screenFovDeg,
                                         float screenVFovDeg, float screenCenterElevDeg) {
    (void)screenCenterElevDeg;
    int dmBelow = (danmakuActive && effectivePos == DANMAKU_POS_BELOW) ? 1 : 0;
    return computeControlBarYieldInternal(dmBelow, zoneBotElevDeg,
                                          0, 0.0f,
                                          OVERLAY_BAR_YIELD_MIN_BOT_DEG,
                                          screenFovDeg, screenVFovDeg);
}

float overlayComputeControlBarYieldVFracWithSubtitle(int danmakuActive, int effectivePos,
                                                     float zoneBotElevDeg,
                                                     int subtitleBelowActive,
                                                     float subtitleBotElevDeg,
                                                     float screenFovDeg,
                                                     float screenVFovDeg,
                                                     float screenCenterElevDeg) {
    (void)screenCenterElevDeg;
    int dmBelow = (danmakuActive && effectivePos == DANMAKU_POS_BELOW) ? 1 : 0;
    float floorDeg = subtitleBelowActive
            ? OVERLAY_BAR_YIELD_WITH_SUB_MIN_BOT_DEG
            : OVERLAY_BAR_YIELD_MIN_BOT_DEG;
    return computeControlBarYieldInternal(dmBelow, zoneBotElevDeg,
                                          subtitleBelowActive ? 1 : 0, subtitleBotElevDeg,
                                          floorDeg,
                                          screenFovDeg, screenVFovDeg);
}

float overlayComputeControlBarBottomRelDeg(int danmakuActive, int effectivePos,
                                           float zoneBotElevDeg,
                                           int subtitleBelowActive,
                                           float subtitleBotElevDeg,
                                           float screenFovDeg,
                                           float screenVFovDeg,
                                           float barScale) {
    (void)barScale;
    float S = clampf(screenFovDeg, SCREEN_DIST_FOV_MIN_DEG, SCREEN_DIST_FOV_MAX_DEG);
    float V = clampf(screenVFovDeg > 1.0f ? screenVFovDeg : 28.125f, 1.0f, 170.0f);
    float tanHalfV = tanf(degToRad(V * 0.5f));
    float twoTanHalfV = 2.0f * tanHalfV;
    if (twoTanHalfV <= 1e-5f) {
        return -V * 0.5f;
    }
    float aspectWOverH = tanf(degToRad(S * 0.5f)) / tanHalfV;
    float marginFracH = TRANSPORT_MARGIN_FRAC * aspectWOverH;
    float yieldV = overlayComputeControlBarYieldVFracWithSubtitle(
            danmakuActive, effectivePos, zoneBotElevDeg,
            subtitleBelowActive, subtitleBotElevDeg,
            S, V, 0.0f);
    float barBotFrac = -0.5f + marginFracH - yieldV;
    return atanf(barBotFrac * twoTanHalfV) * (180.0f / (float)M_PI);
}

float overlayComputeToastDropDeg(int danmakuActive, int effectivePos,
                                 float zoneBotElevDeg, float defaultDropDeg) {
    float defDrop = defaultDropDeg > 0.0f ? defaultDropDeg : SCREEN_READOUT_DROP_DEG;
    if (!danmakuActive || effectivePos != DANMAKU_POS_BELOW) {
        return defDrop;
    }
    // §6.13: toast/readout center drops to zoneBot - 2.7 deg, floor at -26 deg (max 26 deg drop)
    float targetElev = zoneBotElevDeg - OVERLAY_TOAST_YIELD_GAP_DEG;
    if (targetElev < OVERLAY_TOAST_YIELD_MIN_CENTER_DEG) {
        targetElev = OVERLAY_TOAST_YIELD_MIN_CENTER_DEG;
    }
    float drop = -targetElev;
    return drop > defDrop ? drop : defDrop;
}

static float computeToastElevInternal(int danmakuActive, int effectivePos,
                                      float dmTopElevDeg, float dmBotElevDeg,
                                      int subtitleBelowActive, float subtitleSlotBotElevDeg,
                                      int subtitleAboveActive, float subtitleAboveTopElevDeg,
                                      float screenVFovDeg,
                                      float defaultDropDeg, float toastHalfHeightDeg,
                                      int preferredSide, float* outBelowCand, float* outAboveCand,
                                      int* outAboveFits) {
    float defDrop = defaultDropDeg > 0.0f ? defaultDropDeg : SCREEN_READOUT_DROP_DEG;
    float halfH = toastHalfHeightDeg > 0.1f ? toastHalfHeightDeg : (SCREEN_READOUT_FOV_H_DEG * 0.5f);
    int dmBelow = (danmakuActive && effectivePos == DANMAKU_POS_BELOW) ? 1 : 0;
    int subBelow = subtitleBelowActive ? 1 : 0;
    float edgeOffset = halfH + OVERLAY_TOAST_CLEARANCE_GAP_DEG;

    // Always compute the above-screen candidate so U5 callers holding the ABOVE side stay valid
    // even if below-screen overlays briefly turn off mid-display.
    float picTop = screenVFovDeg > 2.0f ? (screenVFovDeg * 0.5f) : 14.5f;
    float overTopElev = picTop;
    if (danmakuActive && effectivePos == DANMAKU_POS_ABOVE && dmTopElevDeg > overTopElev) {
        overTopElev = dmTopElevDeg;
    }
    if (subtitleAboveActive && subtitleAboveTopElevDeg > overTopElev) {
        overTopElev = subtitleAboveTopElevDeg;
    }
    float aboveCand = overTopElev + edgeOffset;
    int aboveFits = (aboveCand + halfH <= OVERLAY_ABOVE_MAX_TOP_DEG + 1e-3f) ? 1 : 0;

    if (!dmBelow && !subBelow) {
        if (outBelowCand != NULL) *outBelowCand = -defDrop;
        if (outAboveCand != NULL) *outAboveCand = aboveCand;
        if (outAboveFits != NULL) *outAboveFits = aboveFits;
        return -defDrop;
    }

    float stackBotElev;
    if (dmBelow && subBelow) {
        stackBotElev = dmBotElevDeg < subtitleSlotBotElevDeg ? dmBotElevDeg : subtitleSlotBotElevDeg;
    }
    else if (dmBelow) {
        stackBotElev = dmBotElevDeg;
    }
    else {
        stackBotElev = subtitleSlotBotElevDeg;
    }
    float belowCand = stackBotElev - edgeOffset;
    if (belowCand > -defDrop) {
        belowCand = -defDrop;
    }
    float minBelowCenter = OVERLAY_BELOW_MIN_BOT_DEG + halfH;
    if (belowCand < minBelowCenter) {
        belowCand = minBelowCenter;
    }
    if (outBelowCand != NULL) *outBelowCand = belowCand;
    if (outAboveCand != NULL) *outAboveCand = aboveCand;
    if (outAboveFits != NULL) *outAboveFits = aboveFits;

    if (!aboveFits) {
        return belowCand;
    }
    float belowDist = fabsf(belowCand);
    float aboveDist = fabsf(aboveCand);
    if (preferredSide < 0) {
        return (aboveDist + OVERLAY_TOAST_SIDE_HYST_DEG < belowDist) ? aboveCand : belowCand;
    }
    if (preferredSide > 0) {
        return (belowDist + OVERLAY_TOAST_SIDE_HYST_DEG < aboveDist) ? belowCand : aboveCand;
    }
    return (aboveDist < belowDist) ? aboveCand : belowCand;
}

float overlayComputeToastElevDeg(int danmakuActive, int effectivePos,
                                 float dmTopElevDeg, float dmBotElevDeg,
                                 int subtitleBelowActive, float subtitleSlotBotElevDeg,
                                 int subtitleAboveActive, float subtitleAboveTopElevDeg,
                                 float screenVFovDeg,
                                 float defaultDropDeg, float toastHalfHeightDeg) {
    return computeToastElevInternal(danmakuActive, effectivePos, dmTopElevDeg, dmBotElevDeg,
                                    subtitleBelowActive, subtitleSlotBotElevDeg,
                                    subtitleAboveActive, subtitleAboveTopElevDeg,
                                    screenVFovDeg, defaultDropDeg, toastHalfHeightDeg,
                                    0, NULL, NULL, NULL);
}

void overlayToastPlacementInit(OverlayToastPlacementState* st) {
    if (st == NULL) {
        return;
    }
    memset(st, 0, sizeof(*st));
}

float overlayStepReadoutElevDeg(OverlayToastPlacementState* st, int readoutActive,
                                int danmakuActive, int effectivePos,
                                float dmTopElevDeg, float dmBotElevDeg,
                                int subtitleBelowActive, float subtitleSlotBotElevDeg,
                                int subtitleAboveActive, float subtitleAboveTopElevDeg,
                                float screenVFovDeg,
                                float defaultDropDeg, float toastHalfHeightDeg) {
    if (st == NULL) {
        return overlayComputeToastElevDeg(danmakuActive, effectivePos, dmTopElevDeg, dmBotElevDeg,
                                          subtitleBelowActive, subtitleSlotBotElevDeg,
                                          subtitleAboveActive, subtitleAboveTopElevDeg,
                                          screenVFovDeg, defaultDropDeg, toastHalfHeightDeg);
    }
    if (!readoutActive) {
        st->readoutLatched = 0;
        return 0.0f;
    }
    // U5: Keep the readout strictly where it was placed at the start of this adjust gesture.
    if (!st->readoutLatched) {
        st->readoutElevDeg = computeToastElevInternal(
                danmakuActive, effectivePos, dmTopElevDeg, dmBotElevDeg,
                subtitleBelowActive, subtitleSlotBotElevDeg,
                subtitleAboveActive, subtitleAboveTopElevDeg,
                screenVFovDeg, defaultDropDeg, toastHalfHeightDeg,
                st->lastToastSide, NULL, NULL, NULL);
        st->readoutLatched = 1;
        st->lastToastSide = st->readoutElevDeg >= 0.0f ? 1 : -1;
    }
    return st->readoutElevDeg;
}

float overlayStepNoticeToastElevDeg(OverlayToastPlacementState* st,
                                    int toastVisible, int fadingOut,
                                    int noticeKind, int noticeArg,
                                    int danmakuActive, int effectivePos,
                                    float dmTopElevDeg, float dmBotElevDeg,
                                    int subtitleBelowActive, float subtitleSlotBotElevDeg,
                                    int subtitleAboveActive, float subtitleAboveTopElevDeg,
                                    float screenVFovDeg,
                                    float defaultDropDeg, float toastHalfHeightDeg) {
    float belowCand = 0.0f, aboveCand = 0.0f;
    int aboveFits = 0;
    int prefSide = (st != NULL) ? st->lastToastSide : 0;
    float freshElev = computeToastElevInternal(
            danmakuActive, effectivePos, dmTopElevDeg, dmBotElevDeg,
            subtitleBelowActive, subtitleSlotBotElevDeg,
            subtitleAboveActive, subtitleAboveTopElevDeg,
            screenVFovDeg, defaultDropDeg, toastHalfHeightDeg,
            prefSide, &belowCand, &aboveCand, &aboveFits);
    if (st == NULL) {
        return freshElev;
    }
    int curStackMask = (subtitleBelowActive ? 1 : 0)
            | ((danmakuActive && effectivePos == DANMAKU_POS_BELOW) ? 2 : 0);
    int freshSide = freshElev >= 0.0f ? 1 : -1;

    if (!toastVisible) {
        st->noticeActive = 0;
        st->flippedThisToggle = 0;
        st->lastStackMask = curStackMask;
        return freshElev;
    }

    if (!st->noticeActive || st->noticeKind != noticeKind || st->noticeArg != noticeArg) {
        int flippedOnStart = (st->lastToastSide != 0 && freshSide != st->lastToastSide) ? 1 : 0;
        st->noticeActive = 1;
        st->noticeKind = noticeKind;
        st->noticeArg = noticeArg;
        st->noticeElevDeg = freshElev;
        st->noticeSide = freshSide;
        st->lastToastSide = freshSide;
        st->lastStackMask = curStackMask;
        st->flippedThisToggle = flippedOnStart;
        return st->noticeElevDeg;
    }

    // Same notice still showing: never jump while fading out.
    if (fadingOut) {
        return st->noticeElevDeg;
    }

    // U5: Allow at most one side flip when a subtitle track or BELOW strip toggles mid-display;
    // keep elevation clear on the current side otherwise so toggles never bounce a toast back and forth.
    if (curStackMask != st->lastStackMask) {
        st->lastStackMask = curStackMask;
        if (freshSide != st->noticeSide) {
            if (!st->flippedThisToggle) {
                st->noticeSide = freshSide;
                st->noticeElevDeg = freshElev;
                st->lastToastSide = freshSide;
                st->flippedThisToggle = 1;
            }
            else {
                // Already flipped once for this toggle: stay on current side (keep clear on same side).
                st->noticeElevDeg = (st->noticeSide > 0 && aboveFits) ? aboveCand : belowCand;
            }
        }
        else {
            st->noticeElevDeg = freshElev;
        }
    }
    else {
        // No toggle: hold the current side unconditionally, updating height only if needed to stay clear.
        st->noticeElevDeg = (st->noticeSide > 0 && aboveFits) ? aboveCand : belowCand;
    }
    return st->noticeElevDeg;
}

static int projectDirOntoScreenRelDeg(Vec3 anchorPos, XrPosef screenPose,
                                      float screenWidth, float screenRadius, int screenCurved,
                                      float screenDistM, Vec3 worldDir,
                                      float* outRelDeg, float* outWorldElevDeg) {
    XrQuaternionf invScreenQ = quatConj(screenPose.orientation);
    Vec3 scrPos = { screenPose.position.x, screenPose.position.y, screenPose.position.z };
    Vec3 oLoc = quatRotate(invScreenQ, vecSub(anchorPos, scrPos));
    Vec3 dLoc = quatRotate(invScreenQ, worldDir);
    float dRef = screenDistM > 0.25f ? screenDistM : SCREEN_DIST_DEFAULT_M;

    float hy = 0.0f;
    if (screenCurved && screenRadius > 1e-4f) {
        float R = screenRadius;
        float halfAngle = 0.5f * cylinderAngle(screenWidth, R);
        float oz = oLoc.z - R;
        float a = dLoc.x * dLoc.x + dLoc.z * dLoc.z;
        if (a < 1e-6f) {
            return 0;
        }
        float b = 2.0f * (oLoc.x * dLoc.x + oz * dLoc.z);
        float c = oLoc.x * oLoc.x + oz * oz - R * R;
        float disc = b * b - 4.0f * a * c;
        if (disc < 0.0f) {
            return 0;
        }
        float sd = sqrtf(disc);
        float t1 = (-b - sd) / (2.0f * a);
        float t2 = (-b + sd) / (2.0f * a);
        float t = -1.0f;
        if (c < 0.0f) {
            if (t2 > 0.05f && (R - (oLoc.z + t2 * dLoc.z)) > 0.0f) {
                t = t2;
            }
        }
        else {
            float cands[2] = { t1, t2 };
            for (int i = 0; i < 2; i++) {
                if (cands[i] > 0.05f && (R - (oLoc.z + cands[i] * dLoc.z)) > 0.0f) {
                    t = cands[i];
                    break;
                }
            }
        }
        if (t <= 0.05f) {
            return 0;
        }
        float hx = oLoc.x + t * dLoc.x;
        float hz = oLoc.z + t * dLoc.z;
        float beta = atan2f(hx, R - hz);
        if (fabsf(beta) > halfAngle + 1e-3f) {
            return 0;
        }
        hy = oLoc.y + t * dLoc.y;
    }
    else {
        if (dLoc.z >= -1e-3f) {
            return 0;
        }
        float t = -oLoc.z / dLoc.z;
        if (t <= 0.05f) {
            return 0;
        }
        float hx = oLoc.x + t * dLoc.x;
        if (fabsf(hx) > screenWidth * 0.5f + 1e-3f) {
            return 0;
        }
        hy = oLoc.y + t * dLoc.y;
    }

    float horizW = sqrtf(worldDir.x * worldDir.x + worldDir.z * worldDir.z);
    if (outRelDeg != NULL) {
        *outRelDeg = clampf(radToDeg(atan2f(hy, dRef)), -85.0f, 85.0f);
    }
    if (outWorldElevDeg != NULL) {
        *outWorldElevDeg = radToDeg(atan2f(worldDir.y, horizW));
    }
    return 1;
}

static void accumAvoidSample(float rel, float wElev, int* ioAny,
                             float* ioRelTop, float* ioRelBot,
                             float* ioWorldTop, float* ioWorldBot) {
    if (!(*ioAny) || rel > *ioRelTop) *ioRelTop = rel;
    if (!(*ioAny) || rel < *ioRelBot) *ioRelBot = rel;
    if (!(*ioAny) || wElev > *ioWorldTop) *ioWorldTop = wElev;
    if (!(*ioAny) || wElev < *ioWorldBot) *ioWorldBot = wElev;
    *ioAny = 1;
}

#define AVOID_COLUMNS 17

// What one band footprint is taken against, and the union of footprints so far
typedef struct {
    Vec3 anchorPos;
    XrPosef screenPose;
    const OverlayDanmakuZoneLayout* layout;
    float effScreenW;
    float effRadius;
    int effCurved;
    float screenRadius;
    float dRef;
    float bandCenterElev;
    float edgePhis[2];
    int any;
    float relTop;
    float relBot;
    float worldTop;
    float worldBot;
    // With viewCut, only what a head looking along the band's yaw has in its field counts
    int viewCut;
    float viewHalfRad;
    float viewYawRad;
    // The yaw (left-positive, from the anchor) of each screen column u = i / 16
    int colOk[AVOID_COLUMNS];
    float colYawRad[AVOID_COLUMNS];
} AvoidFootprint;

static float wrapAngleRad(float a) {
    while (a > (float)M_PI) a -= 2.0f * (float)M_PI;
    while (a <= -(float)M_PI) a += 2.0f * (float)M_PI;
    return a;
}

// The columns' yaws at localY on the screen (its own up), where the band crosses a tilted one
static void avoidFootprintColumns(AvoidFootprint* fp, float localY) {
    float halfCurvAngle = fp->effCurved ? (0.5f * cylinderAngle(fp->effScreenW, fp->screenRadius)) : 0.0f;
    for (int i = 0; i < AVOID_COLUMNS; i++) {
        float u = (float)i / (float)(AVOID_COLUMNS - 1);
        Vec3 colLocal = { 0.0f, localY, 0.0f };
        if (fp->effCurved) {
            float beta = (u - 0.5f) * 2.0f * halfCurvAngle;
            colLocal.x = fp->screenRadius * sinf(beta);
            colLocal.z = fp->screenRadius * (1.0f - cosf(beta));
        }
        else {
            colLocal.x = (u - 0.5f) * fp->effScreenW;
        }
        Vec3 colOff = quatRotate(fp->screenPose.orientation, colLocal);
        Vec3 toCol = {
            fp->screenPose.position.x + colOff.x - fp->anchorPos.x,
            fp->screenPose.position.y + colOff.y - fp->anchorPos.y,
            fp->screenPose.position.z + colOff.z - fp->anchorPos.z
        };
        float colHoriz = sqrtf(toCol.x * toCol.x + toCol.z * toCol.z);
        fp->colOk[i] = colHoriz > 1e-4f ? 1 : 0;
        fp->colYawRad[i] = fp->colOk[i] ? atan2f(-toCol.x, -toCol.z) : 0.0f;
    }
}

static int avoidInView(const AvoidFootprint* fp, float yawRad) {
    return !fp->viewCut || fabsf(wrapAngleRad(yawRad - fp->viewYawRad)) <= fp->viewHalfRad + 1e-4f;
}

// A band edge point on the screen and (with viewCut) in the field
static int avoidEvalEdge(const AvoidFootprint* fp, XrQuaternionf texOri, float thRad, float phRad,
                         float* outRel, float* outWElev) {
    float cPh = cosf(phRad);
    Vec3 uB = { cPh * sinf(thRad), sinf(phRad), -cPh * cosf(thRad) };
    Vec3 wDir = vecNorm(quatRotate(texOri, uB));
    if (fp->viewCut && !avoidInView(fp, atan2f(-wDir.x, -wDir.z))) {
        return 0;
    }
    return projectDirOntoScreenRelDeg(fp->anchorPos, fp->screenPose, fp->effScreenW, fp->effRadius,
                                      fp->effCurved, fp->dRef, wDir, outRel, outWElev);
}

// Adds the footprint of the band levelled at headYawRad. fullPass: both edges sampled across the
// texture with every crossing of the screen's sides (and the field's edge) pinned, then the
// screen columns; else the columns alone, or with onlyCol >= 0 that one column.
static void accumBandFootprintAtYaw(AvoidFootprint* fp, float headYawRad, int fullPass, int onlyCol) {
    OverlaySurroundBandFrame bf;
    if (!overlayComputeSurroundBandFrame(fp->anchorPos, fp->screenPose, fp->layout, headYawRad, &bf)) {
        return;
    }
    fp->viewYawRad = headYawRad;
    float bandYawDeg = wrapAngleDeg180(radToDeg(headYawRad));
    float texHalfSpan = clampf(0.5f * bf.bandWidthDeg, 1.0f, 179.0f);

    // Project the true great-circle band top & bottom edges directly onto the 3D screen
    // surface (flat plane or coaxial cylinder in screenPose's frame):
    // 1. Sample 65 uniform band angles across the texture; wherever consecutive samples
    //    cross between inside and outside the screen, bisect 16 iterations (~0.00004 deg of
    //    band angle) to pin the exact crossing against slanted pitched/rolled screen sides.
    // 2. Also sample 17 screen-column azimuths for exact vertical unrolled screen edge hits.
    // Together these match dense 3D plane/cylinder truth within < 0.05 deg across flat,
    // curved, pitched, and rolled screens.
    if (fullPass) {
        XrQuaternionf texOri = surroundTextureOrientation(&bf);
        for (int pi = 0; pi < 2; pi++) {
            float ph = degToRad(fp->edgePhis[pi]);
            float prevTh = 0.0f;
            int prevInside = 0;
            for (int i = 0; i <= 64; i++) {
                float th = degToRad(-texHalfSpan + (2.0f * texHalfSpan * (float)i) / 64.0f);
                float rel = 0.0f, wElev = 0.0f;
                int curInside = avoidEvalEdge(fp, texOri, th, ph, &rel, &wElev);
                if (curInside) {
                    accumAvoidSample(rel, wElev, &fp->any, &fp->relTop, &fp->relBot,
                                     &fp->worldTop, &fp->worldBot);
                }
                if (i > 0 && curInside != prevInside) {
                    float thIn = prevInside ? prevTh : th;
                    float thOut = prevInside ? th : prevTh;
                    float bestRel = 0.0f, bestW = 0.0f;
                    int haveBest = 0;
                    for (int bi = 0; bi < 16; bi++) {
                        float mid = 0.5f * (thIn + thOut);
                        float mRel = 0.0f, mW = 0.0f;
                        if (avoidEvalEdge(fp, texOri, mid, ph, &mRel, &mW)) {
                            thIn = mid;
                            bestRel = mRel;
                            bestW = mW;
                            haveBest = 1;
                        }
                        else {
                            thOut = mid;
                        }
                    }
                    if (haveBest) {
                        accumAvoidSample(bestRel, bestW, &fp->any, &fp->relTop, &fp->relBot,
                                         &fp->worldTop, &fp->worldBot);
                    }
                }
                prevTh = th;
                prevInside = curInside;
            }
        }
    }

    // 2. Samples aligned to the screen's own columns (u in [0..1])
    for (int i = 0; i < AVOID_COLUMNS; i++) {
        if ((onlyCol >= 0 && i != onlyCol) || !fp->colOk[i] || !avoidInView(fp, fp->colYawRad[i])) {
            continue;
        }
        float colYawDeg = radToDeg(fp->colYawRad[i]);
        float azRel = wrapAngleDeg180(colYawDeg - bandYawDeg);
        for (int pi = 0; pi < 2; pi++) {
            float thDeg = 0.0f;   // right-positive band angle from the head yaw
            float eWorld = overlaySurroundWorldElevAtAzimuth(fp->bandCenterElev, fp->edgePhis[pi],
                                                             azRel, &thDeg);
            if (fabsf(-thDeg - bf.bandCenterDeg) > texHalfSpan + 1e-3f) {
                continue;
            }
            float yRad = fp->colYawRad[i];
            float eRad = degToRad(eWorld);
            float cE = cosf(eRad);
            Vec3 wDir = { -cE * sinf(yRad), sinf(eRad), -cE * cosf(yRad) };
            float rel = 0.0f, wElev = 0.0f;
            if (projectDirOntoScreenRelDeg(fp->anchorPos, fp->screenPose, fp->effScreenW,
                                           fp->effRadius, fp->effCurved,
                                           fp->dRef, wDir, &rel, &wElev)) {
                accumAvoidSample(rel, wElev, &fp->any, &fp->relTop, &fp->relBot,
                                 &fp->worldTop, &fp->worldBot);
            }
        }
    }
}

float overlaySurroundAvoidYawHalfRangeDeg(float screenFovDeg) {
    float S = isfinite(screenFovDeg) && screenFovDeg > 1.0f ? screenFovDeg : 50.0f;
    return clampf(0.5f * S + OVERLAY_SURROUND_AVOID_FIELD_HALF_DEG, 0.0f,
                  OVERLAY_SURROUND_AVOID_YAW_RANGE_MAX_DEG);
}

static void computeDanmakuAvoidanceForScreenInternal(
        OverlayDanmakuAvoidanceCache* cache,
        int zoneActive,
        const OverlayDanmakuZoneLayout* layout,
        int subtitleBelowActive,
        float subtitleSlotBotElevDeg,
        Vec3 anchorPos,
        XrPosef screenPose,
        float screenWidth,
        float screenHeight,
        float screenRadius,
        int screenCurved,
        float screenDistM,
        float screenFovDeg,
        float screenVFovDeg,
        float screenCenterElevDeg,
        float screenPitchDeg,
        OverlayDanmakuAvoidance* out) {
    (void)screenHeight;
    (void)screenCenterElevDeg;
    (void)screenPitchDeg;
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->effectivePos = DANMAKU_POS_INSIDE;
    if (!zoneActive || layout == NULL) {
        return;
    }
    if (layout->effectivePos != DANMAKU_POS_SURROUND) {
        out->active = 1;
        out->effectivePos = layout->effectivePos;
        out->topElevDeg = layout->topElevDeg;
        out->botElevDeg = layout->botElevDeg;
        return;
    }
    if (!layout->surroundManual) {
        out->active = 1;
        out->effectivePos = DANMAKU_POS_SURROUND;
        out->topElevDeg = layout->topElevDeg;
        out->botElevDeg = layout->botElevDeg;
        return;
    }

    float S = clampf(screenFovDeg > 1.0f ? screenFovDeg : 50.0f,
                     SCREEN_DIST_FOV_MIN_DEG, SCREEN_DIST_FOV_MAX_DEG);
    float V = clampf(screenVFovDeg > 1.0f ? screenVFovDeg : 28.125f, 1.0f, 170.0f);
    float dRef = screenDistM > 0.25f ? screenDistM : SCREEN_DIST_DEFAULT_M;
    float effScreenW = screenWidth > 1e-4f ? screenWidth : screenFlatWidth(S, dRef);
    int effCurved = (screenCurved && screenRadius > 1e-4f) ? 1 : 0;

    OverlayDanmakuAvoidanceProjKey projKey;
    memset(&projKey, 0, sizeof(projKey));
    projKey.effectivePos = layout->effectivePos;
    projKey.surroundManual = layout->surroundManual;
    projKey.widthDeg = layout->widthDeg;
    projKey.topElevDeg = layout->topElevDeg;
    projKey.botElevDeg = layout->botElevDeg;
    projKey.surroundAzOffsetDeg = layout->surroundAzOffsetDeg;
    projKey.anchorPos = anchorPos;
    projKey.screenPose = screenPose;
    projKey.screenWidth = screenWidth;
    projKey.screenRadius = screenRadius;
    projKey.screenCurved = screenCurved;
    projKey.screenDistM = screenDistM;
    projKey.screenFovDeg = screenFovDeg;
    if (cache != NULL && cache->bandFollowsHead) {
        projKey.followsHead = 1;
    }

    int anyOverlap = 0;
    float relTop = -90.0f;
    float relBot = 90.0f;
    float footTopWorld = -90.0f;
    float footBotWorld = 90.0f;

    if (cache != NULL && cache->projValid
            && memcmp(&cache->projKey, &projKey, sizeof(projKey)) == 0) {
        anyOverlap = cache->projAnyOverlap;
        relTop = cache->projRelTop;
        relBot = cache->projRelBot;
        footTopWorld = cache->projFootTopWorld;
        footBotWorld = cache->projFootBotWorld;
    }
    else {
        float bandCenterElev = clampf(0.5f * (layout->topElevDeg + layout->botElevDeg), -80.0f, 80.0f);
        float bandHalfH = clampf(0.5f * (layout->topElevDeg - layout->botElevDeg), 0.05f, 45.0f);
        float effRadius = effCurved ? screenRadius : 0.0f;
        const float edgePhis[2] = { bandHalfH, -bandHalfH };
        float screenYawRad = surroundEffectiveYawRad(anchorPos, screenPose, NULL);
        AvoidFootprint fp = { anchorPos, screenPose, layout, effScreenW, effRadius, effCurved,
                              screenRadius, dRef, bandCenterElev, { edgePhis[0], edgePhis[1] },
                              0, -90.0f, 90.0f, -90.0f, 90.0f, 0, 0.0f, 0.0f };

        // The band is levelled at the viewer's head yaw, so its footprint on the screen depends on
        // where the viewer looks: looking off the screen centre raises the band's far side by
        // atan(tan e cos(alpha - psi)) - e (see the drag-band notes), 20.6 deg over a 70 deg flat
        // screen at a 45 deg turn with the band at -26. With the band following the head
        // (overlayDanmakuAvoidanceCacheSetBandFollowsHead) the footprint is the union, over every
        // head yaw from which any of the screen can be in view (overlaySurroundAvoidYawHalfRangeDeg
        // either side of it), of the part of the band that yaw has in its field
        // (OVERLAY_SURROUND_AVOID_FIELD_HALF_DEG either side; what the band does on a part of the screen out of
        // view cannot be seen over anything, and counted it would reach +21.5 deg on that screen,
        // past the picture's top). It is fixed for as long as the screen, band and subtitles stay
        // where they are, so nothing that avoids it moves when the head turns. A band edge below
        // the horizon rises (above it, falls) monotonically with |alpha - psi|, so at each column
        // the reach is at psi = alpha (lowest) and alpha +- the half field (highest, or the end
        // of the range): each column at those yaws, full passes (every crossing of a screen side
        // or the field's edge pinned) at the side columns' ones, the ends of the range and the
        // screen centre, and all columns on a OVERLAY_SURROUND_AVOID_YAW_GRID_DEG grid besides.
        // About 0.1 ms on a desktop core per recompute, which only a drag or a resize asks for.
        // Not following the head, the gaze on the screen centre, a single footprint.
        avoidFootprintColumns(&fp, 0.0f);
        if (!projKey.followsHead) {
            accumBandFootprintAtYaw(&fp, screenYawRad, 1, -1);
        }
        else {
            float half = degToRad(overlaySurroundAvoidYawHalfRangeDeg(S));
            float view = degToRad(OVERLAY_SURROUND_AVOID_FIELD_HALF_DEG);
            fp.viewCut = 1;
            fp.viewHalfRad = view;
            accumBandFootprintAtYaw(&fp, screenYawRad, 1, -1);
            // A tilted screen's columns lean in yaw: take them where the band crosses
            if (fp.any) {
                avoidFootprintColumns(&fp, dRef * tanf(degToRad(clampf(0.5f * (fp.relTop + fp.relBot),
                                                                       -80.0f, 80.0f))));
            }
            accumBandFootprintAtYaw(&fp, screenYawRad - half, 1, -1);
            accumBandFootprintAtYaw(&fp, screenYawRad + half, 1, -1);
            for (int i = 0; i < AVOID_COLUMNS; i++) {
                if (!fp.colOk[i]) {
                    continue;
                }
                int side = (i == 0 || i == AVOID_COLUMNS - 1) ? 1 : 0;
                for (int k = -1; k <= 1; k++) {
                    float y = fp.colYawRad[i] + (float)k * view;
                    if (fabsf(wrapAngleRad(y - screenYawRad)) <= half + 1e-4f) {
                        accumBandFootprintAtYaw(&fp, y, side, side ? -1 : i);
                    }
                }
            }
            float grid = degToRad(OVERLAY_SURROUND_AVOID_YAW_GRID_DEG);
            for (float y = screenYawRad - half + grid; y < screenYawRad + half - 1e-4f; y += grid) {
                accumBandFootprintAtYaw(&fp, y, 0, -1);
            }
            // A rolled screen's sides lean, so where the footprint's top (bottom) meets a side is
            // that far off its middle in yaw: the side columns again at those heights, where the
            // field's edge meets them (0.2 deg short at the top of a 70 deg screen rolled 8 deg
            // with the 70 deg field)
            if (fp.any) {
                float edgeY[2] = { dRef * tanf(degToRad(clampf(fp.relTop, -80.0f, 80.0f))),
                                   dRef * tanf(degToRad(clampf(fp.relBot, -80.0f, 80.0f))) };
                for (int yi = 0; yi < 2; yi++) {
                    avoidFootprintColumns(&fp, edgeY[yi]);
                    for (int si = 0; si < 2; si++) {
                        int i = si ? AVOID_COLUMNS - 1 : 0;
                        if (!fp.colOk[i]) {
                            continue;
                        }
                        for (int k = -1; k <= 1; k += 2) {
                            float y = fp.colYawRad[i] + (float)k * view;
                            if (fabsf(wrapAngleRad(y - screenYawRad)) <= half + 1e-4f) {
                                accumBandFootprintAtYaw(&fp, y, 1, -1);
                            }
                        }
                    }
                }
            }
            // A head off the anchor sees the band cross the screen off where it does from it
            if (fp.any) {
                float sh = OVERLAY_SURROUND_AVOID_HEAD_SHIFT_M;
                float rB = surroundEffectiveRadiusM(layout, dRef);
                float m = fabsf(radToDeg(atanf(sh / rB) - atanf(sh / dRef)));
                fp.relTop = fminf(fp.relTop + m, 85.0f);
                fp.relBot = fmaxf(fp.relBot - m, -85.0f);
                fp.worldTop = fminf(fp.worldTop + m, 90.0f);
                fp.worldBot = fmaxf(fp.worldBot - m, -90.0f);
            }
        }
        anyOverlap = fp.any;
        relTop = fp.relTop;
        relBot = fp.relBot;
        footTopWorld = fp.worldTop;
        footBotWorld = fp.worldBot;

        if (cache != NULL) {
            cache->projKey = projKey;
            cache->projAnyOverlap = anyOverlap;
            cache->projRelTop = relTop;
            cache->projRelBot = relBot;
            cache->projFootTopWorld = footTopWorld;
            cache->projFootBotWorld = footBotWorld;
            cache->projValid = 1;
            cache->projRecomputeCount++;
        }
    }

    if (!anyOverlap) {
        // Great-circle band lies completely outside the screen's horizontal span: no conflict.
        out->active = 0;
        out->effectivePos = DANMAKU_POS_SURROUND;
        return;
    }

    if (relTop < relBot) {
        float tmp = relTop;
        relTop = relBot;
        relBot = tmp;
    }
    float relCenter = 0.5f * (relTop + relBot);
    float picTop = V * 0.5f;
    float picBot = -V * 0.5f;

    // Always export manual band's screen-relative top & bottom so below-screen subtitles
    // can test overlap against their normal slot and avoid the band before control-bar yield.
    out->topElevDeg = relTop;
    out->botElevDeg = relBot;
    out->belowSubOccActive = 1;
    out->belowSubOccTopRelDeg = relTop;
    out->belowSubOccBotRelDeg = relBot;

    // Where the band crosses the picture (world elevation). Subtitles inside the picture do not
    // move for it: the comments crossing them give way (overlayDanmakuGiveWayStep).
    if (relTop > picBot + 1e-3f && relBot < picTop - 1e-3f) {
        out->inPicOccActive = 1;
        out->inPicOccTopWorldElevDeg = footTopWorld;
        out->inPicOccBotWorldElevDeg = footBotWorld;
    }

    // Above-picture zone feeds fallback-above subtitles (aboveDanmakuActive/Top) & toast avoidance.
    if (relTop > picTop - 0.5f && relCenter >= 0.0f) {
        out->active = 1;
        out->effectivePos = DANMAKU_POS_ABOVE;
        return;
    }

    // Below-picture zone: yield control bar & toasts only when the manual band encroaches
    // upward into the bar's clear zone (below-only bands far below the bar stay clear as-is).
    if (relBot < picBot + 0.5f && relCenter < 0.0f) {
        float barBotNoDm = overlayComputeControlBarBottomRelDeg(
                0, DANMAKU_POS_SURROUND, 0.0f,
                subtitleBelowActive ? 1 : 0, subtitleSlotBotElevDeg,
                S, V, 1.0f);
        if (relTop > barBotNoDm - OVERLAY_BAR_YIELD_GAP_DEG) {
            out->active = 1;
            out->effectivePos = DANMAKU_POS_BELOW;
            return;
        }
    }

    out->active = 1;
    out->effectivePos = DANMAKU_POS_SURROUND;
}

void overlayDanmakuAvoidanceCacheInit(OverlayDanmakuAvoidanceCache* cache) {
    if (cache != NULL) {
        memset(cache, 0, sizeof(*cache));
    }
}

void overlayDanmakuAvoidanceCacheSetBandFollowsHead(OverlayDanmakuAvoidanceCache* cache,
                                                    int follows) {
    if (cache != NULL) {
        cache->bandFollowsHead = follows ? 1 : 0;
    }
}

int overlayComputeDanmakuAvoidanceInputsForScreenCached(
        OverlayDanmakuAvoidanceCache* cache,
        int zoneActive,
        const OverlayDanmakuZoneLayout* layout,
        int subtitleBelowActive,
        float subtitleSlotBotElevDeg,
        Vec3 anchorPos,
        XrPosef screenPose,
        float screenWidth,
        float screenHeight,
        float screenRadius,
        int screenCurved,
        float screenDistM,
        float screenFovDeg,
        float screenVFovDeg,
        float screenCenterElevDeg,
        float screenPitchDeg,
        OverlayDanmakuAvoidance* out) {
    if (out == NULL) {
        return 0;
    }
    if (cache == NULL) {
        computeDanmakuAvoidanceForScreenInternal(
                NULL, zoneActive, layout, subtitleBelowActive, subtitleSlotBotElevDeg,
                anchorPos, screenPose, screenWidth, screenHeight, screenRadius, screenCurved,
                screenDistM, screenFovDeg, screenVFovDeg, screenCenterElevDeg, screenPitchDeg, out);
        return 0;
    }
    OverlayDanmakuAvoidanceFullKey key;
    memset(&key, 0, sizeof(key));
    key.zoneActive = zoneActive ? 1 : 0;
    key.hasLayout = layout != NULL ? 1 : 0;
    if (layout != NULL) {
        key.effectivePos = layout->effectivePos;
        key.surroundManual = layout->surroundManual ? 1 : 0;
        key.widthDeg = layout->widthDeg;
        key.topElevDeg = layout->topElevDeg;
        key.botElevDeg = layout->botElevDeg;
        key.surroundAzOffsetDeg = layout->surroundAzOffsetDeg;
    }
    key.subtitleBelowActive = subtitleBelowActive ? 1 : 0;
    key.subtitleSlotBotElevDeg = subtitleSlotBotElevDeg;
    key.anchorPos = anchorPos;
    key.screenPose = screenPose;
    key.screenWidth = screenWidth;
    key.screenHeight = screenHeight;
    key.screenRadius = screenRadius;
    key.screenCurved = screenCurved ? 1 : 0;
    key.screenDistM = screenDistM;
    key.screenFovDeg = screenFovDeg;
    key.screenVFovDeg = screenVFovDeg;
    key.screenCenterElevDeg = screenCenterElevDeg;
    key.screenPitchDeg = screenPitchDeg;
    key.followsHead = cache->bandFollowsHead ? 1 : 0;

    if (cache->valid && memcmp(&cache->fullKey, &key, sizeof(key)) == 0) {
        *out = cache->result;
        return 1;
    }

    computeDanmakuAvoidanceForScreenInternal(
            cache, zoneActive, layout, subtitleBelowActive, subtitleSlotBotElevDeg,
            anchorPos, screenPose, screenWidth, screenHeight, screenRadius, screenCurved,
            screenDistM, screenFovDeg, screenVFovDeg, screenCenterElevDeg, screenPitchDeg, out);
    cache->fullKey = key;
    cache->result = *out;
    cache->valid = 1;
    return 0;
}

void overlayComputeDanmakuAvoidanceInputsForScreen(int zoneActive,
                                                   const OverlayDanmakuZoneLayout* layout,
                                                   int subtitleBelowActive,
                                                   float subtitleSlotBotElevDeg,
                                                   Vec3 anchorPos,
                                                   XrPosef screenPose,
                                                   float screenWidth,
                                                   float screenHeight,
                                                   float screenRadius,
                                                   int screenCurved,
                                                   float screenDistM,
                                                   float screenFovDeg,
                                                   float screenVFovDeg,
                                                   float screenCenterElevDeg,
                                                   float screenPitchDeg,
                                                   OverlayDanmakuAvoidance* out) {
    computeDanmakuAvoidanceForScreenInternal(
            NULL, zoneActive, layout, subtitleBelowActive, subtitleSlotBotElevDeg,
            anchorPos, screenPose, screenWidth, screenHeight, screenRadius, screenCurved,
            screenDistM, screenFovDeg, screenVFovDeg, screenCenterElevDeg, screenPitchDeg, out);
}

void overlayComputeDanmakuAvoidanceInputs(int zoneActive,
                                          const OverlayDanmakuZoneLayout* layout,
                                          int subtitleBelowActive,
                                          float subtitleSlotBotElevDeg,
                                          float screenFovDeg,
                                          float screenVFovDeg,
                                          float screenCenterElevDeg,
                                          float screenPitchDeg,
                                          OverlayDanmakuAvoidance* out) {
    float S = clampf(screenFovDeg > 1.0f ? screenFovDeg : 50.0f,
                     SCREEN_DIST_FOV_MIN_DEG, SCREEN_DIST_FOV_MAX_DEG);
    float V = clampf(screenVFovDeg > 1.0f ? screenVFovDeg : 28.125f, 1.0f, 170.0f);
    float elevRad = degToRad(clampf(screenCenterElevDeg, -85.0f, 85.0f));
    float pitchRad = degToRad(clampf(screenPitchDeg, -85.0f, 85.0f));
    float d = SCREEN_DIST_DEFAULT_M;
    Vec3 anchor = { 0.0f, 0.0f, 0.0f };
    XrPosef sp;
    sp.orientation = axisAngleQuat((Vec3){ 1.0f, 0.0f, 0.0f }, -pitchRad);
    sp.position.x = 0.0f;
    sp.position.y = d * sinf(elevRad);
    sp.position.z = -d * cosf(elevRad);
    float sw = 2.0f * d * tanf(degToRad(S * 0.5f));
    float sh = 2.0f * d * tanf(degToRad(V * 0.5f));
    overlayComputeDanmakuAvoidanceInputsForScreen(
            zoneActive, layout, subtitleBelowActive, subtitleSlotBotElevDeg,
            anchor, sp, sw, sh, 0.0f, 0, d, S, V, screenCenterElevDeg, screenPitchDeg, out);
}

int overlayCountLocalLayers(const OverlayLayerFlags* f) {
    if (f == NULL) {
        return 0;
    }
    int total = 0;
    if (f->roomOrDimmer) total += 1;
    if (f->glow) total += 1;
    total += f->videoEyes > 1 ? 2 : (f->videoEyes > 0 ? 1 : 0);
    if (f->danmakuShadow) total += 1;
    total += f->danmakuEyes > 1 ? 2 : (f->danmakuEyes > 0 ? 1 : 0);
    if (f->subtitle) total += 1;
    if (f->transportBar) total += 1;
    if (f->popupCard) total += 1;
    if (f->palette) total += 1;
    if (f->palette && f->paletteDock) total += 1;
    // §6.5 & §6.7: toast/readout is mutually exclusive with transportBar
    if (f->toastOrReadout && !f->transportBar) total += 1;
    if (f->pointerRay) total += 2;
    if (f->controllerModel) total += 1;
    return total;
}

// ---- Pure-C G5a danmaku zone ray hit-test & direct drag state machine ----

void danmakuZoneDragInit(DanmakuZoneDragState* st) {
    if (st == NULL) return;
    memset(st, 0, sizeof(*st));
    st->dragHand = -1;
}

void danmakuZoneDragReset(DanmakuZoneDragState* st) {
    if (st == NULL) return;
    memset(st, 0, sizeof(*st));
    st->dragHand = -1;
}

int overlaySurfaceRayHit(XrPosef aimPose, const OverlaySurfaceGeom* surf,
                         float* outU, float* outV, float* outT, Vec3* outHitWorld) {
    if (surf == NULL) {
        return 0;
    }
    Vec3 rayO = { aimPose.position.x, aimPose.position.y, aimPose.position.z };
    Vec3 fwd = { 0.0f, 0.0f, -1.0f };
    Vec3 rayD = vecNorm(quatRotate(aimPose.orientation, fwd));

    float u = -1.0f, v = -1.0f;
    float tHit = -1.0f;

    if (surf->useConicalProjection) {
        OverlaySurroundSegment segs[OVERLAY_SURROUND_MAX_SEGMENTS];
        int nSeg = overlayBuildSurroundFlatSegments(surf, segs, OVERLAY_SURROUND_MAX_SEGMENTS);
        if (nSeg <= 0) {
            return 0;
        }
        float bestT = 1e9f;
        float bestU = -1.0f;
        float bestV = -1.0f;
        int found = 0;
        for (int i = 0; i < nSeg; i++) {
            const OverlaySurroundSegment* s = &segs[i];
            if (s->height <= 1e-4f) continue;
            float topW = s->topWidth > 1e-4f ? s->topWidth : s->width;
            float botW = s->botWidth > 1e-4f ? s->botWidth : s->width;
            if (topW <= 1e-4f && botW <= 1e-4f) continue;
            XrQuaternionf invQ = quatConj(s->pose.orientation);
            Vec3 pPos = { s->pose.position.x, s->pose.position.y, s->pose.position.z };
            Vec3 oLoc = quatRotate(invQ, vecSub(rayO, pPos));
            Vec3 dLoc = quatRotate(invQ, rayD);
            if (fabsf(dLoc.z) < 1e-5f) continue;
            float t = -oLoc.z / dLoc.z;
            if (t <= 0.05f || t > 30.0f || t >= bestT) continue;
            float hx = oLoc.x + t * dLoc.x;
            float hy = oLoc.y + t * dLoc.y;
            float sv = 0.5f - hy / s->height;
            if (sv < -1e-4f || sv > 1.0f + 1e-4f) continue;
            float svClamped = clampf(sv, 0.0f, 1.0f);
            float wAtV = topW + svClamped * (botW - topW);
            if (wAtV <= 1e-4f) continue;
            float uFrac = hx / wAtV + 0.5f;
            if (uFrac < -1e-4f || uFrac > 1.0f + 1e-4f) continue;
            float uClamped = clampf(uFrac, 0.0f, 1.0f);
            bestT = t;
            bestU = s->u0 + uClamped * (s->u1 - s->u0);
            bestV = svClamped;
            found = 1;
        }
        if (!found) {
            return 0;
        }
        u = bestU;
        v = bestV;
        tHit = bestT;
    }
    else if (!surf->useCylinder) {
        if (surf->quadWidth <= 1e-4f || surf->quadHeight <= 1e-4f) {
            return 0;
        }
        XrQuaternionf invQ = quatConj(surf->quadPose.orientation);
        Vec3 qPos = { surf->quadPose.position.x, surf->quadPose.position.y, surf->quadPose.position.z };
        Vec3 oLoc = quatRotate(invQ, vecSub(rayO, qPos));
        Vec3 dLoc = quatRotate(invQ, rayD);
        if (fabsf(dLoc.z) < 1e-5f) {
            return 0;
        }
        float t = -oLoc.z / dLoc.z;
        if (t <= 0.05f || t > 30.0f) {
            return 0;
        }
        float hx = oLoc.x + t * dLoc.x;
        float hy = oLoc.y + t * dLoc.y;
        u = hx / surf->quadWidth + 0.5f;
        v = 0.5f - hy / surf->quadHeight;
        tHit = t;
    }
    else {
        if (surf->radius <= 1e-4f || surf->centralAngle <= 1e-4f || surf->aspectRatio <= 1e-4f) {
            return 0;
        }
        float cylH = (surf->radius * surf->centralAngle) / surf->aspectRatio;
        if (cylH <= 1e-4f) {
            return 0;
        }
        XrQuaternionf invQ = quatConj(surf->axisPose.orientation);
        Vec3 aPos = { surf->axisPose.position.x, surf->axisPose.position.y, surf->axisPose.position.z };
        Vec3 oLoc = quatRotate(invQ, vecSub(rayO, aPos));
        Vec3 dLoc = quatRotate(invQ, rayD);

        float a = dLoc.x * dLoc.x + dLoc.z * dLoc.z;
        if (a < 1e-6f) {
            return 0;
        }
        float b = 2.0f * (oLoc.x * dLoc.x + oLoc.z * dLoc.z);
        float c = oLoc.x * oLoc.x + oLoc.z * oLoc.z - surf->radius * surf->radius;
        float disc = b * b - 4.0f * a * c;
        if (disc < 0.0f) {
            return 0;
        }
        float sqrtD = sqrtf(disc);
        float t1 = (-b - sqrtD) / (2.0f * a);
        float t2 = (-b + sqrtD) / (2.0f * a);
        // Select cylinder root by ray origin:
        // - Inside cylinder (c < 0): far root t2 is the unique forward concave-wall intersection.
        // - Outside cylinder (c >= 0): try near root t1 first (hits front z < 0 arc from outside),
        //   falling back to far root t2 when t1 lands on the unused back half (z >= 0).
        float t = -1.0f;
        if (c < 0.0f) {
            if (t2 > 0.05f && t2 <= 30.0f && (oLoc.z + t2 * dLoc.z) < 0.0f) {
                t = t2;
            }
        }
        else {
            float candidates[2] = { t1, t2 };
            for (int i = 0; i < 2; i++) {
                float tc = candidates[i];
                if (tc <= 0.05f || tc > 30.0f) continue;
                if ((oLoc.z + tc * dLoc.z) < 0.0f) {
                    t = tc;
                    break;
                }
            }
        }
        if (t < 0.0f) {
            return 0;
        }
        float hx = oLoc.x + t * dLoc.x;
        float hy = oLoc.y + t * dLoc.y;
        float hz = oLoc.z + t * dLoc.z;
        float theta = atan2f(hx, -hz);
        u = theta / surf->centralAngle + 0.5f;
        v = 0.5f - hy / cylH;
        tHit = t;
    }

    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) {
        return 0;
    }
    if (outU != NULL) *outU = u;
    if (outV != NULL) *outV = v;
    if (outT != NULL) *outT = tHit;
    if (outHitWorld != NULL) {
        outHitWorld->x = rayO.x + rayD.x * tHit;
        outHitWorld->y = rayO.y + rayD.y * tHit;
        outHitWorld->z = rayO.z + rayD.z * tHit;
    }
    return 1;
}

int overlaySurroundRayBlockedByHigherPriority(int hoverKind, int onTransportBar,
                                              int paletteBusy, int rayHitsSubtitle) {
    if (paletteBusy || onTransportBar || rayHitsSubtitle) {
        return 1;
    }
    if (hoverKind == HOVER_NONE || hoverKind == HOVER_HALO || hoverKind == HOVER_DANMAKU_ZONE) {
        return 0;
    }
    // HOVER_SCREEN, HOVER_PALETTE, HOVER_PALETTE_DEADZONE, HOVER_BAR, HOVER_CORNER, modals, etc.
    return 1;
}

static int intersectSurroundRaySphere(XrPosef aimPose, Vec3 sphereCenter, float radius,
                                      Vec3* outDir, Vec3* outHitWorld) {
    if (radius <= 0.05f) {
        return 0;
    }
    Vec3 rayO = { aimPose.position.x, aimPose.position.y, aimPose.position.z };
    Vec3 fwd = { 0.0f, 0.0f, -1.0f };
    Vec3 rayD = vecNorm(quatRotate(aimPose.orientation, fwd));
    Vec3 oc = vecSub(rayO, sphereCenter);
    float b = vecDot(oc, rayD);
    float c = vecDot(oc, oc) - radius * radius;
    float disc = b * b - c;

    Vec3 hit;
    if (c < 0.0f) {
        float t = -b + sqrtf(disc > 0.0f ? disc : 0.0f);
        if (t < 0.01f) t = 0.01f;
        hit.x = rayO.x + rayD.x * t;
        hit.y = rayO.y + rayD.y * t;
        hit.z = rayO.z + rayD.z * t;
    }
    else {
        float t = -1.0f;
        if (disc >= 0.0f) {
            float sd = sqrtf(disc);
            float t1 = -b - sd;
            float t2 = -b + sd;
            if (t1 > 0.01f) {
                t = t1;
            }
            else if (t2 > 0.01f) {
                t = t2;
            }
        }
        if (t > 0.0f) {
            hit.x = rayO.x + rayD.x * t;
            hit.y = rayO.y + rayD.y * t;
            hit.z = rayO.z + rayD.z * t;
        }
        else {
            hit.x = sphereCenter.x + rayD.x * radius;
            hit.y = sphereCenter.y + rayD.y * radius;
            hit.z = sphereCenter.z + rayD.z * radius;
        }
    }

    Vec3 dir = vecNorm(vecSub(hit, sphereCenter));
    if (outDir != NULL) *outDir = dir;
    if (outHitWorld != NULL) *outHitWorld = hit;
    return 1;
}

int overlaySurroundRaySphereAngles(XrPosef aimPose, Vec3 sphereCenter, float radius,
                                   float* outYawDeg, float* outElevDeg, Vec3* outHitWorld) {
    Vec3 dir = { 0.0f, 0.0f, -1.0f };
    if (!intersectSurroundRaySphere(aimPose, sphereCenter, radius, &dir, outHitWorld)) {
        return 0;
    }
    float horiz = sqrtf(dir.x * dir.x + dir.z * dir.z);
    float elevDeg = radToDeg(atan2f(dir.y, horiz));
    float yawDeg = horiz > 1e-4f ? radToDeg(atan2f(-dir.x, -dir.z)) : 0.0f;
    if (outYawDeg != NULL) *outYawDeg = wrapAngleDeg180(yawDeg);
    if (outElevDeg != NULL) *outElevDeg = elevDeg;
    return 1;
}

int overlayDanmakuZoneRayHit(XrPosef aimPose, const OverlaySurfaceGeom* surf,
                             const OverlayDanmakuZoneLayout* layout, int wasHovered,
                             float* outU, float* outV, Vec3* outHitWorld) {
    if (surf == NULL || layout == NULL
            || layout->effectivePos == DANMAKU_POS_INSIDE
            || layout->widthDeg <= 1.0f || layout->heightDeg <= 0.1f) {
        return 0;
    }

    float u = -1.0f, v = -1.0f;
    Vec3 hitWorld = { 0.0f, 0.0f, 0.0f };
    if (!overlaySurfaceRayHit(aimPose, surf, &u, &v, NULL, &hitWorld)) {
        return 0;
    }

    // F2: Strict band edge bounds (opaque text rows' band area incl. glyph gaps, excl. headroom margin)
    (void)wasHovered;
    float vMin = layout->texMarginV;
    float vMax = 1.0f - layout->texMarginV;
    if (u < 0.0f || u > 1.0f || v < vMin || v > vMax) {
        return 0;
    }

    // Strict picture-overlap exclusion (§6.13): screen owns any ray landing on the picture!
    if (layout->picU0 < layout->picU1 && layout->picV0 < layout->picV1) {
        if (u >= layout->picU0 && u <= layout->picU1
                && v >= layout->picV0 && v <= layout->picV1) {
            return 0;
        }
    }

    if (outU != NULL) *outU = u;
    if (outV != NULL) *outV = v;
    if (outHitWorld != NULL) *outHitWorld = hitWorld;
    return 1;
}

static int dmzoneWidthDetents(const OverlayDanmakuZoneLayout* layout, float screenFovDeg,
                              float outDetents[4]) {
    float s = screenFovDeg;
    int n = 0;
    if (layout->effectivePos == DANMAKU_POS_CROSS) {
        // T4 (ux-spec L1459): 跨屏 detents are S+8 / S+20 / max only (S+40 applies to 上方/下方 only).
        if (s + 8.0f < layout->maxWidthDeg - 0.5f) {
            outDetents[n++] = s + 8.0f;
        }
        if (s + 20.0f < layout->maxWidthDeg - 0.5f) {
            outDetents[n++] = s + 20.0f;
        }
        outDetents[n++] = layout->maxWidthDeg;
    }
    else {
        if (s + 8.0f < layout->maxWidthDeg - 0.5f) {
            outDetents[n++] = s + 8.0f;
        }
        if (s + 20.0f < layout->maxWidthDeg - 0.5f) {
            outDetents[n++] = s + 20.0f;
        }
        if (s + 40.0f < layout->maxWidthDeg - 0.5f) {
            outDetents[n++] = s + 40.0f;
        }
        outDetents[n++] = layout->maxWidthDeg;
    }
    return n;
}

static float surroundStickResponseSquared(float raw) {
    float mag = fabsf(raw);
    if (mag <= SCREEN_STICK_DEADZONE) {
        return 0.0f;
    }
    float norm = clampf((mag - SCREEN_STICK_DEADZONE) / (1.0f - SCREEN_STICK_DEADZONE), 0.0f, 1.0f);
    return norm * norm;
}

static void stepSurroundSphereDrag(DanmakuZoneDragState* st,
                                   const DanmakuZoneDragInput* in,
                                   int trigEdge, int bEdge,
                                   DanmakuZoneDragOutput* out) {
    static const float SURROUND_DIST_DETENTS[3] = { 1.2f, 1.8f, 3.0f };
    float curAz = in->curSurroundManual ? wrapAngleDeg180(in->curSurroundAzOffsetDeg) : 0.0f;
    float curElev = in->curSurroundManual
            ? clampf(in->curSurroundElevDeg, OVERLAY_SURROUND_DRAG_MIN_ELEV_DEG, OVERLAY_SURROUND_DRAG_MAX_ELEV_DEG)
            : 0.5f * (in->layout.topElevDeg + in->layout.botElevDeg);
    float defaultR = in->layout.surroundRadiusM > 0.1f
            ? in->layout.surroundRadiusM : OVERLAY_SURROUND_RADIUS_MAX_M;
    float curR = clampf(in->curSurroundManual && in->curSurroundRadiusM > 0.1f
                        ? in->curSurroundRadiusM : defaultR,
                        OVERLAY_SURROUND_DRAG_MIN_RADIUS_M,
                        OVERLAY_SURROUND_DRAG_MAX_RADIUS_M);

    out->surroundManual = in->curSurroundManual ? 1 : 0;
    out->surroundAzOffsetDeg = curAz;
    out->surroundElevDeg = curElev;
    out->surroundRadiusM = curR;

    if (!st->active) {
        st->hover = in->rayHitsOffPictureZone ? 1 : 0;
        out->hover = st->hover;
        out->hoverEntered = (st->hover && !st->prevHover) ? 1 : 0;
        if (out->hoverEntered && !in->otherTargetHovered
                && (!st->hasSurroundHoverHaptic
                    || in->nowNs - st->lastSurroundHoverHapticNs
                       >= OVERLAY_SURROUND_HOVER_HAPTIC_COOLDOWN_NS)) {
            out->hoverHaptic = 1;
            st->hasSurroundHoverHaptic = 1;
            st->lastSurroundHoverHapticNs = in->nowNs;
        }
        out->claimRay = st->hover;
        st->prevHover = st->hover;

        if (st->hover && trigEdge) {
            st->active = 1;
            st->isSurroundDrag = 1;
            st->byTrigger = 1;
            st->byHand = in->isHandTracking ? 1 : 0;
            st->axis = DMZONE_AXIS_SURROUND_POS;
            st->prePos = DANMAKU_POS_SURROUND;
            st->preSurroundManual = in->curSurroundManual ? 1 : 0;
            st->preSurroundAzOffsetDeg = curAz;
            st->preSurroundElevDeg = curElev;
            st->preSurroundRadiusM = curR;
            st->curSurroundAzOffsetDeg = curAz;
            st->curSurroundElevDeg = curElev;
            st->curSurroundRadiusM = curR;
            st->handOrigin = in->handPos;
            st->surroundHandOriginRadiusM = curR;
            st->lastSurroundAimPose = in->aimPose;
            st->hasLastSurroundAim = in->aimPoseValid ? 1 : 0;
            st->surroundZenithHold = 0;
            st->surroundRawElevDeg = curElev;
            st->limitHitAxis = DMZONE_AXIS_NONE;
            st->limitHitDir = 0;
            st->hasLastSurroundDistDetent = 0;

            Vec3 rayDir = { 0.0f, 0.0f, -1.0f };
            Vec3 hitPt = { 0.0f, 0.0f, 0.0f };
            if (in->aimPoseValid && intersectSurroundRaySphere(
                    in->aimPose, in->surroundAnchorPos, curR, &rayDir, &hitPt)) {
                float horiz = sqrtf(rayDir.x * rayDir.x + rayDir.z * rayDir.z);
                float rayElevDeg = radToDeg(atan2f(rayDir.y, horiz));
                if (fabsf(rayElevDeg) > OVERLAY_SURROUND_ZENITH_HOLD_DEG) {
                    st->surroundZenithHold = 1;
                }
                out->hasSurroundHitWorld = 1;
                out->surroundHitWorld = hitPt;
            }

            out->active = 1;
            out->started = 1;
            out->axis = st->axis;
            out->claimRay = 1;
            out->surroundManual = 1;
            out->surroundAzOffsetDeg = curAz;
            out->surroundElevDeg = curElev;
            out->surroundRadiusM = curR;
            out->hapticEvent = SCREEN_HAPTIC_HINT;
            return;
        }
        return;
    }

    // Active surround sphere drag: B undoes cleanly back to pre-drag state (auto or prior manual).
    if (bEdge) {
        st->active = 0;
        st->isSurroundDrag = 0;
        st->hover = 0;
        st->prevHover = 0;
        st->dragHand = -1;
        st->hasLastSurroundAim = 0;
        st->surroundZenithHold = 0;
        st->hasSurroundHoverHaptic = 1;
        st->lastSurroundHoverHapticNs = in->nowNs;
        out->undone = 1;
        out->consumeB = 1;
        out->surroundManual = st->preSurroundManual;
        out->surroundAzOffsetDeg = st->preSurroundAzOffsetDeg;
        out->surroundElevDeg = st->preSurroundElevDeg;
        out->surroundRadiusM = st->preSurroundRadiusM;
        out->hapticEvent = SCREEN_HAPTIC_HINT;
        return;
    }

    if (!in->triggerDown) {
        st->active = 0;
        st->isSurroundDrag = 0;
        st->hover = 0;
        st->prevHover = 0;
        st->dragHand = -1;
        st->hasLastSurroundAim = 0;
        st->surroundZenithHold = 0;
        st->hasSurroundHoverHaptic = 1;
        st->lastSurroundHoverHapticNs = in->nowNs;
        out->saved = 1;
        out->axis = st->axis;
        out->surroundManual = 1;
        out->surroundAzOffsetDeg = st->curSurroundAzOffsetDeg;
        out->surroundElevDeg = st->curSurroundElevDeg;
        out->surroundRadiusM = st->curSurroundRadiusM;
        return;
    }

    float dt = in->dt > 0.0f ? in->dt : 0.0f;
    if (dt > 0.1f) dt = 0.1f;

    st->axis = DMZONE_AXIS_SURROUND_POS;

    // 1. Sphere radius adjustment (0.8..6.0 m):
    //    - Controller: thumbstick Y uses exact screen distance curve (stickResponseSquared +
    //      powf(SCREEN_DIST_LOG_RATE, dirY * curveY * dt)), with detent & limit haptics.
    //    - Hand tracking: forward/back hand motion along headForward uses SCREEN_HAND_DIST_FACTOR.
    if (!st->byHand) {
        float sy = in->rStickY;
        float curveY = surroundStickResponseSquared(sy);
        if (curveY > 0.0f) {
            int dirY = sy > 0.0f ? 1 : -1;
            st->axis = DMZONE_AXIS_SURROUND_DIST;
            float prevR = st->curSurroundRadiusM;
            float factor = powf(SCREEN_DIST_LOG_RATE, (float)dirY * curveY * dt);
            float targetR = prevR * factor;
            float nextR = clampf(targetR,
                                 OVERLAY_SURROUND_DRAG_MIN_RADIUS_M,
                                 OVERLAY_SURROUND_DRAG_MAX_RADIUS_M);
            // Light detent haptic tick crossing natural surround radii (1.2 / 1.8 / 3.0 m)
            if (st->hasLastSurroundDistDetent
                    && fabsf(prevR - st->lastSurroundDistDetentM) > 0.04f) {
                st->hasLastSurroundDistDetent = 0;
            }
            for (int i = 0; i < 3; i++) {
                float d = SURROUND_DIST_DETENTS[i];
                if (st->hasLastSurroundDistDetent
                        && fabsf(d - st->lastSurroundDistDetentM) < 1e-4f) {
                    continue;
                }
                // Strictly from one side, as the screen distance detents: a slow stick
                // steps less than any margin
                if ((dirY > 0 && prevR < d && nextR >= d)
                        || (dirY < 0 && prevR > d && nextR <= d)) {
                    st->hasLastSurroundDistDetent = 1;
                    st->lastSurroundDistDetentM = d;
                    if (out->hapticEvent == SCREEN_HAPTIC_NONE) {
                        out->hapticEvent = SCREEN_HAPTIC_DETENT;
                    }
                    break;
                }
            }
            int hitLim = (dirY < 0 && targetR <= OVERLAY_SURROUND_DRAG_MIN_RADIUS_M + 1e-4f)
                    || (dirY > 0 && targetR >= OVERLAY_SURROUND_DRAG_MAX_RADIUS_M - 1e-4f);
            if (hitLim) {
                if (st->limitHitAxis != DMZONE_AXIS_SURROUND_DIST || st->limitHitDir != dirY) {
                    st->limitHitAxis = DMZONE_AXIS_SURROUND_DIST;
                    st->limitHitDir = dirY;
                    out->hapticEvent = SCREEN_HAPTIC_LIMIT;
                }
            }
            else if (st->limitHitAxis == DMZONE_AXIS_SURROUND_DIST) {
                st->limitHitAxis = DMZONE_AXIS_NONE;
                st->limitHitDir = 0;
            }
            st->curSurroundRadiusM = nextR;
        }
        else if (st->limitHitAxis == DMZONE_AXIS_SURROUND_DIST) {
            st->limitHitAxis = DMZONE_AXIS_NONE;
            st->limitHitDir = 0;
        }
    }
    else {
        Vec3 delta = vecSub(in->handPos, st->handOrigin);
        float dfwd = vecDot(delta, in->headForward);
        if (fabsf(dfwd) >= SCREEN_HAND_DEADZONE_M) {
            float effFwd = dfwd - (dfwd > 0.0f ? SCREEN_HAND_DEADZONE_M : -SCREEN_HAND_DEADZONE_M);
            float steps = effFwd / SCREEN_HAND_DIST_STEP_M;
            float targetR = st->surroundHandOriginRadiusM * powf(SCREEN_HAND_DIST_FACTOR, steps);
            st->curSurroundRadiusM = clampf(targetR,
                                            OVERLAY_SURROUND_DRAG_MIN_RADIUS_M,
                                            OVERLAY_SURROUND_DRAG_MAX_RADIUS_M);
            st->axis = DMZONE_AXIS_SURROUND_DIST;
        }
    }

    // 2. Band placement follows the ray incrementally and 1:1: every frame the previous and the
    //    current aim rays are both intersected with the sphere at the CURRENT radius, so
    //    - the ray's elevation change moves the band's centre elevation e by exactly that much
    //      (accumulated unclamped, shown clamped to -70..+70: no slip past a limit),
    //    - the ray's azimuth change moves the content window centre (fixed comments and the
    //      150 deg window) by exactly that much; the band's own yaw follows the head, so it
    //      has no azimuth of its own. Ignored while either ray is within 10 deg of the
    //      zenith/nadir where azimuth spins.
    //    Grab, a radius change (stick or hand) and release never move anything on their own.
    //    With hand tracking the hand's push/pull IS the radius gesture, so only the aim's turn
    //    counts there (both rays from the current origin); a controller's ray is followed as is.
    if (in->aimPoseValid) {
        Vec3 rayDir = { 0.0f, 0.0f, -1.0f };
        Vec3 hitPt = { 0.0f, 0.0f, 0.0f };
        if (intersectSurroundRaySphere(in->aimPose, in->surroundAnchorPos,
                                       st->curSurroundRadiusM, &rayDir, &hitPt)) {
            float horiz = sqrtf(rayDir.x * rayDir.x + rayDir.z * rayDir.z);
            float rayElevDeg = radToDeg(atan2f(rayDir.y, horiz));
            float rayAzDeg = horiz > 1e-5f ? radToDeg(atan2f(-rayDir.x, -rayDir.z)) : 0.0f;
            Vec3 prevDir = { 0.0f, 0.0f, -1.0f };
            XrPosef prevAim = st->lastSurroundAimPose;
            if (st->byHand) {
                prevAim.position = in->aimPose.position;
            }
            if (st->hasLastSurroundAim
                    && intersectSurroundRaySphere(prevAim, in->surroundAnchorPos,
                                                  st->curSurroundRadiusM, &prevDir, NULL)) {
                float pHoriz = sqrtf(prevDir.x * prevDir.x + prevDir.z * prevDir.z);
                float prevElevDeg = radToDeg(atan2f(prevDir.y, pHoriz));
                float prevAzDeg = pHoriz > 1e-5f ? radToDeg(atan2f(-prevDir.x, -prevDir.z)) : 0.0f;
                st->surroundRawElevDeg += rayElevDeg - prevElevDeg;
                int zenith = (fabsf(rayElevDeg) > OVERLAY_SURROUND_ZENITH_HOLD_DEG
                              || fabsf(prevElevDeg) > OVERLAY_SURROUND_ZENITH_HOLD_DEG) ? 1 : 0;
                if (!zenith) {
                    st->curSurroundAzOffsetDeg = wrapAngleDeg180(
                            st->curSurroundAzOffsetDeg + wrapAngleDeg180(rayAzDeg - prevAzDeg));
                }
            }
            st->surroundZenithHold = fabsf(rayElevDeg) > OVERLAY_SURROUND_ZENITH_HOLD_DEG ? 1 : 0;

            float rawElev = st->surroundRawElevDeg;
            int elevDir = rawElev > OVERLAY_SURROUND_DRAG_MAX_ELEV_DEG + 1e-3f ? 1
                    : (rawElev < OVERLAY_SURROUND_DRAG_MIN_ELEV_DEG - 1e-3f ? -1 : 0);
            if (elevDir != 0) {
                if (st->limitHitAxis != DMZONE_AXIS_SURROUND_POS || st->limitHitDir != elevDir) {
                    st->limitHitAxis = DMZONE_AXIS_SURROUND_POS;
                    st->limitHitDir = elevDir;
                    if (out->hapticEvent == SCREEN_HAPTIC_NONE) {
                        out->hapticEvent = SCREEN_HAPTIC_LIMIT;
                    }
                }
            }
            else if (st->limitHitAxis == DMZONE_AXIS_SURROUND_POS) {
                st->limitHitAxis = DMZONE_AXIS_NONE;
                st->limitHitDir = 0;
            }
            st->curSurroundElevDeg = clampf(rawElev,
                                            OVERLAY_SURROUND_DRAG_MIN_ELEV_DEG,
                                            OVERLAY_SURROUND_DRAG_MAX_ELEV_DEG);
            out->hasSurroundHitWorld = 1;
            out->surroundHitWorld = hitPt;
        }
        st->lastSurroundAimPose = in->aimPose;
        st->hasLastSurroundAim = 1;
    }

    st->hover = 1;
    st->prevHover = 1;
    out->active = 1;
    out->hover = 1;
    out->axis = st->axis;
    out->claimRay = 1;
    out->surroundManual = 1;
    out->surroundAzOffsetDeg = st->curSurroundAzOffsetDeg;
    out->surroundElevDeg = st->curSurroundElevDeg;
    out->surroundRadiusM = st->curSurroundRadiusM;
}

void overlayStepDanmakuZoneDrag(DanmakuZoneDragState* st,
                                const DanmakuZoneDragInput* in,
                                DanmakuZoneDragOutput* out) {
    if (st == NULL || in == NULL || out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->overhangDeg = in->curOverhangDeg;
    out->gapDeg = in->curGapDeg;
    out->rows = in->curRows;
    out->surroundManual = in->curSurroundManual ? 1 : 0;
    out->surroundAzOffsetDeg = in->curSurroundAzOffsetDeg;
    out->surroundElevDeg = in->curSurroundElevDeg;
    out->surroundRadiusM = in->curSurroundRadiusM;

    int gripEdge = in->gripDown && !st->prevGrip;
    int trigEdge = in->triggerDown && !st->prevTrigger;
    int bEdge = in->btnB && !st->prevB;
    st->prevGrip = in->gripDown;
    st->prevTrigger = in->triggerDown;
    st->prevB = in->btnB;

    // The ABOVE strip standing in for a surround band in front of a near screen is not draggable:
    // its width, gap and rows would land in the ABOVE settings the user did not choose.
    if (!in->eligible || in->layout.effectivePos == DANMAKU_POS_INSIDE
            || (in->layout.clampMask & DANMAKU_CLAMP_SURROUND_NEAR) != 0) {
        st->active = 0;
        st->isSurroundDrag = 0;
        st->hover = 0;
        st->prevHover = 0;
        st->dragHand = -1;
        st->handHolding = 0;
        st->trigCandidate = 0;
        st->hasLastSurroundAim = 0;
        st->surroundZenithHold = 0;
        return;
    }

    if (in->layout.effectivePos == DANMAKU_POS_SURROUND) {
        if (st->active && !st->isSurroundDrag) {
            st->active = 0;
        }
        stepSurroundSphereDrag(st, in, trigEdge, bEdge, out);
        return;
    }
    if (st->active && st->isSurroundDrag) {
        st->active = 0;
        st->isSurroundDrag = 0;
        st->dragHand = -1;
    }

    float sFov = in->layout.widthDeg - 2.0f * in->layout.overhangDeg;
    if (sFov < SCREEN_DIST_FOV_MIN_DEG) sFov = SCREEN_DIST_FOV_MIN_DEG;
    int isStrip = (in->layout.effectivePos == DANMAKU_POS_ABOVE
                   || in->layout.effectivePos == DANMAKU_POS_BELOW) ? 1 : 0;
    // A5 / F3: When ABOVE <-> BELOW temporarily falls back to the opposite edge, disable gap & rows
    // drag axes so dragging the temporary strip never overwrites the user's saved gap or rows.
    int fallbackActive = (in->layout.clampMask
                          & (DANMAKU_CLAMP_FALLBACK_ABOVE | DANMAKU_CLAMP_FALLBACK_BELOW)) != 0 ? 1 : 0;
    int allowGapRows = (isStrip && !fallbackActive) ? 1 : 0;
    float minOverhang = (in->layout.minWidthDeg - sFov) * 0.5f;
    float maxOverhang = (in->layout.maxWidthDeg - sFov) * 0.5f;
    if (maxOverhang < minOverhang) maxOverhang = minOverhang;
    float minGap = in->layout.effectivePos == DANMAKU_POS_ABOVE
            ? OVERLAY_ABOVE_MIN_GAP_DEG : OVERLAY_BELOW_MIN_GAP_DEG;
    float maxGap = OVERLAY_STRIP_MAX_GAP_DEG;

    if (!st->active) {
        st->hover = in->rayHitsOffPictureZone ? 1 : 0;
        out->hover = st->hover;
        out->claimRay = st->hover;

        int startDrag = 0;
        int byTrigger = 0;
        int byHand = 0;

        if (!in->isHandTracking) {
            st->handHolding = 0;
            if (st->hover && gripEdge) {
                startDrag = 1;
            }
            else if (in->triggerAdjustEnabled) {
                if (st->hover && trigEdge) {
                    st->trigCandidate = 1;
                    st->trigDownNs = in->nowNs;
                }
                if (!in->triggerDown) {
                    st->trigCandidate = 0;
                }
                else if (st->trigCandidate && fabsf(in->rStickX) > SCREEN_STICK_ENGAGE) {
                    startDrag = 1;
                    byTrigger = 1;
                    st->trigCandidate = 0;
                }
            }
        }
        else {
            st->trigCandidate = 0;
            if (st->hover && trigEdge) {
                st->handHolding = 1;
                st->handHoldStartNs = in->nowNs;
            }
            if (!in->triggerDown || !st->hover) {
                st->handHolding = 0;
            }
            else if (st->handHolding
                     && (in->nowNs - st->handHoldStartNs) >= OVERLAY_DMZONE_HAND_HOLD_NS) {
                startDrag = 1;
                byHand = 1;
                st->handHolding = 0;
            }
        }

        if (startDrag) {
            st->active = 1;
            st->byTrigger = byTrigger;
            st->byHand = byHand;
            st->axis = byTrigger ? DMZONE_AXIS_WIDTH : DMZONE_AXIS_NONE;
            st->prePos = in->layout.effectivePos;
            st->preOverhangDeg = in->curOverhangDeg;
            st->preGapDeg = in->curGapDeg;
            st->preRows = in->curRows;
            st->curOverhangDeg = in->curOverhangDeg;
            st->curGapDeg = in->curGapDeg;
            st->curRows = in->curRows;
            st->startAimElevDeg = in->aimElevDeg;
            st->startGapDeg = in->curGapDeg;
            st->handOrigin = in->handPos;
            st->handStartOverhangDeg = in->curOverhangDeg;
            st->handStartGapDeg = in->curGapDeg;
            st->detentHoldUntilNs = 0;
            st->hasLastDetent = 0;
            st->limitHitAxis = DMZONE_AXIS_NONE;
            st->limitHitDir = 0;
            st->rowStickLatched = 0;

            out->active = 1;
            out->started = 1;
            out->axis = st->axis;
            out->claimRay = 1;
            out->hapticEvent = SCREEN_HAPTIC_HINT;
            return;
        }
        return;
    }

    // Active drag: B undoes immediately and consumes B before palette/exit!
    if (bEdge) {
        st->active = 0;
        st->hover = 0;
        out->undone = 1;
        out->consumeB = 1;
        out->overhangDeg = st->preOverhangDeg;
        out->gapDeg = st->preGapDeg;
        out->rows = st->preRows;
        out->hapticEvent = SCREEN_HAPTIC_HINT;
        return;
    }

    int stillHeld = st->byHand ? in->triggerDown
            : (st->byTrigger ? in->triggerDown : in->gripDown);
    if (!stillHeld) {
        st->active = 0;
        out->saved = 1;
        out->overhangDeg = st->curOverhangDeg;
        out->gapDeg = st->curGapDeg;
        out->rows = st->curRows;
        out->axis = st->axis;
        return;
    }

    float dt = in->dt > 0.0f ? in->dt : 0.0f;
    if (dt > 0.1f) dt = 0.1f;

    if (st->byHand) {
        Vec3 delta = vecSub(in->handPos, st->handOrigin);
        float dx = vecDot(delta, in->headRight);
        float dy = vecDot(delta, in->headUp);
        if (st->axis == DMZONE_AXIS_NONE) {
            if (fabsf(dx) >= OVERLAY_DMZONE_HAND_DEADZONE_M
                    || (allowGapRows && fabsf(dy) >= OVERLAY_DMZONE_HAND_DEADZONE_M)) {
                st->axis = (allowGapRows && fabsf(dy) > fabsf(dx))
                        ? DMZONE_AXIS_GAP : DMZONE_AXIS_WIDTH;
                st->handOrigin = in->handPos;
                st->handStartOverhangDeg = st->curOverhangDeg;
                st->handStartGapDeg = st->curGapDeg;
            }
        }
        else if (st->axis == DMZONE_AXIS_WIDTH) {
            // A4: Never overwrite a saved overhang that already exceeds the display cap!
            if (st->handStartOverhangDeg > maxOverhang + 1e-3f) {
                if (dx >= 0.0f || maxOverhang <= minOverhang + 1e-3f) {
                    if (st->limitHitAxis != DMZONE_AXIS_WIDTH || st->limitHitDir != 1) {
                        st->limitHitAxis = DMZONE_AXIS_WIDTH;
                        st->limitHitDir = 1;
                        out->hapticEvent = SCREEN_HAPTIC_LIMIT;
                    }
                }
                else {
                    float rawW = in->layout.maxWidthDeg + dx * OVERLAY_DMZONE_HAND_WIDTH_DEG_PER_M;
                    if (rawW < in->layout.maxWidthDeg - 1e-3f) {
                        float clampedW = clampf(rawW, in->layout.minWidthDeg, in->layout.maxWidthDeg);
                        st->curOverhangDeg = clampf((clampedW - sFov) * 0.5f, minOverhang, maxOverhang);
                    }
                }
            }
            else if (st->handStartOverhangDeg < minOverhang - 1e-3f) {
                if (dx <= 0.0f || maxOverhang <= minOverhang + 1e-3f) {
                    if (st->limitHitAxis != DMZONE_AXIS_WIDTH || st->limitHitDir != -1) {
                        st->limitHitAxis = DMZONE_AXIS_WIDTH;
                        st->limitHitDir = -1;
                        out->hapticEvent = SCREEN_HAPTIC_LIMIT;
                    }
                }
                else {
                    float rawW = in->layout.minWidthDeg + dx * OVERLAY_DMZONE_HAND_WIDTH_DEG_PER_M;
                    if (rawW > in->layout.minWidthDeg + 1e-3f) {
                        float clampedW = clampf(rawW, in->layout.minWidthDeg, in->layout.maxWidthDeg);
                        st->curOverhangDeg = clampf((clampedW - sFov) * 0.5f, minOverhang, maxOverhang);
                    }
                }
            }
            else {
                float rawW = sFov + 2.0f * st->handStartOverhangDeg
                        + dx * OVERLAY_DMZONE_HAND_WIDTH_DEG_PER_M;
                float clampedW = clampf(rawW, in->layout.minWidthDeg, in->layout.maxWidthDeg);
                st->curOverhangDeg = clampf((clampedW - sFov) * 0.5f, minOverhang, maxOverhang);
            }
        }
        else if (st->axis == DMZONE_AXIS_GAP && allowGapRows) {
            float sign = in->layout.effectivePos == DANMAKU_POS_ABOVE ? 1.0f : -1.0f;
            float rawGap = st->handStartGapDeg + sign * dy * OVERLAY_DMZONE_HAND_GAP_DEG_PER_M;
            st->curGapDeg = clampf(roundf(rawGap * 2.0f) * 0.5f, minGap, maxGap);
        }
    }
    else {
        // Controller grip or trigger+stickX drag:
        // 1. Stick X adjusts width at 20 deg/s with 300 ms dwell at detents
        float ax = fabsf(in->rStickX);
        if (ax > SCREEN_STICK_DEADZONE) {
            int dir = in->rStickX > 0.0f ? 1 : -1;
            float normMag = clampf((ax - SCREEN_STICK_DEADZONE) / (1.0f - SCREEN_STICK_DEADZONE),
                                   0.0f, 1.0f);
            st->axis = DMZONE_AXIS_WIDTH;

            // A4: When saved overhang already exceeds the display cap (or is below floor), pushing
            // further past the limit emits LIMIT haptic and preserves the saved value untouched!
            int blockedBeyondMax = (st->curOverhangDeg > maxOverhang + 1e-3f)
                    && (dir > 0 || maxOverhang <= minOverhang + 1e-3f);
            int blockedBelowMin = (st->curOverhangDeg < minOverhang - 1e-3f)
                    && (dir < 0 || maxOverhang <= minOverhang + 1e-3f);
            if (blockedBeyondMax || blockedBelowMin) {
                if (st->limitHitAxis != DMZONE_AXIS_WIDTH || st->limitHitDir != dir) {
                    st->limitHitAxis = DMZONE_AXIS_WIDTH;
                    st->limitHitDir = dir;
                    out->hapticEvent = SCREEN_HAPTIC_LIMIT;
                }
            }
            else {
                int heldDetent = 0;
                if (st->detentHoldUntilNs != 0) {
                    if (dir != st->detentHoldDir) {
                        st->detentHoldUntilNs = 0;
                        st->hasLastDetent = 0;
                    }
                    else if (in->nowNs < st->detentHoldUntilNs) {
                        st->curOverhangDeg = clampf((st->detentHoldWidthDeg - sFov) * 0.5f,
                                                    minOverhang, maxOverhang);
                        heldDetent = 1;
                    }
                    else {
                        st->detentHoldUntilNs = 0;
                    }
                }

                if (!heldDetent) {
                    float effStartOverhang = clampf(st->curOverhangDeg, minOverhang, maxOverhang);
                    float prevW = sFov + 2.0f * effStartOverhang;
                    float nextW = prevW + (float)dir * normMag * OVERLAY_DMZONE_WIDTH_SPEED_DEG_S * dt;

                    if (st->hasLastDetent && fabsf(prevW - st->lastDetentWidthDeg) > 0.6f) {
                        st->hasLastDetent = 0;
                    }
                    float detents[4];
                    int nDet = dmzoneWidthDetents(&in->layout, sFov, detents);
                    int crossed = 0;
                    float crossW = 0.0f;
                    for (int i = 0; i < nDet; i++) {
                        float dw = detents[i];
                        if (st->hasLastDetent && fabsf(dw - st->lastDetentWidthDeg) < 0.1f) {
                            continue;
                        }
                        if ((dir > 0 && prevW < dw - 1e-3f && nextW >= dw)
                                || (dir < 0 && prevW > dw + 1e-3f && nextW <= dw)) {
                            if (!crossed || (dir > 0 ? dw < crossW : dw > crossW)) {
                                crossW = dw;
                                crossed = 1;
                            }
                        }
                    }
                    if (crossed) {
                        st->curOverhangDeg = clampf((crossW - sFov) * 0.5f, minOverhang, maxOverhang);
                        st->detentHoldUntilNs = in->nowNs + OVERLAY_DMZONE_DETENT_HOLD_NS;
                        st->detentHoldWidthDeg = crossW;
                        st->detentHoldDir = dir;
                        st->hasLastDetent = 1;
                        st->lastDetentWidthDeg = crossW;
                        st->limitHitAxis = DMZONE_AXIS_NONE;
                        out->hapticEvent = SCREEN_HAPTIC_DETENT;
                    }
                    else {
                        int hitMin = (nextW <= in->layout.minWidthDeg && dir < 0);
                        int hitMax = (nextW >= in->layout.maxWidthDeg && dir > 0);
                        float clampedW = clampf(nextW, in->layout.minWidthDeg, in->layout.maxWidthDeg);
                        st->curOverhangDeg = clampf((clampedW - sFov) * 0.5f, minOverhang, maxOverhang);
                        if (hitMin || hitMax) {
                            if (st->limitHitAxis != DMZONE_AXIS_WIDTH || st->limitHitDir != dir) {
                                st->limitHitAxis = DMZONE_AXIS_WIDTH;
                                st->limitHitDir = dir;
                                out->hapticEvent = SCREEN_HAPTIC_LIMIT;
                            }
                        }
                        else if (st->limitHitAxis == DMZONE_AXIS_WIDTH) {
                            st->limitHitAxis = DMZONE_AXIS_NONE;
                            st->limitHitDir = 0;
                        }
                    }
                }
            }
        }
        else {
            st->detentHoldUntilNs = 0;
            if (st->limitHitAxis == DMZONE_AXIS_WIDTH) {
                st->limitHitAxis = DMZONE_AXIS_NONE;
                st->limitHitDir = 0;
            }
        }

        // 2. Grip on ABOVE/BELOW (disabled during BELOW->ABOVE fallback per A5):
        //    vertical hand aim motion adjusts gap (cannot cross picture!)
        if (!st->byTrigger && allowGapRows) {
            float dElev = in->aimElevDeg - st->startAimElevDeg;
            if (fabsf(dElev) >= 0.4f) {
                float sign = in->layout.effectivePos == DANMAKU_POS_ABOVE ? 1.0f : -1.0f;
                float rawGap = st->startGapDeg + sign * dElev;
                float snapped = roundf(rawGap * 2.0f) * 0.5f;
                float clampedGap = clampf(snapped, minGap, maxGap);
                if (fabsf(clampedGap - st->curGapDeg) >= 0.25f) {
                    st->curGapDeg = clampedGap;
                    st->axis = DMZONE_AXIS_GAP;
                }
                if ((rawGap < minGap - 0.1f || rawGap > maxGap + 0.1f)) {
                    int limDir = rawGap < minGap ? -1 : 1;
                    if (st->limitHitAxis != DMZONE_AXIS_GAP || st->limitHitDir != limDir) {
                        st->limitHitAxis = DMZONE_AXIS_GAP;
                        st->limitHitDir = limDir;
                        if (out->hapticEvent == SCREEN_HAPTIC_NONE) {
                            out->hapticEvent = SCREEN_HAPTIC_LIMIT;
                        }
                    }
                }
                else if (st->limitHitAxis == DMZONE_AXIS_GAP) {
                    st->limitHitAxis = DMZONE_AXIS_NONE;
                    st->limitHitDir = 0;
                }
            }

            // 3. Stick Y discrete push adjusts row count (1 row per push, 1..5)
            float ay = fabsf(in->rStickY);
            if (ay < SCREEN_STICK_DEADZONE) {
                st->rowStickLatched = 0;
            }
            else if (!st->rowStickLatched && ay > 0.55f && ax < 0.45f) {
                st->rowStickLatched = 1;
                int dir = in->rStickY > 0.0f ? 1 : -1;
                int nextR = st->curRows + dir;
                if (nextR < OVERLAY_STRIP_MIN_ROWS || nextR > OVERLAY_STRIP_MAX_ROWS) {
                    if (out->hapticEvent == SCREEN_HAPTIC_NONE) {
                        out->hapticEvent = SCREEN_HAPTIC_LIMIT;
                    }
                }
                else {
                    st->curRows = nextR;
                    st->axis = DMZONE_AXIS_ROWS;
                    if (out->hapticEvent == SCREEN_HAPTIC_NONE) {
                        out->hapticEvent = SCREEN_HAPTIC_HINT;
                    }
                }
            }
        }
    }

    out->active = 1;
    out->hover = 1;
    out->claimRay = 1;
    out->axis = st->axis;
    out->overhangDeg = st->curOverhangDeg;
    out->gapDeg = st->curGapDeg;
    out->rows = st->curRows;
}

// ---- Slot table, anchor clock, frame pipeline & layer drop ladder ----

void danmakuSlotTableClear(DanmakuSlotTable* t) {
    if (t == NULL) return;
    memset(t->uploadedGen, 0, sizeof(t->uploadedGen));
}

void danmakuSlotTableMarkUploaded(DanmakuSlotTable* t, int slotIndex, uint32_t gen) {
    if (t == NULL || slotIndex < 0 || slotIndex >= DANMAKU_MAX_SLOTS || gen == 0) {
        return;
    }
    t->uploadedGen[slotIndex] = gen;
}

int danmakuSlotTableIsReady(const DanmakuSlotTable* t, int slotIndex, uint32_t gen) {
    if (t == NULL || slotIndex < 0 || slotIndex >= DANMAKU_MAX_SLOTS || gen == 0) {
        return 0;
    }
    return t->uploadedGen[slotIndex] == gen ? 1 : 0;
}

void danmakuClockReset(DanmakuClockTracker* c) {
    if (c == NULL) return;
    memset(c, 0, sizeof(*c));
}

void danmakuClockSetAnchor(DanmakuClockTracker* c, int64_t timelineMs,
                           int64_t anchorMonoNs, int paused, int hardReset) {
    if (c == NULL) return;
    double anchorSec = timelineMs > 0 ? ((double)timelineMs / 1000.0) : 0.0;
    c->anchorTimelineSec = anchorSec;
    c->anchorMonoNs = anchorMonoNs;
    c->paused = paused ? 1 : 0;
    if (!c->initialized || hardReset) {
        c->currentSec = anchorSec;
        c->initialized = 1;
    }
    else if (c->paused) {
        if (anchorSec > c->currentSec) {
            c->currentSec = anchorSec;
        }
    }
}

float danmakuClockSample(DanmakuClockTracker* c, int64_t nowMonoNs, float dtSec) {
    if (c == NULL || !c->initialized) {
        return 0.0f;
    }
    if (c->paused) {
        return (float)c->currentSec;
    }
    double dt = dtSec > 0.0f ? (double)dtSec : 0.0;
    if (dt > 0.10) {
        dt = 0.10;
    }
    double elapsedSinceAnchor = 0.0;
    if (c->anchorMonoNs > 0 && nowMonoNs > c->anchorMonoNs) {
        elapsedSinceAnchor = (double)(nowMonoNs - c->anchorMonoNs) / 1e9;
    }
    double targetSec = c->anchorTimelineSec + elapsedSinceAnchor;
    double predictedSec = c->currentSec + dt;
    double err = targetSec - predictedSec;

    if (err > 0.50) {
        c->currentSec = targetSec;
        return (float)c->currentSec;
    }
    if (err < -0.50) {
        return (float)c->currentSec;
    }

    double rate = 1.0 + err * 4.0;
    if (rate < 0.85) rate = 0.85;
    if (rate > 1.25) rate = 1.25;
    double nextSec = c->currentSec + dt * rate;
    if (nextSec < c->currentSec) {
        nextSec = c->currentSec;
    }
    c->currentSec = nextSec;
    return (float)c->currentSec;
}

static float overlayPhiForBand(const OverlayDepthLayers* d, int band) {
    if (band == DANMAKU_LAYER_NEAR) return d->nearPhiDeg;
    if (band == DANMAKU_LAYER_MID)  return d->midPhiDeg;
    return d->farPhiDeg;
}

void danmakuPipelineInit(DanmakuFramePipeline* pipe) {
    if (pipe == NULL) return;
    memset(pipe, 0, sizeof(*pipe));
    danmakuSlotTableClear(&pipe->slotTable);
    danmakuClockReset(&pipe->clockTracker);
}

int overlayRemapDanmakuItemToLayout(const DanmakuNativeItem* it,
                                    int snapEffectivePos,
                                    float snapWidthDeg, float snapHeightDeg,
                                    float snapTexMarginDeg,
                                    const OverlayDanmakuZoneLayout* renderLayout,
                                    float* ioX, float* ioY, float* ioW, float* ioH) {
    if (it == NULL || renderLayout == NULL || ioX == NULL || ioY == NULL
            || ioW == NULL || ioH == NULL) {
        return 1;
    }
    if (renderLayout->effectivePos != snapEffectivePos) {
        return 0;
    }
    int effPos = renderLayout->effectivePos;
    int effTracks = renderLayout->trackCount > 0 ? renderLayout->trackCount : renderLayout->rows;
    if (effTracks < 1) effTracks = 1;
    int effRows = renderLayout->rows > 0 ? renderLayout->rows : effTracks;
    if (it->mode == DANMAKU_MODE_BOTTOM) {
        int maxBot = effTracks < 3 ? effTracks : 3;
        if (effPos == DANMAKU_POS_ABOVE || effPos == DANMAKU_POS_BELOW) {
            int topFixed = (effRows + 1) / 2;
            if (topFixed < 1) topFixed = 1;
            maxBot = effRows - topFixed;
            if (maxBot < 1) maxBot = 1;
        }
        else if (effPos == DANMAKU_POS_SURROUND) {
            // At 1 effective SURROUND row, fixed comments are skipped so scrolling row 0 never
            // runs over a centered fixed comment on the lone row.
            maxBot = effRows <= 1 ? 0 : 1;
        }
        if (it->trackIndex >= maxBot) {
            return 0;
        }
    }
    else if (it->mode == DANMAKU_MODE_TOP) {
        int maxTop = effTracks;
        if (effPos == DANMAKU_POS_ABOVE || effPos == DANMAKU_POS_BELOW) {
            maxTop = (effRows + 1) / 2;
            if (maxTop < 1) maxTop = 1;
        }
        else if (effPos == DANMAKU_POS_SURROUND) {
            maxTop = effRows <= 1 ? 0 : 1;
        }
        if (it->trackIndex >= maxTop) {
            return 0;
        }
    }
    else {
        if (it->trackIndex >= effTracks) {
            return 0;
        }
    }

    if (snapHeightDeg > 0.1f && renderLayout->heightDeg > 0.1f) {
        float sMargin = snapTexMarginDeg > 0.0f ? snapTexMarginDeg : OVERLAY_ZONE_TEX_MARGIN_DEG;
        float snapPaddedH = snapHeightDeg + sMargin;
        float snapTopMargin = sMargin * 0.5f;
        float renderPaddedH = (renderLayout->texMarginV > 0.001f && renderLayout->texMarginV < 0.45f)
                ? (renderLayout->heightDeg / (1.0f - 2.0f * renderLayout->texMarginV))
                : (renderLayout->heightDeg + OVERLAY_ZONE_TEX_MARGIN_DEG);
        float renderTopMargin = renderPaddedH * renderLayout->texMarginV;
        float renderMargin = renderTopMargin * 2.0f;
        if (fabsf(renderPaddedH - snapPaddedH) > 1e-3f
                || fabsf(renderTopMargin - snapTopMargin) > 1e-3f) {
            float scaleRatio = ((effPos == DANMAKU_POS_ABOVE || effPos == DANMAKU_POS_BELOW)
                    && sMargin > 1e-4f && renderMargin > 1e-4f)
                    ? (renderMargin / sMargin) : 1.0f;
            float itemHDeg = (*ioH) * snapPaddedH * scaleRatio;
            float yFromTopDeg = ((*ioY) * snapPaddedH - snapTopMargin) * scaleRatio;
            float newYDeg;
            if (it->mode == DANMAKU_MODE_BOTTOM) {
                float distFromBotDeg = (snapHeightDeg - (((*ioY) * snapPaddedH - snapTopMargin)
                        + (*ioH) * snapPaddedH)) * scaleRatio;
                newYDeg = renderTopMargin + renderLayout->heightDeg - distFromBotDeg - itemHDeg;
            }
            else {
                newYDeg = renderTopMargin + yFromTopDeg;
            }
            float newH = clampf(itemHDeg / renderPaddedH, 0.01f, 0.98f);
            float newY = clampf(newYDeg / renderPaddedH, 0.0f, 1.0f - newH);
            *ioH = newH;
            *ioY = newY;
        }
    }

    if (snapWidthDeg > 1.0f && renderLayout->widthDeg > 1.0f
            && fabsf(renderLayout->widthDeg - snapWidthDeg) > 0.05f) {
        float newW = clampf(((*ioW) * snapWidthDeg) / renderLayout->widthDeg, 0.01f, 0.96f);
        if (it->mode != DANMAKU_MODE_SCROLL) {
            *ioX = clampf(0.5f * (1.0f - newW), 0.0f, 1.0f - newW);
        }
        *ioW = newW;
    }
    return 1;
}

int danmakuPipelineStepFrame(DanmakuFramePipeline* pipe,
                             const DanmakuUploadSlotEvent* uploads, int uploadCount,
                             const DanmakuSnapshotInput* snapshot,
                             int64_t frameMonoNs, float dtSec,
                             DanmakuGpuInstance* outInst, int maxOut,
                             int* outAnyParallax) {
    if (outAnyParallax != NULL) {
        *outAnyParallax = 0;
    }
    if (pipe == NULL) {
        return 0;
    }

    if (uploads != NULL && uploadCount > 0) {
        for (int i = 0; i < uploadCount; i++) {
            if (uploads[i].isClear) {
                danmakuSlotTableClear(&pipe->slotTable);
            }
            else {
                danmakuSlotTableMarkUploaded(&pipe->slotTable,
                                             uploads[i].slotIndex, uploads[i].slotGen);
            }
        }
    }

    if (snapshot != NULL && snapshot->hasSnapshot) {
        float prevFar = pipe->currentDepth.farPhiDeg;
        float prevMid = pipe->currentDepth.midPhiDeg;
        float prevNear = pipe->currentDepth.nearPhiDeg;

        pipe->enabled = snapshot->enabled ? 1 : 0;
        pipe->paused = snapshot->paused ? 1 : 0;
        pipe->hasLayoutMeta = snapshot->hasLayoutMeta ? 1 : 0;
        pipe->layoutEffectivePos = snapshot->layoutEffectivePos;
        pipe->layoutWidthDeg = snapshot->layoutWidthDeg;
        pipe->layoutHeightDeg = snapshot->layoutHeightDeg;
        pipe->layoutTexMarginDeg = snapshot->layoutTexMarginDeg;
        int count = snapshot->itemCount;
        if (count < 0) count = 0;
        if (count > DANMAKU_MAX_ITEMS) count = DANMAKU_MAX_ITEMS;
        if (count > 0 && snapshot->items != NULL) {
            pipe->itemCount = count;
            memcpy(pipe->items, snapshot->items, (size_t)count * sizeof(DanmakuNativeItem));
        }
        else {
            pipe->itemCount = 0;
        }

        danmakuClockSetAnchor(&pipe->clockTracker, snapshot->anchorTimelineMs,
                              snapshot->anchorMonoNs, pipe->paused, snapshot->clockReset);
        pipe->currentDepth = snapshot->nextDepth;

        if (snapshot->animateDepth && pipe->itemCount > 0) {
            pipe->depthAnimActive = 1;
            pipe->depthAnimElapsedS = 0.0f;
            for (int i = 0; i < pipe->itemCount; i++) {
                float from = pipe->items[i].layerBand == DANMAKU_LAYER_NEAR ? prevNear
                        : (pipe->items[i].layerBand == DANMAKU_LAYER_MID ? prevMid : prevFar);
                pipe->items[i].animFromPhi = from;
                pipe->items[i].animToPhi = overlayPhiForBand(&pipe->currentDepth,
                                                             pipe->items[i].layerBand);
            }
        }
        else {
            pipe->depthAnimActive = 0;
            pipe->depthAnimElapsedS = 0.0f;
        }
    }
    else if (snapshot != NULL) {
        pipe->currentDepth = snapshot->nextDepth;
    }

    if (!pipe->enabled || pipe->itemCount <= 0 || outInst == NULL || maxOut <= 0) {
        return 0;
    }

    float clockSec = danmakuClockSample(&pipe->clockTracker, frameMonoNs, dtSec);

    float animT = 1.0f;
    if (pipe->depthAnimActive) {
        pipe->depthAnimElapsedS += (dtSec > 0.0f ? dtSec : 0.0f);
        if (pipe->depthAnimElapsedS >= OVERLAY_DEPTH_ANIM_S) {
            pipe->depthAnimActive = 0;
            animT = 1.0f;
        }
        else {
            float t = pipe->depthAnimElapsedS / OVERLAY_DEPTH_ANIM_S;
            float u = 1.0f - t;
            animT = 1.0f - u * u * u;
        }
    }

    int cap = maxOut < DANMAKU_MAX_ITEMS ? maxOut : DANMAKU_MAX_ITEMS;
    int visible = 0;
    int anyParallax = 0;
    float midPhi = pipe->currentDepth.midPhiDeg;
    for (int i = 0; i < pipe->itemCount && visible < cap; i++) {
        const DanmakuNativeItem* it = &pipe->items[i];
        if (!danmakuSlotTableIsReady(&pipe->slotTable, it->slotIndex, it->slotGen)) {
            continue;
        }
        float elapsed = clockSec - it->spawnTimeSec;
        if (elapsed < -0.05f || (it->durationSec > 0.0f && elapsed > it->durationSec)) {
            continue;
        }
        if (elapsed < 0.0f) {
            elapsed = 0.0f;
        }

        float x = it->x0 + it->velXPerSec * elapsed;
        float y = it->y0;
        float w = it->w;
        float h = it->h;
        if (pipe->hasLayoutMeta && snapshot != NULL && snapshot->renderLayout != NULL) {
            if (!overlayRemapDanmakuItemToLayout(it, pipe->layoutEffectivePos,
                                                 pipe->layoutWidthDeg, pipe->layoutHeightDeg,
                                                 pipe->layoutTexMarginDeg, snapshot->renderLayout,
                                                 &x, &y, &w, &h)) {
                continue;
            }
        }
        // SURROUND content x is world azimuth; the band compresses azimuth spacing (glyphs keep
        // their true width), so an item can still reach into the window up to ~1.5 widths past
        // its modelled edge. overlaySurroundRemapInstances culls exactly in band space.
        float cullMargin = (pipe->layoutEffectivePos == DANMAKU_POS_SURROUND) ? (0.05f + 1.5f * w) : 0.05f;
        if (x + w < -cullMargin || x > 1.0f + cullMargin) {
            continue;
        }

        float alpha = it->baseAlpha;
        if (it->fadeSec > 0.001f && it->durationSec > 0.0f) {
            float fadeIn = clampf(elapsed / it->fadeSec, 0.0f, 1.0f);
            float fadeOut = clampf((it->durationSec - elapsed) / it->fadeSec, 0.0f, 1.0f);
            alpha *= (fadeIn < fadeOut ? fadeIn : fadeOut);
        }
        if (alpha <= 0.004f) {
            continue;
        }

        float phi = it->fixedPhiDeg;
        if (pipe->depthAnimActive) {
            phi = it->animFromPhi + (it->animToPhi - it->animFromPhi) * animT;
        }
        if (phi > pipe->currentDepth.maxPhiDeg) {
            phi = pipe->currentDepth.maxPhiDeg;
        }
        if (phi < 0.0f) {
            phi = 0.0f;
        }
        // Layers are placed at real midDistM (midPhiDeg): need 2 eyes whenever any item
        // deviates from the mid plane (or when legacy flat placement has phi > 0).
        if (fabsf(phi - midPhi) > 0.002f) {
            anyParallax = 1;
        }

        DanmakuGpuInstance* dst = &outInst[visible++];
        dst->rect[0] = x;
        dst->rect[1] = y;
        dst->rect[2] = w;
        dst->rect[3] = h;
        dst->uv[0] = it->u0;
        dst->uv[1] = it->v0;
        dst->uv[2] = it->du;
        dst->uv[3] = it->dv;
        dst->colorAlpha[0] = it->r;
        dst->colorAlpha[1] = it->g;
        dst->colorAlpha[2] = it->b;
        dst->colorAlpha[3] = alpha;
        dst->phiDeg = phi;
        dst->slot = it->slotIndex;
        dst->gen = it->slotGen;
    }

    if (outAnyParallax != NULL) {
        *outAnyParallax = anyParallax;
    }
    return visible;
}

int overlayApplyLayerBudgetWithPriority(const int* slotKinds, const int* slotPriority,
                                        int count, int maxLayers, int* keepOut) {
    if (slotKinds == NULL || keepOut == NULL || count <= 0) {
        return 0;
    }
    int limit = maxLayers;
    if (limit <= 0 || limit > OVERLAY_HARD_MAX_LAYERS) {
        limit = OVERLAY_HARD_MAX_LAYERS;
    }
    for (int i = 0; i < count; i++) {
        keepOut[i] = 1;
    }
    int kept = count;
    if (kept <= limit) {
        return kept;
    }
    static const int DROP_ORDER[] = {
        OVERLAY_SLOT_EXTRA_OUTLINE,
        OVERLAY_SLOT_EXTRA_SCREEN,
        OVERLAY_SLOT_TOAST,
        OVERLAY_SLOT_IMMERSIVE_DIM,
        OVERLAY_SLOT_GROUND_GLOW,
        OVERLAY_SLOT_GROUND_GRID,
        OVERLAY_SLOT_MODELS,
        OVERLAY_SLOT_STATS,
        OVERLAY_SLOT_COG_HOVER,
        OVERLAY_SLOT_COG_BUTTON,
        OVERLAY_SLOT_COG_CLOCK,
        OVERLAY_SLOT_DANMAKU_SHADOW,
        OVERLAY_SLOT_DANMAKU,
        OVERLAY_SLOT_SUBTITLE,
        OVERLAY_SLOT_STICK_BADGE
        // Never OVERLAY_SLOT_MODELS_POINTER: the ray and its dot are in it,
        // and as their own quads (OVERLAY_SLOT_OTHER) they are never dropped
        // either. Nothing it could give way to costs fewer layers: it is one,
        // the quads are two, and only the pass that drew them into it knew to
        // leave them out of the list, so dropping it would leave no ray.
    };
    const int numStages = (int)(sizeof(DROP_ORDER) / sizeof(DROP_ORDER[0]));
    for (int s = 0; s < numStages && kept > limit; s++) {
        int kind = DROP_ORDER[s];
        if (kind == OVERLAY_SLOT_DANMAKU) {
            for (int i = count - 1; i >= 0; i--) {
                if (keepOut[i] && slotKinds[i] == kind) {
                    keepOut[i] = 0;
                    kept--;
                }
            }
        }
        else if (kind == OVERLAY_SLOT_EXTRA_SCREEN && slotPriority != NULL) {
            // Trim extra screens strictly by gaze priority (largest rank value dropped first),
            // independent of back-to-front draw order in slotKinds[].
            while (kept > limit) {
                int worstIdx = -1;
                int worstPrio = -1;
                for (int i = 0; i < count; i++) {
                    if (keepOut[i] && slotKinds[i] == OVERLAY_SLOT_EXTRA_SCREEN) {
                        if (worstIdx < 0 || slotPriority[i] >= worstPrio) {
                            worstPrio = slotPriority[i];
                            worstIdx = i;
                        }
                    }
                }
                if (worstIdx < 0) {
                    break;
                }
                keepOut[worstIdx] = 0;
                kept--;
            }
        }
        else {
            for (int i = count - 1; i >= 0 && kept > limit; i--) {
                if (keepOut[i] && slotKinds[i] == kind) {
                    keepOut[i] = 0;
                    kept--;
                }
            }
        }
    }
    return kept;
}

int overlayApplyLayerBudget(const int* slotKinds, int count, int maxLayers, int* keepOut) {
    return overlayApplyLayerBudgetWithPriority(slotKinds, NULL, count, maxLayers, keepOut);
}

int overlayKeepSphereAlone(const int* slotKinds, int count, int sphereFrom, int sphereTo,
                           int* keepOut) {
    if (slotKinds == NULL || keepOut == NULL || count <= 0) {
        return 0;
    }
    int kept = 0;
    for (int i = 0; i < count; i++) {
        int keep = i >= sphereFrom && i < sphereTo
                && slotKinds[i] != OVERLAY_SLOT_IMMERSIVE_DIM;
        keepOut[i] = keep ? 1 : 0;
        kept += keepOut[i];
    }
    return kept;
}

int overlaySessionIsLocalFile(int sessionKind) {
    return sessionKind == SESSION_KIND_LOCAL_FILE ? 1 : 0;
}

int overlaySessionHasPalette(int sessionKind) {
    return (sessionKind == SESSION_KIND_LOCAL_FILE
            || sessionKind == SESSION_KIND_DREAMA_HOST) ? 1 : 0;
}

int overlaySessionHasLegacyBar(int sessionKind) {
    return sessionKind == SESSION_KIND_MOONLIGHT ? 1 : 0;
}

int overlayShowRoomLayer(int roomOn, int roomRendered, int roomViewsValid, int passthrough) {
    return (roomOn && roomRendered && roomViewsValid && !passthrough) ? 1 : 0;
}

int overlayShowGroundRefLayer(int sessionKind, int roomOn, int groundRefVisible,
                              int groundArtReady, int groundSwapchainReady) {
    return (overlaySessionHasPalette(sessionKind) && !roomOn && groundRefVisible
            && groundArtReady && groundSwapchainReady) ? 1 : 0;
}

int overlayShowStatsLayer(int overlayHasContent, int overlayVisible, int overlaySwapchainReady) {
    return (overlayHasContent && overlayVisible && overlaySwapchainReady) ? 1 : 0;
}

int overlayShowHandleBar(int sessionKind, int barArea, int roomOn) {
    return (barArea && !roomOn
            && (overlaySessionHasLegacyBar(sessionKind)
                || sessionKind == SESSION_KIND_DREAMA_HOST)) ? 1 : 0;
}

int overlayShowHandleCorner(int sessionKind, int barArea, int screenAdjustActive,
                            int hoverCorner, int cornerSidePositive) {
    return (!barArea && !(overlaySessionHasPalette(sessionKind) && screenAdjustActive)
            && hoverCorner && cornerSidePositive) ? 1 : 0;
}

int overlayShowModelLayer(int modelsShowing, int modelRendered, int passthrough) {
    return (modelsShowing && modelRendered && !passthrough) ? 1 : 0;
}

int overlayShowStickBadgeLayer(int sessionKind, int visible, int artReady,
                               float alpha, int swapchainReady) {
    return (overlaySessionHasPalette(sessionKind) && visible && artReady
            && alpha > 0.001f && swapchainReady) ? 1 : 0;
}

static void flatFramePush(OverlayFlatFrameResult* out, int layerId, int slotKind) {
    if (out->rawCount >= OVERLAY_FRAME_MAX_LAYERS) {
        return;
    }
    int idx = out->rawCount++;
    out->rawLayerId[idx] = layerId;
    out->rawSlotKind[idx] = slotKind;
    out->rawLayerMask |= (1u << (unsigned)layerId);
}

int overlayAssembleFlatFrame(const OverlayFlatFrameInput* in, OverlayFlatFrameResult* out) {
    if (in == NULL || out == NULL) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    int isLocalFile = overlaySessionIsLocalFile(in->sessionKind);
    int hasPal = overlaySessionHasPalette(in->sessionKind);
    int hasLegacyBar = overlaySessionHasLegacyBar(in->sessionKind);

    // 1. Background layers (xr_layers.c: addRoomLayer, addDimmerLayer, addGroundRefLayer, addGlowLayer)
    if (!in->splashUp) {
        if (overlayShowRoomLayer(in->roomOn, in->roomRendered, in->roomViewsValid,
                                 in->passthrough)) {
            flatFramePush(out, OVERLAY_LAYER_ROOM, OVERLAY_SLOT_OTHER);
        }
        if (paletteShowDimmerLayer(hasPal, in->roomOn, in->passthrough,
                                   in->passthroughDim, in->dimmerArtReady)
                && in->dimmerSwapchainReady) {
            flatFramePush(out, OVERLAY_LAYER_DIMMER, OVERLAY_SLOT_OTHER);
        }
        if (overlayShowGroundRefLayer(in->sessionKind, in->roomOn, in->groundRefVisible,
                                      in->groundArtReady, in->groundSwapchainReady)) {
            if (in->groundShowGrid) {
                flatFramePush(out, OVERLAY_LAYER_GROUND_GRID, OVERLAY_SLOT_GROUND_GRID);
            }
            if (in->groundShowLineAndGlow) {
                flatFramePush(out, OVERLAY_LAYER_GROUND_GLOW, OVERLAY_SLOT_GROUND_GLOW);
            }
        }
        if (!in->pictureHidden && in->glowOn && in->glowRendered
                && in->everRendered && in->shouldRender) {
            flatFramePush(out, OVERLAY_LAYER_GLOW, OVERLAY_SLOT_OTHER);
        }
    }

    // 2. Picture, overlays, chrome, palette/strip, models, badge & pointer (xr_layers.c order)
    if (!in->splashUp && in->everRendered && in->shouldRender) {
        if (!in->pictureHidden) {
            if (in->swapchainHasFrame) {
                int eyes = in->videoEyes >= 2 ? 2 : 1;
                flatFramePush(out, OVERLAY_LAYER_VIDEO_L, OVERLAY_SLOT_OTHER);
                if (eyes >= 2) {
                    flatFramePush(out, OVERLAY_LAYER_VIDEO_R, OVERLAY_SLOT_OTHER);
                }
            }
            if (isLocalFile && in->danmakuReady) {
                if (in->danmakuShadow) {
                    flatFramePush(out, OVERLAY_LAYER_DANMAKU_SHADOW, OVERLAY_SLOT_DANMAKU_SHADOW);
                }
                int dmEyes = in->danmakuEyes;
                if (dmEyes > 2) dmEyes = 2;
                for (int e = 0; e < dmEyes; e++) {
                    flatFramePush(out, OVERLAY_LAYER_DANMAKU_0 + e, OVERLAY_SLOT_DANMAKU);
                }
            }
        }
        if (isLocalFile && in->subtitleVisible && in->subtitleReady) {
            flatFramePush(out, OVERLAY_LAYER_SUBTITLE, OVERLAY_SLOT_SUBTITLE);
        }
        if (overlayShowStatsLayer(in->overlayHasContent, in->overlayVisible,
                                  in->overlaySwapchainReady)) {
            flatFramePush(out, OVERLAY_LAYER_STATS, OVERLAY_SLOT_STATS);
        }
        if (screenShowTransportLayerForSession(in->sessionKind,
                                               in->screenAdjustActive || in->dmZoneDragActive,
                                               in->transportWanted, in->barArea,
                                               in->transportHasContent)
                && in->transportSwapchainReady) {
            flatFramePush(out, OVERLAY_LAYER_TRANSPORT, OVERLAY_SLOT_OTHER);
        }
        int isBar = overlayShowHandleBar(in->sessionKind, in->barArea, in->roomOn);
        int isCorner = overlayShowHandleCorner(in->sessionKind, in->barArea,
                                               in->screenAdjustActive, in->hoverCorner,
                                               in->cornerSidePositive);
        if (in->handleArtReady && (isBar || isCorner)) {
            flatFramePush(out, OVERLAY_LAYER_HANDLE, OVERLAY_SLOT_OTHER);
        }
        if (hasLegacyBar) {
            if (in->legacyCogButton) {
                flatFramePush(out, OVERLAY_LAYER_COG_BUTTON, OVERLAY_SLOT_COG_BUTTON);
            }
            int others = in->legacyBarOtherButtons;
            if (others < 0) others = 0;
            if (others > 7) others = 7;
            for (int b = 0; b < others; b++) {
                flatFramePush(out, OVERLAY_LAYER_BAR_BUTTON, OVERLAY_SLOT_OTHER);
            }
            if (in->cogOpen) {
                flatFramePush(out, OVERLAY_LAYER_COG_PANEL, OVERLAY_SLOT_OTHER);
                if (in->cogClock) {
                    flatFramePush(out, OVERLAY_LAYER_COG_CLOCK, OVERLAY_SLOT_COG_CLOCK);
                }
                if (in->cogHover) {
                    flatFramePush(out, OVERLAY_LAYER_COG_HOVER, OVERLAY_SLOT_COG_HOVER);
                }
            }
        }
        if (in->handHintVisible) {
            flatFramePush(out, OVERLAY_LAYER_HAND_HINT, OVERLAY_SLOT_OTHER);
            if (in->handHintHover) {
                flatFramePush(out, OVERLAY_LAYER_HAND_HINT_MARK, OVERLAY_SLOT_COG_HOVER);
            }
        }
        int paletteUp = (paletteShowLayer(hasPal, in->paletteVisible, in->paletteArtReady,
                                          in->paletteAlpha)
                && in->paletteSwapchainReady) ? 1 : 0;
        if (paletteUp) {
            flatFramePush(out, OVERLAY_LAYER_PALETTE, OVERLAY_SLOT_OTHER);
        }
        if (hasPal && paletteShowDock(paletteUp, in->dockArtReady, in->dockSwapchainReady)) {
            flatFramePush(out, OVERLAY_LAYER_DOCK, OVERLAY_SLOT_OTHER);
        }
        if (overlayShowModelLayer(in->modelsShowing, in->modelRendered, in->passthrough)) {
            int carryPtr = in->modelImagePointer ? 1 : 0;
            int before = out->rawCount;
            flatFramePush(out, OVERLAY_LAYER_MODELS,
                          carryPtr ? OVERLAY_SLOT_MODELS_POINTER : OVERLAY_SLOT_MODELS);
            out->modelsUp = out->rawCount > before ? 1 : 0;
            out->modelsCarryPointer = out->modelsUp ? carryPtr : 0;
        }
        if (overlayShowStickBadgeLayer(in->sessionKind, in->stickBadgeVisible,
                                       in->stickBadgeArtReady, in->stickBadgeAlpha,
                                       in->stickBadgeSwapchainReady)) {
            flatFramePush(out, OVERLAY_LAYER_STICK_BADGE, OVERLAY_SLOT_STICK_BADGE);
        }
        if (!pointerInModels(out->modelsUp, out->modelsCarryPointer)) {
            if (in->pointerBeam) {
                flatFramePush(out, OVERLAY_LAYER_POINTER_BEAM, OVERLAY_SLOT_OTHER);
            }
            if (in->pointerDot) {
                flatFramePush(out, OVERLAY_LAYER_POINTER_DOT, OVERLAY_SLOT_OTHER);
            }
        }
    }

    // 3. Toast / screen-adjust readout (flat mode: pointerModelsOverToast(0) == 0 -> over models)
    {
        int anyReadout = in->screenAdjustActive || in->dmZoneDragActive;
        int readoutUp = screenShowReadoutLayer(hasPal, anyReadout, in->toastArtReady,
                                               in->toastDrawnKind);
        if (readoutUp) {
            if (in->toastFadeLevel > 0.0f) {
                flatFramePush(out, OVERLAY_LAYER_TOAST, OVERLAY_SLOT_TOAST);
            }
        }
        else {
            int noticeShown = screenShowNoticeToastLayer(hasPal, anyReadout, in->toastArtReady,
                                                         in->toastDrawnKind, in->noticeShowing,
                                                         in->noticeMatch);
            int toastVisible = (in->toastFadeLevel > 0.0f && in->toastArtReady
                    && in->toastDrawnKind != TOAST_SCREEN_READOUT
                    && in->toastDrawnKind != TOAST_DMZONE_READOUT
                    && (noticeShown || !in->noticeShowing)) ? 1 : 0;
            if (toastVisible) {
                flatFramePush(out, OVERLAY_LAYER_TOAST, OVERLAY_SLOT_TOAST);
            }
        }
    }

    // 4. Enforce hard <= 16 composition layer budget with the production drop ladder
    int effectiveLimit = in->maxLayerCount;
    if (effectiveLimit <= 0 || effectiveLimit > OVERLAY_HARD_MAX_LAYERS) {
        effectiveLimit = OVERLAY_HARD_MAX_LAYERS;
    }
    out->keptCount = overlayApplyLayerBudget(out->rawSlotKind, out->rawCount,
                                             effectiveLimit, out->keep);
    for (int i = 0; i < out->rawCount; i++) {
        if (out->keep[i]) {
            out->keptLayerMask |= (1u << (unsigned)out->rawLayerId[i]);
        }
    }
    return out->keptCount;
}

static float median3f(float a, float b, float c) {
    if (a > b) { float t = a; a = b; b = t; }
    if (b > c) { float t = b; b = c; c = t; }
    if (a > b) { float t = a; a = b; b = t; }
    return b;
}

void subtitleDepthReset(SubtitleDepthTracker* t) {
    if (t == NULL) return;
    memset(t, 0, sizeof(*t));
}

// §6.11 & §6.13: Subtitles stay strictly decoupled from danmaku float % — always sitting
// cleanly at content + 0.10 deg (2D = 0.10 deg, SBS/OU = 0.35 deg, AI-3D = 3-map median + 0.10 deg)
// clamped by the comfort ceiling at screen distance D.
float subtitleDepthStep(SubtitleDepthTracker* t, uint32_t cueId,
                        int stereoActive, int stereoSourceFormat,
                        float measuredSubPhiDeg, uint32_t depthSeq,
                        int floatAuto, int floatAutoOffsetSteps, int floatFixedSteps,
                        float screenDistM, int userFloatChanged, float dtSec,
                        float* outFarPhiDeg, float* outPopOutM) {
    (void)floatAuto;
    (void)floatAutoOffsetSteps;
    (void)floatFixedSteps;
    (void)userFloatChanged;

    float d = screenDistM > 0.25f ? screenDistM : 3.0f;
    float maxPhi = overlayMaxPhiAtDistDeg(d);
    float rawContent = overlayResolveContentPhi(stereoActive, stereoSourceFormat, measuredSubPhiDeg);

    if (t == NULL) {
        float farPhi = clampf(rawContent + SUBTITLE_AUTO_MARGIN_PHI_DEG, 0.0f, maxPhi);
        float farDist = overlayDisparityToDistM(farPhi, d);
        float pop = d - farDist;
        if (pop < 0.0f) pop = 0.0f;
        if (outFarPhiDeg != NULL) *outFarPhiDeg = farPhi;
        if (outPopOutM != NULL) *outPopOutM = pop;
        return farDist;
    }

    int isNewCue = !t->initialized || cueId != t->lastCueId;
    int isAi3d = (stereoActive && stereoSourceFormat == STEREO_SRC_AUTO) ? 1 : 0;
    int hasFreshDepth = (depthSeq != t->lastDepthSeq);
    if (isNewCue) {
        t->initialized = 1;
        t->lastCueId = cueId;
        t->lastDepthSeq = depthSeq;
        t->samples[0] = rawContent;
        t->animActive = 0;
        t->animAllowRetreat = 0;
        t->animElapsedS = 0.0f;
        if (isAi3d) {
            t->sampleCount = 1;
            t->latchedContentPhiDeg = 0.0f;
        }
        else {
            t->sampleCount = 3;
            t->latchedContentPhiDeg = rawContent;
        }
    }
    else if (t->sampleCount < 3) {
        if (hasFreshDepth) {
            t->lastDepthSeq = depthSeq;
            t->samples[t->sampleCount++] = rawContent;
            if (t->sampleCount == 2) {
                float m2 = t->samples[0] < t->samples[1] ? t->samples[0] : t->samples[1];
                if (m2 > t->latchedContentPhiDeg) {
                    t->latchedContentPhiDeg = m2;
                }
            }
            else {
                float m3 = median3f(t->samples[0], t->samples[1], t->samples[2]);
                if (m3 > t->latchedContentPhiDeg) {
                    t->latchedContentPhiDeg = m3;
                }
            }
        }
    }
    else if (hasFreshDepth) {
        t->lastDepthSeq = depthSeq;
        if (rawContent > t->latchedContentPhiDeg) {
            t->latchedContentPhiDeg = rawContent;
        }
    }

    float targetFarPhi = clampf(t->latchedContentPhiDeg + SUBTITLE_AUTO_MARGIN_PHI_DEG, 0.0f, maxPhi);

    if (isNewCue) {
        t->currentFarPhiDeg = targetFarPhi;
    }
    else if (targetFarPhi > t->currentFarPhiDeg + 1e-4f) {
        if (!t->animActive || targetFarPhi > t->animToPhiDeg + 1e-4f) {
            t->animFromPhiDeg = t->currentFarPhiDeg;
            t->animToPhiDeg = targetFarPhi;
            t->animActive = 1;
            t->animAllowRetreat = 0;
            t->animElapsedS = 0.0f;
        }
    }

    if (!isNewCue && t->animActive) {
        if (targetFarPhi > t->animToPhiDeg) {
            t->animToPhiDeg = targetFarPhi;
        }
        if (t->animToPhiDeg > maxPhi) {
            t->animToPhiDeg = maxPhi;
        }
        t->animElapsedS += (dtSec > 0.0f ? dtSec : 0.0f);
        if (t->animElapsedS >= OVERLAY_DEPTH_ANIM_S) {
            t->animActive = 0;
            t->animAllowRetreat = 0;
            t->currentFarPhiDeg = t->animToPhiDeg;
        }
        else {
            float u = 1.0f - (t->animElapsedS / OVERLAY_DEPTH_ANIM_S);
            float ease = 1.0f - u * u * u;
            t->currentFarPhiDeg = t->animFromPhiDeg
                    + (t->animToPhiDeg - t->animFromPhiDeg) * ease;
        }
    }

    if (t->currentFarPhiDeg < 0.0f) {
        t->currentFarPhiDeg = 0.0f;
    }
    if (t->currentFarPhiDeg > maxPhi) {
        t->currentFarPhiDeg = maxPhi;
    }

    float farDistM = overlayDisparityToDistM(t->currentFarPhiDeg, d);
    float popOutM = d - farDistM;
    if (popOutM < 0.0f) {
        popOutM = 0.0f;
    }
    if (outFarPhiDeg != NULL) *outFarPhiDeg = t->currentFarPhiDeg;
    if (outPopOutM != NULL) *outPopOutM = popOutM;
    return farDistM;
}

void subtitleAvoidanceReset(SubtitleAvoidanceState* s) {
    if (s == NULL) return;
    memset(s, 0, sizeof(*s));
}

#define SUBTITLE_FLOOR_DEADBAND_DEG 2.5f
#define SUBTITLE_FLOOR_HYST_DEG 1.0f

void overlayStepSubtitlePlacement(SubtitleAvoidanceState* avoid,
                                  float screenFovDeg, float screenVFovDeg,
                                  float screenCenterElevDeg,
                                  float userPosDeg, float boxHeightDeg,
                                  int occluderActive, float occluderTopElevDeg,
                                  float occluderBotElevDeg, int occluderHorizOverlap,
                                  float dtSec,
                                  float* outVTopFrac, float* outVBotFrac,
                                  float* outEffectivePosDeg) {
    (void)screenFovDeg;
    float vFov = screenVFovDeg > 2.0f ? screenVFovDeg : 28.0f;
    float boxH = clampf(boxHeightDeg, 1.0f, vFov);
    float posDeg = clampf(userPosDeg, 0.1f, 30.0f);

    float rawScreenBotElev = screenCenterElevDeg - vFov * 0.5f;
    float maxEffPos = vFov - boxH;
    if (maxEffPos < 0.0f) {
        maxEffPos = 0.0f;
    }

    float stableScreenBotElev = rawScreenBotElev;
    float floorLiftDeg = 0.0f;
    if (avoid != NULL) {
        int firstInit = !avoid->floorInitialized;
        if (firstInit) {
            avoid->floorInitialized = 1;
            avoid->stableScreenBotElevDeg = rawScreenBotElev;
        }
        else if (fabsf(rawScreenBotElev - avoid->stableScreenBotElevDeg)
                 > SUBTITLE_FLOOR_DEADBAND_DEG) {
            avoid->stableScreenBotElevDeg = rawScreenBotElev;
        }
        stableScreenBotElev = avoid->stableScreenBotElevDeg;

        float naturalBotElev = stableScreenBotElev + posDeg;
        if (!avoid->floorClamped) {
            if (naturalBotElev < SUBTITLE_MIN_ELEV_DEG) {
                avoid->floorClamped = 1;
            }
        }
        else {
            if (naturalBotElev > SUBTITLE_MIN_ELEV_DEG + SUBTITLE_FLOOR_HYST_DEG) {
                avoid->floorClamped = 0;
            }
        }

        float targetFloorLift = 0.0f;
        if (avoid->floorClamped && naturalBotElev < SUBTITLE_MIN_ELEV_DEG) {
            targetFloorLift = SUBTITLE_MIN_ELEV_DEG - naturalBotElev;
        }
        // Regression fix: never let the -16 deg comfort floor hoist inside-screen subtitles
        // into the middle of a lowered screen (cap floor lift to the lower 25% of vFov).
        float maxFloorEffPos = vFov * 0.25f;
        if (maxFloorEffPos > maxEffPos) {
            maxFloorEffPos = maxEffPos;
        }
        if (posDeg + targetFloorLift > maxFloorEffPos) {
            targetFloorLift = maxFloorEffPos - posDeg;
            if (targetFloorLift < 0.0f) targetFloorLift = 0.0f;
        }

        if (firstInit) {
            avoid->currentFloorLiftDeg = targetFloorLift;
            avoid->floorAnimFromDeg = targetFloorLift;
            avoid->floorAnimToDeg = targetFloorLift;
            avoid->floorAnimActive = 0;
            avoid->floorAnimElapsedS = 0.0f;
        }
        else {
            if (fabsf(targetFloorLift - avoid->floorAnimToDeg) > 0.05f) {
                avoid->floorAnimFromDeg = avoid->currentFloorLiftDeg;
                avoid->floorAnimToDeg = targetFloorLift;
                avoid->floorAnimActive = 1;
                avoid->floorAnimElapsedS = 0.0f;
            }
            if (avoid->floorAnimActive) {
                avoid->floorAnimElapsedS += (dtSec > 0.0f ? dtSec : 0.0f);
                if (avoid->floorAnimElapsedS >= OVERLAY_DEPTH_ANIM_S) {
                    avoid->floorAnimActive = 0;
                    avoid->currentFloorLiftDeg = avoid->floorAnimToDeg;
                }
                else {
                    float u = 1.0f - (avoid->floorAnimElapsedS / OVERLAY_DEPTH_ANIM_S);
                    float ease = 1.0f - u * u * u;
                    avoid->currentFloorLiftDeg = avoid->floorAnimFromDeg
                            + (avoid->floorAnimToDeg - avoid->floorAnimFromDeg) * ease;
                }
            }
        }
        floorLiftDeg = avoid->currentFloorLiftDeg;
    }
    else {
        float naturalBotElev = rawScreenBotElev + posDeg;
        if (naturalBotElev < SUBTITLE_MIN_ELEV_DEG) {
            floorLiftDeg = SUBTITLE_MIN_ELEV_DEG - naturalBotElev;
        }
    }

    float screenBotElev = stableScreenBotElev;
    float screenTopElev = stableScreenBotElev + vFov;
    float maxBotElev = screenTopElev - boxH;
    if (maxBotElev < screenBotElev) {
        maxBotElev = screenBotElev;
    }

    float baseBotElev = screenBotElev + posDeg + floorLiftDeg;
    if (baseBotElev > maxBotElev) {
        baseBotElev = maxBotElev;
    }

    float deltaElev = rawScreenBotElev - stableScreenBotElev;
    float occTopStable = occluderTopElevDeg - deltaElev;
    float occBotStable = occluderBotElevDeg - deltaElev;

    float liftDeg = 0.0f;
    if (avoid != NULL) {
        int wantAvoid = 0;
        if (occluderActive && occluderHorizOverlap) {
            if (!avoid->avoiding) {
                wantAvoid = (occTopStable > baseBotElev
                             && occBotStable < baseBotElev + boxH) ? 1 : 0;
            }
            else {
                wantAvoid = (occTopStable > baseBotElev - SUBTITLE_AVOID_HYST_DEG
                             && occBotStable < baseBotElev + avoid->currentLiftDeg
                                               + boxH + SUBTITLE_AVOID_HYST_DEG) ? 1 : 0;
            }
        }
        avoid->avoiding = wantAvoid;

        float targetLift = 0.0f;
        if (wantAvoid) {
            targetLift = (occTopStable + SUBTITLE_AVOID_MARGIN_DEG) - baseBotElev;
            if (targetLift < 0.0f) targetLift = 0.0f;
            float maxLift = maxBotElev - baseBotElev;
            if (maxLift < 0.0f) maxLift = 0.0f;
            if (targetLift > maxLift) targetLift = maxLift;
        }

        if (fabsf(targetLift - avoid->animToDeg) > 0.05f) {
            avoid->animFromDeg = avoid->currentLiftDeg;
            avoid->animToDeg = targetLift;
            avoid->animActive = 1;
            avoid->animElapsedS = 0.0f;
        }
        if (avoid->animActive) {
            avoid->animElapsedS += (dtSec > 0.0f ? dtSec : 0.0f);
            if (avoid->animElapsedS >= OVERLAY_DEPTH_ANIM_S) {
                avoid->animActive = 0;
                avoid->currentLiftDeg = avoid->animToDeg;
            }
            else {
                float u = 1.0f - (avoid->animElapsedS / OVERLAY_DEPTH_ANIM_S);
                float ease = 1.0f - u * u * u;
                avoid->currentLiftDeg = avoid->animFromDeg
                        + (avoid->animToDeg - avoid->animFromDeg) * ease;
            }
        }
        liftDeg = avoid->currentLiftDeg;
    }

    float effBotElev = baseBotElev + liftDeg;
    if (effBotElev > maxBotElev) {
        effBotElev = maxBotElev;
    }
    float vBot = clampf((screenTopElev - effBotElev) / vFov, 0.05f, 1.0f);
    float vTop = clampf(vBot - (boxH / vFov), 0.0f, vBot - 0.02f);

    if (outVTopFrac != NULL) *outVTopFrac = vTop;
    if (outVBotFrac != NULL) *outVBotFrac = vBot;
    if (outEffectivePosDeg != NULL) *outEffectivePosDeg = effBotElev - screenBotElev;
}

float overlayViewerDistM(XrPosef screenPose, int headLocked, int roomOn, Vec3 headPos) {
    if (headLocked || roomOn) {
        return screenPlacedDistanceFromOrigin(screenPose);
    }
    Vec3 sp = { screenPose.position.x, screenPose.position.y, screenPose.position.z };
    Vec3 off = vecSub(sp, headPos);
    float d = sqrtf(vecDot(off, off));
    if (!isfinite(d)) {
        return SCREEN_DIST_DEFAULT_M;
    }
    return d > SCREEN_VIEW_DIST_MIN_M ? d : SCREEN_VIEW_DIST_MIN_M;
}

void overlayComputeSubtitleScreenContext(XrPosef screenPose, int headLocked, int roomOn,
                                         Vec3 headPos, float screenWidth, float aspect,
                                         float screenRadius, int screenCurved,
                                         float placedDistM,
                                         float* outDistM, float* outCurFovDeg,
                                         float* outVFovDeg, float* outCenterElevDeg,
                                         float* outPitchDeg) {
    // Regression fix for centre-of-screen subtitles:
    // 1. In head-locked mode (viewSpace), screenPose is already head-relative, so NEVER
    //    subtract localSpace headPos from it (which created a bogus negative elevation);
    //    a level centered head-locked screen yields (0, 0), while a tilted one reports its real pitch.
    // 2. In world-locked mode, use canonical placement origin (0, 0, 0) matching danmakuRenderEyes
    //    so standing/sitting taller never shifts screenCenterElevDeg negative and hoists subtitles.
    // 3. Use the picture's exact vertical angle as drawn (overlayPictureVFovDeg, curved too)
    //    instead of linear curFov * aspect.
    float effAspect = aspect > 0.1f ? aspect : (9.0f / 16.0f);
    float dist = placedDistM >= 0.25f ? placedDistM
            : overlayViewerDistM(screenPose, headLocked, roomOn, headPos);
    float curFov = screenFovFromPlacement(screenWidth, dist, screenRadius, screenCurved);
    float vFov = overlayPictureVFovDeg(curFov, effAspect, screenWidth, screenRadius, screenCurved,
                                       dist);
    float centerElev = 0.0f;
    float pitchDeg = 0.0f;
    {
        float sx = screenPose.position.x;
        float sy = screenPose.position.y;
        float sz = screenPose.position.z;
        float horiz = sqrtf(sx * sx + sz * sz);
        if (horiz > 1e-4f || fabsf(sy) > 1e-4f) {
            centerElev = atan2f(sy, horiz) * (180.0f / (float)M_PI);
        }
        pitchDeg = screenPosePitch(screenPose.orientation) * (180.0f / (float)M_PI);
    }
    if (outDistM != NULL) *outDistM = dist;
    if (outCurFovDeg != NULL) *outCurFovDeg = curFov;
    if (outVFovDeg != NULL) *outVFovDeg = vFov;
    if (outCenterElevDeg != NULL) *outCenterElevDeg = centerElev;
    if (outPitchDeg != NULL) *outPitchDeg = pitchDeg;
}

void overlayResolveSubtitleBelowPlacement(const OverlaySubtitlePlacementConfig* cfg,
                                          OverlaySubtitlePlacementLayout* out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (cfg == NULL || cfg->posMode != SUBTITLE_POS_BELOW) {
        return;
    }
    if (!cfg->active && !cfg->visible) {
        return;
    }
    float S = clampf(cfg->screenFovDeg > 1.0f ? cfg->screenFovDeg : 50.0f,
                     SCREEN_DIST_FOV_MIN_DEG, SCREEN_DIST_FOV_MAX_DEG);
    float V = clampf(cfg->screenVFovDeg > 1.0f ? cfg->screenVFovDeg : 28.125f, 1.0f, 170.0f);
    float elev = clampf(cfg->screenCenterElevDeg, -85.0f, 85.0f);
    float pitch = clampf(cfg->screenPitchDeg, -85.0f, 85.0f);
    float d = cfg->screenDistM > 0.25f ? cfg->screenDistM : SCREEN_DIST_DEFAULT_M;

    float picTop = V * 0.5f;
    float picBot = -V * 0.5f;
    float stripScale = overlayStripDistanceScale(d);
    // Exact 0.6 deg gap at 3 m; scales cleanly with distance push while staying >= 0.25 deg
    float gapDeg = OVERLAY_SUBTITLE_BELOW_GAP_DEG * stripScale;
    if (gapDeg < 0.25f) {
        gapDeg = 0.25f;
    }
    // Panel width equals screen width (S deg), aspect 1440:400 -> exact panel angular height
    float panelH = overlayVerticalFovDeg(S, (float)SUBTITLE_TEX_H / (float)SUBTITLE_TEX_W);
    float contentFrac = clampf(cfg->contentHeightFrac > 0.01f ? cfg->contentHeightFrac : 0.38f,
                               0.12f, 1.0f);
    // T1: Stable slot height (2 lines sticky to 3 lines for active track; falls back to contentFrac
    // only when reserveHeightFrac is omitted by legacy callers).
    float slotFrac = cfg->reserveHeightFrac > 0.01f
            ? clampf(cfg->reserveHeightFrac, 0.12f, 1.0f) : contentFrac;
    float contentH = panelH * contentFrac;
    float slotH = panelH * slotFrac;

    // World elevation limits -50 deg below and +55 deg above mapped onto screen's own tilted plane
    float minBotRel = computeScreenPlaneRelLimitDeg(elev, pitch,
                                                    OVERLAY_SUBTITLE_BELOW_MIN_BOT, 0);
    float maxTopRel = computeScreenPlaneRelLimitDeg(elev, pitch,
                                                    OVERLAY_SUBTITLE_ABOVE_MAX_TOP, 1);
    float availBelow = picBot - minBotRel;

    out->gapDeg = gapDeg;
    out->panelHeightDeg = panelH;
    out->contentHeightFrac = contentFrac;
    out->contentHeightDeg = contentH;
    out->slotHeightFrac = slotFrac;
    out->slotHeightDeg = slotH;

    float normalTop = picBot - gapDeg;
    float normalBot = normalTop - slotH;
    int canPlaceBelow = (availBelow >= gapDeg + slotH - 1e-3f) ? 1 : 0;
    float placedTop = normalTop;
    int avoidState = 0;
    float occTop = cfg->belowDanmakuOccTopRelDeg;
    float occBot = cfg->belowDanmakuOccBotRelDeg;
    if (occTop < occBot) {
        float tmp = occTop;
        occTop = occBot;
        occBot = tmp;
    }

    if (canPlaceBelow && cfg->belowDanmakuOccActive) {
        int prevState = cfg->prevBelowDanmakuAvoid;
        float hyst = (prevState != 0) ? OVERLAY_SUBTITLE_BELOW_OCC_HYST_DEG : 0.0f;
        // Test against the NORMAL below slot (never the displaced placement) to avoid flip-flop.
        int overlapsNormal = (occTop > normalBot - gapDeg - hyst
                              && occBot < normalTop + gapDeg + hyst) ? 1 : 0;
        if (overlapsNormal) {
            float underTop = occBot - gapDeg;
            if (underTop > normalTop) {
                underTop = normalTop;
            }
            float underSlotBot = underTop - slotH;
            float underMinRel = fmaxf(minBotRel,
                                      computeScreenPlaneRelLimitDeg(elev, pitch,
                                                                    OVERLAY_SUBTITLE_UNDER_BAND_MIN_BOT,
                                                                    0));
            float minAllowBot = (prevState == 2)
                    ? (underMinRel + OVERLAY_SUBTITLE_BELOW_FALLBACK_HYST_DEG)
                    : (underMinRel - 1e-3f);
            if (underSlotBot >= minAllowBot) {
                placedTop = underTop;
                avoidState = 1;
            }
            else {
                // Under the band would sink past -32 deg: keep the normal slot. The comments
                // crossing the subtitles fade there instead (overlayDanmakuGiveWayStep); the
                // subtitles never go into the picture or above the screen because of danmaku.
                avoidState = 2;
            }
        }
    }

    out->belowDanmakuAvoidState = avoidState;

    if (canPlaceBelow) {
        out->placedBelow = 1;
        out->fallbackAbove = 0;
        out->fallbackInside = 0;
        out->aboveDanmakuAnchored = 0;
        out->contentTopElevDeg = placedTop;
        out->contentBotElevDeg = out->contentTopElevDeg - contentH;
        out->slotBotElevDeg = out->contentTopElevDeg - slotH;
        out->topElevDeg = out->contentTopElevDeg;
        out->botElevDeg = out->topElevDeg - panelH;
        out->belowReserveDeg = cfg->active ? (picBot - out->slotBotElevDeg) : 0.0f;
    }
    else {
        // No room below (-50 deg world limit) -> try ABOVE screen (and above ABOVE danmaku strip
        // if present) within +55 deg world elevation limit (OVERLAY_SUBTITLE_ABOVE_MAX_TOP, T8).
        // Danmaku never sends the subtitles here: a band only moves them under it (see above).
        float anchorBot = cfg->aboveDanmakuActive
                ? (cfg->aboveDanmakuTopElevDeg + gapDeg)
                : (picTop + gapDeg);
        float neededAboveH = slotH > contentH ? slotH : contentH;
        if (anchorBot + neededAboveH <= maxTopRel + 1e-3f) {
            out->placedBelow = 0;
            out->fallbackAbove = 1;
            out->fallbackInside = 0;
            out->aboveDanmakuAnchored = cfg->aboveDanmakuActive ? 1 : 0;
            out->contentBotElevDeg = anchorBot;
            out->contentTopElevDeg = anchorBot + contentH;
            out->slotBotElevDeg = anchorBot;
            // Text in 1440x400 sheet is top-aligned (occupies [0..contentH] from top edge), so
            // anchoring panel top at contentTopElevDeg places visible text bottom at exact anchorBot!
            out->topElevDeg = out->contentTopElevDeg;
            out->botElevDeg = out->topElevDeg - panelH;
            out->belowReserveDeg = 0.0f;
        }
        else {
            // T8: Both below (-50 deg) and above (+55 deg) limits exceeded -> fall back to in-picture
            // bottom, at the user's in-picture position (a band crossing it fades, it does not lift)
            float basePosDeg = (cfg->inPicturePosDeg > 0.1f)
                    ? clampf(cfg->inPicturePosDeg, 1.0f, 12.0f) : 2.0f;
            float inPicPos = basePosDeg * stripScale;
            float inPicBot = picBot + inPicPos;
            float maxInPicBot = picTop - contentH;
            if (inPicBot > maxInPicBot) {
                inPicBot = maxInPicBot;
            }
            if (inPicBot < picBot) {
                inPicBot = picBot;
            }
            out->placedBelow = 0;
            out->fallbackAbove = 0;
            out->fallbackInside = 1;
            out->aboveDanmakuAnchored = 0;
            out->contentBotElevDeg = inPicBot;
            out->contentTopElevDeg = inPicBot + contentH;
            out->slotBotElevDeg = inPicBot;
            out->topElevDeg = out->contentTopElevDeg;
            out->botElevDeg = out->topElevDeg - panelH;
            out->belowReserveDeg = 0.0f;
        }
    }
}

void overlaySubtitleSlotEaseReset(OverlaySubtitleSlotEase* ease) {
    if (ease != NULL) {
        memset(ease, 0, sizeof(*ease));
    }
}

int overlaySubtitleSlotEaseStep(OverlaySubtitleSlotEase* ease, float screenVFovDeg, float dt,
                                OverlaySubtitlePlacementLayout* ioLay) {
    if (ease == NULL || ioLay == NULL) {
        return 0;
    }
    int side = ioLay->placedBelow ? 1 : (ioLay->fallbackAbove ? 2 : 0);
    if (side == 0) {
        overlaySubtitleSlotEaseReset(ease);
        return 0;
    }
    float V = clampf(screenVFovDeg > 1.0f ? screenVFovDeg : 28.125f, 1.0f, 170.0f);
    float picTop = 0.5f * V, picBot = -0.5f * V;
    float target = (side == 1) ? (picBot - ioLay->contentTopElevDeg)
                               : (ioLay->contentBotElevDeg - picTop);
    if (!isfinite(target)) {
        return 0;
    }
    if (!ease->valid || ease->side != side || !isfinite(ease->offsetDeg)) {
        ease->valid = 1;
        ease->side = side;
        ease->offsetDeg = target;
        ease->velDegS = 0.0f;
        return 0;
    }
    float t = (isfinite(dt) && dt > 0.0f) ? fminf(dt, 0.1f) : 0.0f;
    // Critically damped toward target, exact for a target held over the step: 1% left after
    // 6.64 / omega
    float omega = 6.64f / OVERLAY_SUBTITLE_SLOT_EASE_S;
    float e0 = ease->offsetDeg - target;
    float v0 = ease->velDegS;
    float k = expf(-omega * t);
    float e1 = (e0 + (v0 + omega * e0) * t) * k;
    float v1 = (v0 - omega * (v0 + omega * e0) * t) * k;
    if (fabsf(e1) < 0.005f && fabsf(v1) < 0.05f) {
        e1 = 0.0f;
        v1 = 0.0f;
    }
    ease->offsetDeg = target + e1;
    ease->velDegS = v1;
    // The whole panel moves with the drawn offset: below, down as the offset grows; above, up
    float shift = (side == 1) ? -e1 : e1;
    ioLay->topElevDeg += shift;
    ioLay->botElevDeg += shift;
    ioLay->contentTopElevDeg += shift;
    ioLay->contentBotElevDeg += shift;
    ioLay->slotBotElevDeg += shift;
    return e1 != 0.0f ? 1 : 0;
}

void overlayComputeSubtitleFallbackInsideRect(float contentHeightFrac,
                                              int* outOffsetY, int* outExtentH) {
    float frac = clampf(contentHeightFrac > 0.01f ? contentHeightFrac : 0.38f, 0.16f, 1.0f);
    int extentH = (int)roundf(frac * (float)SUBTITLE_TEX_H);
    // Keep extentH >= 80 px so extentH / SUBTITLE_TEX_W >= 0.0556 > 0.05 (overlayVerticalFovDeg guard).
    if (extentH < 80) extentH = 80;
    if (extentH > SUBTITLE_TEX_H) extentH = SUBTITLE_TEX_H;
    // nativeUploadSubtitle flips Android Bitmap top-down into OpenGL ES bottom-up swapchain rows,
    // so the top `extentH` rows of the Bitmap live at GL y = [SUBTITLE_TEX_H - extentH, SUBTITLE_TEX_H).
    int offsetY = SUBTITLE_TEX_H - extentH;
    if (outOffsetY != NULL) *outOffsetY = offsetY;
    if (outExtentH != NULL) *outExtentH = extentH;
}

void overlaySubtitleInsideBox(float curFovDeg, float vFovDeg, float aspect, float screenWidth,
                              float screenRadius, int screenCurved, float screenDistM,
                              int extentH, float userPosDeg, float* outBoxHDeg,
                              float* outEffPosDeg) {
    float a = aspect > 0.1f ? aspect : (9.0f / 16.0f);
    float boxH = overlayPictureVFovDeg(curFovDeg, (float)extentH / (float)SUBTITLE_TEX_W,
                                       screenWidth, screenRadius, screenCurved, screenDistM);
    // C4: the same screen at the reference distance, drawn the same way as vFovDeg is (the flat
    // formula here put the user's position 3..15% low on a curved screen at that distance)
    float refVFov = overlayPictureVFovDeg(screenPhysicalRefFovDeg(curFovDeg, screenDistM), a,
                                          screenWidth, screenRadius, screenCurved,
                                          SCREEN_DIST_DEFAULT_M);
    if (outBoxHDeg != NULL) *outBoxHDeg = boxH;
    if (outEffPosDeg != NULL) {
        *outEffPosDeg = refVFov > 1.0f ? userPosDeg * (vFovDeg / refVFov) : userPosDeg;
    }
}

int overlayComputeSubtitlePlaneSurface(XrPosef screenPose, float screenWidth, float screenHeight,
                                       float screenRadius, int screenCurved, int cylinderSupported,
                                       int roomOn, float screenDistM,
                                       const OverlaySubtitlePlacementLayout* lay,
                                       OverlaySurfaceGeom* out) {
    if (out == NULL || lay == NULL || screenWidth <= 1e-4f || screenHeight <= 1e-4f) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    float d = screenDistM > 0.25f ? screenDistM : SCREEN_DIST_DEFAULT_M;

    float drawnW = screenWidth;
    float drawnH = screenHeight;
    if (screenCurved && screenRadius > 1e-4f) {
        float fit = cylinderFit(screenWidth, screenRadius);
        drawnW = screenWidth * fit;
        drawnH = screenHeight * fit;
    }
    float panelH = drawnW * ((float)SUBTITLE_TEX_H / (float)SUBTITLE_TEX_W);
    if (panelH <= 1e-4f) {
        return 0;
    }

    // Anchor panel in screenPose's exact plane off the actual drawn edge (-drawnH/2 or +drawnH/2)
    // so both flat AND curved screens keep an exact 0.6 deg gap with zero overlap or drift.
    // U1: In BELOW mode the slot NEVER moves above picBottom - gap (pinned palette sits in front).
    float gapRad = degToRad(clampf(lay->gapDeg, 0.05f, 15.0f));
    float contentFrac = clampf(lay->contentHeightFrac > 0.01f ? lay->contentHeightFrac : 0.38f,
                               0.12f, 1.0f);
    float yTopLocal;
    if (lay->placedBelow) {
        // Where it was solved, as eased (contentTopElevDeg: under a manual band, or gliding
        // there), never above the drawn edge less the gap. Before, it was always drawn at the
        // edge, so a subtitle solved under the band was drawn on it (6.8 deg deep at 70 deg)
        float botEdgeRad = atanf(-(drawnH * 0.5f) / d);
        float topRad = fminf(degToRad(clampf(lay->contentTopElevDeg, -82.0f, 82.0f)),
                             botEdgeRad - gapRad);
        topRad = clampf(topRad, degToRad(-82.0f), degToRad(82.0f));
        yTopLocal = d * tanf(topRad);
    }
    else if (lay->fallbackAbove) {
        float yContentBotLocal;
        if (lay->aboveDanmakuAnchored) {
            float botRad = degToRad(clampf(lay->contentBotElevDeg, -80.0f, 80.0f));
            yContentBotLocal = d * tanf(botRad);
        }
        else {
            float topEdgeRad = atanf((drawnH * 0.5f) / d);
            float botRad = clampf(topEdgeRad + gapRad, degToRad(-80.0f), degToRad(80.0f));
            yContentBotLocal = d * tanf(botRad);
        }
        yTopLocal = yContentBotLocal + panelH * contentFrac;
    }
    else {
        float topRad = degToRad(clampf(lay->topElevDeg, -82.0f, 82.0f));
        yTopLocal = d * tanf(topRad);
    }
    float yCenterLocal = yTopLocal - panelH * 0.5f;

    int followCoaxial = (cylinderSupported && !roomOn && screenCurved && screenRadius > 1e-4f) ? 1 : 0;
    if (followCoaxial) {
        float angle = cylinderAngle(screenWidth, screenRadius);
        // Zero extra pop-out: stay strictly at the screen plane depth (tiny proud avoids z-fighting)
        float r = screenRadius - OVERLAY_PROUD_M;
        if (r < 0.05f) {
            r = 0.05f;
        }
        float scale = r / screenRadius;
        float scaledH = panelH * scale;
        float scaledY = yCenterLocal * scale;
        float arcW = r * angle;
        if (scaledH <= 1e-4f || arcW <= 1e-4f) {
            return 0;
        }
        Vec3 axisLocal = { 0.0f, scaledY, screenRadius };
        out->useCylinder = 1;
        out->axisPose = localOffset(screenPose, axisLocal);
        out->radius = r;
        out->centralAngle = angle;
        out->aspectRatio = arcW / scaledH;
        return 1;
    }

    // Flat quad in screenPose's exact orientation (follows tilt/pitch/yaw/roll/distance)
    // at screen plane depth (zero extra pop-out), width == drawnW (screen width).
    Vec3 quadLocal = { 0.0f, yCenterLocal, OVERLAY_PROUD_M };
    out->useCylinder = 0;
    out->quadPose = localOffset(screenPose, quadLocal);
    out->quadWidth = drawnW;
    out->quadHeight = panelH;
    out->aspectRatio = drawnW / panelH;
    return 1;
}

// ---- Danmaku gives way to subtitles (overlayDanmakuGiveWayStep) ----

// A surface's texture point evaluator, set up once per surface: flat segments exactly as
// overlayBuildSurroundFlatSegments lays them (what the conical projection draws and
// overlaySurfaceRayHit hits), the cylinder / quad as the compositor draws them
typedef struct {
    int kind;               // 0 none, 1 quad, 2 cylinder, 3 cone segments, 4 cylinder segments
    XrQuaternionf q;
    Vec3 p;
    float w, h;             // quad
    float r, C, cylH;       // cylinder
    int n;                  // segments
    float topW, botW, segW, segH, rMid, yMid, ct, st;
} GiveWaySurfEval;

static int giveWaySurfEvalInit(GiveWaySurfEval* e, const OverlaySurfaceGeom* s) {
    memset(e, 0, sizeof(*e));
    if (s == NULL) {
        return 0;
    }
    if (s->useConicalProjection) {
        if (s->radius <= 1e-4f || s->centralAngle <= 1e-4f || s->aspectRatio <= 1e-4f) {
            return 0;
        }
        float spanDeg = s->centralAngle * (180.0f / (float)M_PI);
        float maxSegDeg = OVERLAY_SURROUND_FLAT_SEG_MAX_DEG;
        if (s->conicalChordTolM > 1e-5f && s->conicalBaseRadius > 0.05f) {
            float cosMax = 1.0f / (1.0f + s->conicalChordTolM / s->conicalBaseRadius);
            if (cosMax < 1.0f && cosMax > 0.5f) {
                float adaptiveDeg = 2.0f * acosf(cosMax) * (180.0f / (float)M_PI);
                if (adaptiveDeg < maxSegDeg) {
                    maxSegDeg = adaptiveDeg;
                }
            }
        }
        int n = (int)ceilf((spanDeg / maxSegDeg) - 1e-4f);
        if (n < 1) n = 1;
        if (n > OVERLAY_SURROUND_MAX_SEGMENTS) n = OVERLAY_SURROUND_MAX_SEGMENTS;
        float tanHalf = tanf(0.5f * s->centralAngle / (float)n);
        e->n = n;
        e->C = s->centralAngle;
        e->q = s->axisPose.orientation;
        e->p = (Vec3){ s->axisPose.position.x, s->axisPose.position.y, s->axisPose.position.z };
        if (s->conicalBandHeight > 1e-4f && s->conicalBaseRadius > 1e-4f) {
            float tilt = s->conicalTiltRad;
            e->ct = cosf(tilt);
            e->st = sinf(tilt);
            float baseR = s->conicalBaseRadius;
            float hs = s->conicalHingeOffsetS;
            float segH = s->conicalBandHeight;
            float rMid = baseR - hs * e->st;
            float rTop = baseR - (hs + 0.5f * segH) * e->st;
            float rBot = baseR - (hs - 0.5f * segH) * e->st;
            if (rMid < 0.05f) rMid = 0.05f;
            if (rTop < 0.05f) rTop = 0.05f;
            if (rBot < 0.05f) rBot = 0.05f;
            e->rMid = rMid;
            e->yMid = s->conicalHingeOffsetY + hs * e->ct;
            e->segH = segH;
            e->topW = 2.0f * rTop * tanHalf;
            e->botW = 2.0f * rBot * tanHalf;
            e->kind = 3;
        }
        else {
            e->r = s->radius;
            e->segW = 2.0f * s->radius * tanHalf;
            e->segH = (s->radius * s->centralAngle) / s->aspectRatio;
            e->kind = 4;
        }
        return 1;
    }
    if (!s->useCylinder) {
        if (s->quadWidth <= 1e-4f || s->quadHeight <= 1e-4f) {
            return 0;
        }
        e->q = s->quadPose.orientation;
        e->p = (Vec3){ s->quadPose.position.x, s->quadPose.position.y, s->quadPose.position.z };
        e->w = s->quadWidth;
        e->h = s->quadHeight;
        e->kind = 1;
        return 1;
    }
    if (s->radius <= 1e-4f || s->centralAngle <= 1e-4f || s->aspectRatio <= 1e-4f) {
        return 0;
    }
    e->q = s->axisPose.orientation;
    e->p = (Vec3){ s->axisPose.position.x, s->axisPose.position.y, s->axisPose.position.z };
    e->r = s->radius;
    e->C = s->centralAngle;
    e->cylH = (s->radius * s->centralAngle) / s->aspectRatio;
    e->kind = 2;
    return 1;
}

static Vec3 giveWaySurfEvalPoint(const GiveWaySurfEval* e, float u, float v) {
    Vec3 local = { 0.0f, 0.0f, 0.0f };
    if (e->kind == 1) {
        local.x = (u - 0.5f) * e->w;
        local.y = (0.5f - v) * e->h;
    }
    else if (e->kind == 2) {
        float th = (u - 0.5f) * e->C;
        local.x = e->r * sinf(th);
        local.y = (0.5f - v) * e->cylH;
        local.z = -e->r * cosf(th);
    }
    else if (e->kind == 3 || e->kind == 4) {
        int idx = (int)floorf(u * (float)e->n);
        if (idx < 0) idx = 0;
        if (idx >= e->n) idx = e->n - 1;
        float uFrac = u * (float)e->n - (float)idx;
        float a = (0.5f - ((float)idx + 0.5f) / (float)e->n) * e->C;
        float sa = sinf(a), ca = cosf(a);
        float yL = (0.5f - v) * e->segH;
        if (e->kind == 3) {
            float xL = (uFrac - 0.5f) * (e->topW + v * (e->botW - e->topW));
            // The segment's own frame: yawed by a about the axis, pitched by the tilt
            local.x = xL * ca + yL * e->st * sa - e->rMid * sa;
            local.y = e->yMid + yL * e->ct;
            local.z = -xL * sa + yL * e->st * ca - e->rMid * ca;
        }
        else {
            float xL = (uFrac - 0.5f) * e->segW;
            local.x = xL * ca - e->r * sa;
            local.y = yL;
            local.z = -xL * sa - e->r * ca;
        }
    }
    Vec3 w = quatRotate(e->q, local);
    return (Vec3){ e->p.x + w.x, e->p.y + w.y, e->p.z + w.z };
}

int overlaySurfacePointAtUv(const OverlaySurfaceGeom* surf, float u, float v, Vec3* out) {
    GiveWaySurfEval e;
    if (out == NULL || !giveWaySurfEvalInit(&e, surf)) {
        return 0;
    }
    *out = giveWaySurfEvalPoint(&e, u, v);
    return 1;
}

void overlayGiveWaySubtitleReset(OverlayGiveWaySubtitle* s) {
    if (s != NULL) {
        memset(s, 0, sizeof(*s));
    }
}

void overlayGiveWaySubtitleHold(OverlayGiveWaySubtitle* s) {
    if (s != NULL) {
        s->prevValid = 0;
    }
}

void overlayGiveWaySubtitleRecord(OverlayGiveWaySubtitle* s, const OverlaySurfaceGeom* surf,
                                  int kind, float contentFrac) {
    if (s == NULL || surf == NULL) {
        return;
    }
    // Their motion is carried on only while they stay the same kind of thing (and, cropped, the
    // same text: another cue's surface is another size, not a move)
    s->prevValid = (s->valid && s->kind == kind
                    && (kind != OVERLAY_GIVEWAY_SUB_CROPPED
                        || fabsf(s->contentFrac - contentFrac) <= 1e-4f)) ? 1 : 0;
    if (s->prevValid) {
        s->prev = s->surf;
    }
    s->surf = *surf;
    s->kind = kind;
    s->contentFrac = contentFrac;
    s->valid = 1;
}

int overlayGiveWayLonLat(const OverlayGiveWayKeepOut* ko, Vec3 p, float* lon, float* lat) {
    Vec3 d = vecSub(p, ko->eye);
    float x = vecDot(d, ko->right);
    float y = vecDot(d, ko->up);
    float z = vecDot(d, ko->fwd);
    float hz = sqrtf(x * x + z * z);
    if (hz < 1e-6f && fabsf(y) < 1e-6f) {
        return 0;
    }
    *lon = atan2f(x, z);
    *lat = atan2f(y, hz);
    return 1;
}

static float giveWayWrapPi(float a) {
    while (a > (float)M_PI) a -= 2.0f * (float)M_PI;
    while (a < -(float)M_PI) a += 2.0f * (float)M_PI;
    return a;
}

// What of the subtitles is drawn on their surface (v, top to bottom): 0 when it is not known
static int giveWaySubtitleVRange(int kind, float recordedFrac, float contentFracNow,
                                 float* v0, float* v1) {
    *v0 = 0.0f;
    *v1 = 1.0f;
    if (kind == OVERLAY_GIVEWAY_SUB_SLOT) {
        // Text and bitmaps hang from the top of the panel, down to the measured content bottom
        *v1 = clampf(contentFracNow, 0.02f, 1.0f);
        return 1;
    }
    if (kind == OVERLAY_GIVEWAY_SUB_PANEL) {
        // Inside the picture text sits at the bottom and bitmaps anywhere: the whole panel
        return 1;
    }
    if (kind == OVERLAY_GIVEWAY_SUB_CROPPED) {
        // Cropped to the text it was drawn for, its bottom where the user put them: another
        // cue's text (a new cue's first frame) stands on the same bottom, as tall as its crop
        // is against this one's
        if (fabsf(recordedFrac - contentFracNow) > 1e-4f) {
            int offRec = 0, extRec = 0, offNow = 0, extNow = 0;
            overlayComputeSubtitleFallbackInsideRect(recordedFrac, &offRec, &extRec);
            overlayComputeSubtitleFallbackInsideRect(contentFracNow, &offNow, &extNow);
            if (extRec <= 0 || extNow <= 0) {
                return 0;
            }
            *v0 = 1.0f - (float)extNow / (float)extRec;
        }
        return 1;
    }
    return 0;
}

static Vec3 giveWayOrtho(Vec3 a, Vec3 n) {
    float k = vecDot(a, n);
    return (Vec3){ a.x - k * n.x, a.y - k * n.y, a.z - k * n.z };
}

int overlayGiveWayKeepOutBuild(const OverlayGiveWaySubtitle* s, float contentFracNow, Vec3 eye,
                               float marginDeg, OverlayGiveWayKeepOut* out) {
    if (out == NULL) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    if (s == NULL || !s->valid) {
        return 0;
    }
    float v0 = 0.0f, v1 = 1.0f;
    if (!giveWaySubtitleVRange(s->kind, s->contentFrac, contentFracNow, &v0, &v1)) {
        return 0;
    }
    GiveWaySurfEval cur, prv;
    if (!giveWaySurfEvalInit(&cur, &s->surf)) {
        return 0;
    }
    int usePrev = (s->prevValid && giveWaySurfEvalInit(&prv, &s->prev)) ? 1 : 0;

    // The frame: about the subtitles' own up (their rows level in it, as the band's are, so
    // neither edge is bent by a view pitched down at them), longitude 0 towards their centre
    float vm = 0.5f * (v0 + v1);
    Vec3 toC = vecSub(giveWaySurfEvalPoint(&cur, 0.5f, vm), eye);
    if (vecDot(toC, toC) < 1e-6f) {
        return 0;
    }
    Vec3 upS = vecSub(giveWaySurfEvalPoint(&cur, 0.5f, v0), giveWaySurfEvalPoint(&cur, 0.5f, v1));
    if (vecDot(upS, upS) < 1e-10f) {
        upS = (Vec3){ 0.0f, 1.0f, 0.0f };
    }
    Vec3 up = vecNorm(upS);
    Vec3 fwd = giveWayOrtho(toC, up);
    if (vecDot(fwd, fwd) < 1e-6f * vecDot(toC, toC)) {
        // Seen straight along their up: about the view to them instead
        fwd = vecNorm(toC);
        Vec3 rightS = vecSub(giveWaySurfEvalPoint(&cur, 1.0f, vm), giveWaySurfEvalPoint(&cur, 0.0f, vm));
        up = vecCross(giveWayOrtho(rightS, fwd), fwd);
        if (vecDot(up, up) < 1e-10f) {
            return 0;
        }
        up = vecNorm(up);
    }
    else {
        fwd = vecNorm(fwd);
    }
    out->eye = eye;
    out->fwd = fwd;
    out->up = up;
    out->right = vecCross(fwd, up);

    // Where they are, where their motion over the last frame takes them by the next one, and
    // where they were the frame before (not across a jump: a re-placed subtitle is not on its
    // way anywhere). The frame before is for a surface that shakes rather than glides (+-1 deg
    // a frame, one way then the other): carried on, the motion points the wrong way every other
    // frame, and the comments on the side it comes back to came up for that frame (to 0.23)
    enum { R = OVERLAY_GIVEWAY_SUB_ROWS, C = OVERLAY_GIVEWAY_SUB_COLS, P = 3 };
    Vec3 cur3[R][C];
    Vec3 dsp3[R][C];
    for (int r = 0; r < R; r++) {
        float vv = v0 + (v1 - v0) * (float)r / (float)(R - 1);
        for (int c = 0; c < C; c++) {
            float uu = (float)c / (float)(C - 1);
            cur3[r][c] = giveWaySurfEvalPoint(&cur, uu, vv);
            dsp3[r][c] = (Vec3){ 0.0f, 0.0f, 0.0f };
            if (usePrev) {
                Vec3 d = vecSub(cur3[r][c], giveWaySurfEvalPoint(&prv, uu, vv));
                if (vecDot(d, d) > 0.3f * 0.3f) {
                    usePrev = 0;
                }
                dsp3[r][c] = d;
            }
        }
    }
    float m = (marginDeg > 0.0f ? marginDeg : 0.0f) * ((float)M_PI / 180.0f);
    float lo[R][C][P], la[R][C][P];
    int ok[R][C][P];
    for (int r = 0; r < R; r++) {
        for (int c = 0; c < C; c++) {
            for (int pass = 0; pass < P; pass++) {
                Vec3 p = cur3[r][c];
                ok[r][c][pass] = 0;
                if (pass > 0) {
                    if (!usePrev) continue;
                    float k = pass == 1 ? 1.0f : -1.0f;
                    p = (Vec3){ p.x + k * dsp3[r][c].x, p.y + k * dsp3[r][c].y,
                                p.z + k * dsp3[r][c].z };
                }
                ok[r][c][pass] = overlayGiveWayLonLat(out, p, &lo[r][c][pass], &la[r][c][pass]);
            }
        }
    }
    // Box by box between adjacent columns (each as tight as its own stretch of them), and all
    float aLon0 = 1e9f, aLon1 = -1e9f, aLat0 = 1e9f, aLat1 = -1e9f;
    for (int b = 0; b < C - 1; b++) {
        float lon0 = 1e9f, lon1 = -1e9f, lat0 = 1e9f, lat1 = -1e9f;
        for (int r = 0; r < R; r++) {
            for (int c = b; c <= b + 1; c++) {
                for (int pass = 0; pass < P; pass++) {
                    if (!ok[r][c][pass]) continue;
                    lon0 = fminf(lon0, lo[r][c][pass]);
                    lon1 = fmaxf(lon1, lo[r][c][pass]);
                    lat0 = fminf(lat0, la[r][c][pass]);
                    lat1 = fmaxf(lat1, la[r][c][pass]);
                }
            }
        }
        if (lon0 > lon1) {
            memset(out, 0, sizeof(*out));
            return 0;
        }
        out->colLon0[b] = lon0 - m;
        out->colLon1[b] = lon1 + m;
        out->colLat0[b] = lat0 - m;
        out->colLat1[b] = lat1 + m;
        aLon0 = fminf(aLon0, out->colLon0[b]);
        aLon1 = fmaxf(aLon1, out->colLon1[b]);
        aLat0 = fminf(aLat0, out->colLat0[b]);
        aLat1 = fmaxf(aLat1, out->colLat1[b]);
    }
    out->lon0 = aLon0;
    out->lon1 = aLon1;
    out->lat0 = aLat0;
    out->lat1 = aLat1;
    out->valid = 1;
    return 1;
}

static int giveWayKeepOutHas(const OverlayGiveWayKeepOut* ko, float lon0, float lon1, float lat0,
                             float lat1) {
    if (lon1 < ko->lon0 || lon0 > ko->lon1 || lat1 < ko->lat0 || lat0 > ko->lat1) {
        return 0;
    }
    for (int b = 0; b < OVERLAY_GIVEWAY_SUB_COLS - 1; b++) {
        if (lon1 >= ko->colLon0[b] && lon0 <= ko->colLon1[b]
                && lat1 >= ko->colLat0[b] && lat0 <= ko->colLat1[b]) {
            return 1;
        }
    }
    return 0;
}

int overlayGiveWayKeepOutCovers(const OverlayGiveWayKeepOut* ko, const OverlaySurfaceGeom* surf,
                                int kind, float contentFrac) {
    if (ko == NULL || !ko->valid) {
        return 0;
    }
    float v0 = 0.0f, v1 = 1.0f;
    giveWaySubtitleVRange(kind, contentFrac, contentFrac, &v0, &v1);
    GiveWaySurfEval e;
    if (!giveWaySurfEvalInit(&e, surf)) {
        return 0;
    }
    for (int r = 0; r < OVERLAY_GIVEWAY_SUB_ROWS; r++) {
        float vv = v0 + (v1 - v0) * (float)r / (float)(OVERLAY_GIVEWAY_SUB_ROWS - 1);
        for (int c = 0; c < OVERLAY_GIVEWAY_SUB_COLS; c++) {
            float uu = (float)c / (float)(OVERLAY_GIVEWAY_SUB_COLS - 1);
            float lo = 0.0f, la = 0.0f;
            if (!overlayGiveWayLonLat(ko, giveWaySurfEvalPoint(&e, uu, vv), &lo, &la)
                    || !giveWayKeepOutHas(ko, lo, lo, la, la)) {
                return 0;
            }
        }
    }
    return 1;
}

void overlayDanmakuGiveWayReset(OverlayDanmakuGiveWay* g) {
    if (g == NULL) {
        return;
    }
    memset(g, 0, sizeof(*g));
    for (int i = 0; i < DANMAKU_MAX_SLOTS; i++) {
        g->mult[i] = 1.0f;
    }
}

// Whether a comment's quad (texture u0..u1, v0..v1 on the danmaku surface), and as far as it is
// swept by (dLon, dLat), meets the keep-out: its top and bottom edges sampled every <= 6 deg,
// each stretch between two samples boxed on its own, longitudes taken about lonRef
static int giveWayRectMeets(const GiveWaySurfEval* e, const OverlayGiveWayKeepOut* ko, float u0,
                            float u1, float v0, float v1, float zoneWidthDeg, float lonRef,
                            float dLon, float dLat) {
    int k = (int)ceilf((u1 - u0) * zoneWidthDeg / 6.0f);
    if (k < 1) k = 1;
    if (k > 16) k = 16;
    float pLo[2] = { 0.0f, 0.0f }, pLa[2] = { 0.0f, 0.0f };
    int pOk = 0;
    for (int i = 0; i <= k; i++) {
        float u = u0 + (u1 - u0) * (float)i / (float)k;
        float lo[2], la[2];
        int okNow = overlayGiveWayLonLat(ko, giveWaySurfEvalPoint(e, u, v0), &lo[0], &la[0])
                    && overlayGiveWayLonLat(ko, giveWaySurfEvalPoint(e, u, v1), &lo[1], &la[1]);
        if (okNow) {
            lo[0] = lonRef + giveWayWrapPi(lo[0] - lonRef);
            lo[1] = lonRef + giveWayWrapPi(lo[1] - lonRef);
        }
        if (okNow && pOk) {
            float lon0 = fminf(fminf(lo[0], lo[1]), fminf(pLo[0], pLo[1]));
            float lon1 = fmaxf(fmaxf(lo[0], lo[1]), fmaxf(pLo[0], pLo[1]));
            float lat0 = fminf(fminf(la[0], la[1]), fminf(pLa[0], pLa[1]));
            float lat1 = fmaxf(fmaxf(la[0], la[1]), fmaxf(pLa[0], pLa[1]));
            if (giveWayKeepOutHas(ko, fminf(lon0, lon0 + dLon), fmaxf(lon1, lon1 + dLon),
                                  fminf(lat0, lat0 + dLat), fmaxf(lat1, lat1 + dLat))) {
                return 1;
            }
        }
        pOk = okNow;
        pLo[0] = lo[0];
        pLo[1] = lo[1];
        pLa[0] = la[0];
        pLa[1] = la[1];
    }
    return 0;
}

int overlayDanmakuGiveWayStep(OverlayDanmakuGiveWay* g, const OverlayGiveWayKeepOut* ko,
                              const OverlaySurfaceGeom* dmSurf, float zoneWidthDeg,
                              float zoneHeightDeg, float midPhiDeg, float dt,
                              DanmakuGpuInstance* inst, int count) {
    if (g == NULL) {
        return 0;
    }
    g->stamp++;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.1f) dt = 0.1f;
    GiveWaySurfEval e;
    int active = (ko != NULL && ko->valid && giveWaySurfEvalInit(&e, dmSurf)) ? 1 : 0;
    float zw = zoneWidthDeg > 1.0f ? zoneWidthDeg : 1.0f;
    float zh = zoneHeightDeg > 0.1f ? zoneHeightDeg : 0.1f;
    float rate = (1.0f - OVERLAY_GIVEWAY_ALPHA) / OVERLAY_GIVEWAY_FADE_S;
    const float deg = (float)M_PI / 180.0f;
    float maxLead = OVERLAY_GIVEWAY_MAX_LEAD_DEG * deg;
    float maxLatLead = OVERLAY_GIVEWAY_SURF_LEAD_LAT_DEG * deg;
    // How far ahead a comment is looked along its scroll: the fade, and the frame until the
    // next look. The surface's own motion as the head turns is carried on for a couple of
    // frames only: a band turning with the head swings through the subtitles' frame on an arc,
    // which a straight line carried on for the whole fade leaves, so it ran comments that
    // never come near them into the keep-out (up to 47% of frames at 180 deg/s)
    float leadFrames = dt > 1e-3f ? (OVERLAY_GIVEWAY_FADE_S + dt) / dt : 0.0f;
    float surfLeadFrames = fminf(leadFrames, OVERLAY_GIVEWAY_SURF_LEAD_FRAMES);
    int faded = 0;

    for (int i = 0; i < (inst != NULL ? count : 0); i++) {
        DanmakuGpuInstance* it = &inst[i];
        int slot = it->slot;
        int tracked = (it->gen != 0u && slot >= 0 && slot < DANMAKU_MAX_SLOTS) ? 1 : 0;
        if (tracked && g->gen[slot] != it->gen) {
            // A new comment in this slot
            g->gen[slot] = it->gen;
            g->mult[slot] = 1.0f;
            g->lastStep[slot] = 0u;
            g->lastSeen[slot] = 0u;
        }

        int over = 0, near = 0;
        if (active) {
            float shiftU = fabsf(it->phiDeg - midPhiDeg) * 0.5f / zw;
            float u0 = it->rect[0] - shiftU;
            float u1 = it->rect[0] + it->rect[2] + shiftU;
            float v0 = it->rect[1];
            float v1 = it->rect[1] + it->rect[3];
            float uc = 0.5f * (u0 + u1), vc = 0.5f * (v0 + v1);
            float lonC = 0.0f, latC = 0.0f;
            if (overlayGiveWayLonLat(ko, giveWaySurfEvalPoint(&e, uc, vc), &lonC, &latC)) {
                // Its motion over the last frame, carried on: along its texture (scrolling, as
                // the band curves) for the fade, and with the surface it is on as seen from the
                // head for OVERLAY_GIVEWAY_SURF_LEAD_FRAMES, at most
                // OVERLAY_GIVEWAY_SURF_LEAD_LAT_DEG up or down
                float leadU = 0.0f, leadLon = 0.0f, leadLat = 0.0f;
                if (tracked && g->lastSeen[slot] != 0u && g->lastSeen[slot] + 1u == g->stamp) {
                    leadU = (uc - g->lastUc[slot]) * leadFrames;
                    if (fabsf(leadU) * zw > OVERLAY_GIVEWAY_MAX_LEAD_DEG) {
                        leadU = copysignf(OVERLAY_GIVEWAY_MAX_LEAD_DEG / zw, leadU);
                    }
                    float lo = 0.0f, la = 0.0f;
                    if (overlayGiveWayLonLat(ko, giveWaySurfEvalPoint(&e, g->lastUc[slot], vc),
                                             &lo, &la)) {
                        leadLon = giveWayWrapPi(lo - g->lastLon[slot]) * surfLeadFrames;
                        leadLat = (la - g->lastLat[slot]) * surfLeadFrames;
                        float big = fmaxf(fabsf(leadLon), fabsf(leadLat));
                        if (big > maxLead) {
                            leadLon *= maxLead / big;
                            leadLat *= maxLead / big;
                        }
                        if (fabsf(leadLat) > maxLatLead) leadLat = copysignf(maxLatLead, leadLat);
                    }
                }
                if (tracked) {
                    g->lastUc[slot] = uc;
                    g->lastLon[slot] = lonC;
                    g->lastLat[slot] = latC;
                    g->lastSeen[slot] = g->stamp;
                }
                // Quick reject: further from the keep-out than its size (as the texture gives
                // it), its leads and 3 deg
                float widthDeg = (u1 - u0) * zw;
                float heightDeg = (v1 - v0) * zh;
                float reach = (sqrtf(widthDeg * widthDeg + heightDeg * heightDeg) + 3.0f
                               + fabsf(leadU) * zw) * deg;
                float rLon = reach + fabsf(leadLon), rLat = reach + fabsf(leadLat);
                if (lonC + rLon >= ko->lon0 && lonC - rLon <= ko->lon1
                        && latC + rLat >= ko->lat0 && latC - rLat <= ko->lat1) {
                    over = giveWayRectMeets(&e, ko, u0, u1, v0, v1, zw, lonC, 0.0f, 0.0f);
                    near = over;
                    if (!near && (leadU != 0.0f || leadLon != 0.0f || leadLat != 0.0f)) {
                        near = giveWayRectMeets(&e, ko, fminf(u0, u0 + leadU), fmaxf(u1, u1 + leadU),
                                                v0, v1, zw, lonC, leadLon, leadLat);
                    }
                }
            }
        }

        float mult = 1.0f;
        if (tracked) {
            float elapsed = dt;
            if (g->lastStep[slot] != 0u) {
                elapsed = dt * (float)(g->stamp - g->lastStep[slot]);
                if (elapsed > 1.0f) elapsed = 1.0f;
            }
            g->lastStep[slot] = g->stamp;
            mult = g->mult[slot];
            if (near) {
                mult -= rate * elapsed;
                if (mult < OVERLAY_GIVEWAY_ALPHA) mult = OVERLAY_GIVEWAY_ALPHA;
            }
            else if (mult < 1.0f) {
                mult += rate * elapsed;
                if (mult > 1.0f) mult = 1.0f;
            }
            if (over && mult > OVERLAY_GIVEWAY_ALPHA) {
                // Over them without having been seen coming: down at once
                mult = OVERLAY_GIVEWAY_ALPHA;
            }
            g->mult[slot] = mult;
        }
        else if (over || near) {
            mult = OVERLAY_GIVEWAY_ALPHA;
        }
        if (mult < 1.0f) {
            it->colorAlpha[3] *= mult;
            faded++;
        }
    }
    g->faded = faded;
    return faded;
}
