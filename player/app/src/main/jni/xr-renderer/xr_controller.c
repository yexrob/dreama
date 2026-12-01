// The controllers as they are drawn, see xr_controller.h
#include "xr_controller.h"
#include "xr_gate.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

int raySwitchOn(int settingOn, int flipped) {
    return (settingOn != 0) != (flipped != 0);
}

int rayFlipFor(int settingOn, int wantOn) {
    return (settingOn != 0) != (wantOn != 0);
}

int rayDrawn(int settingOn, int flipped, int panelOpen) {
    return panelOpen != 0 || raySwitchOn(settingOn, flipped);
}

float pointerDotSize(float distance) {
    float size = distance * (PTR_DOT_SIZE_M / PTR_DOT_REF_M);
    return size < PTR_DOT_MIN_M ? PTR_DOT_MIN_M : (size > PTR_DOT_MAX_M ? PTR_DOT_MAX_M : size);
}

float pointerDotSizeAdjust(float distance) {
    float d = distance > 0.05f ? distance : 0.05f;
    float minAngularM = 2.0f * d * tanf(PTR_DOT_ADJUST_MIN_DEG * (float)M_PI / 360.0f);
    return minAngularM > PTR_DOT_ADJUST_PHYS_M ? minAngularM : PTR_DOT_ADJUST_PHYS_M;
}

int controllerModelShown(int settingOn, int passthrough, int kind, int poseActive,
                         unsigned flags) {
    const unsigned needed = GATE_POSITION_VALID | GATE_ORIENTATION_VALID
            | GATE_ORIENTATION_TRACKED;
    return settingOn && !passthrough && kind == PROFILE_CONTROLLER && poseActive
            && (flags & needed) == needed;
}

void controllerModelMatrix(XrPosef grip, int leftHand, float* out16) {
    Vec3 ex = { leftHand ? -1.0f : 1.0f, 0.0f, 0.0f };
    Vec3 ey = { 0.0f, 1.0f, 0.0f };
    Vec3 ez = { 0.0f, 0.0f, 1.0f };
    Vec3 cols[3] = { quatRotate(grip.orientation, ex), quatRotate(grip.orientation, ey),
                     quatRotate(grip.orientation, ez) };
    for (int c = 0; c < 3; c++) {
        out16[c * 4 + 0] = cols[c].x;
        out16[c * 4 + 1] = cols[c].y;
        out16[c * 4 + 2] = cols[c].z;
        out16[c * 4 + 3] = 0.0f;
    }
    out16[12] = grip.position.x;
    out16[13] = grip.position.y;
    out16[14] = grip.position.z;
    out16[15] = 1.0f;
}

Vec3 controllerModelPoint(XrPosef grip, int leftHand, Vec3 local) {
    if (leftHand) {
        local.x = -local.x;
    }
    Vec3 turned = quatRotate(grip.orientation, local);
    Vec3 out = { turned.x + grip.position.x, turned.y + grip.position.y,
                 turned.z + grip.position.z };
    return out;
}

void controllerMeshBoundsReset(ControllerMeshBounds* out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
}

static void addUniqueExtremeVert(ControllerHandBounds* hb, Vec3 p) {
    for (int i = 0; i < hb->extremeCount; i++) {
        float dx = hb->extremeVerts[i].x - p.x;
        float dy = hb->extremeVerts[i].y - p.y;
        float dz = hb->extremeVerts[i].z - p.z;
        if (dx * dx + dy * dy + dz * dz < 1e-10f) {
            return;
        }
    }
    if (hb->extremeCount < CONTROLLER_BOUNDS_MAX_VERTS) {
        hb->extremeVerts[hb->extremeCount++] = p;
    }
}

static void addSupportForDirection(const float* verts, int vertexCount, int strideFloats,
                                   float xSign, Vec3 dir, ControllerHandBounds* hb) {
    float bestDot = -1e30f;
    Vec3 bestPt = { 0.0f, 0.0f, 0.0f };
    int found = 0;
    for (int i = 0; i < vertexCount; i++) {
        const float* v = verts + (size_t)i * (size_t)strideFloats;
        float px = xSign * v[0];
        float py = v[1];
        float pz = v[2];
        if (!isfinite(px) || !isfinite(py) || !isfinite(pz)) {
            continue;
        }
        float d = px * dir.x + py * dir.y + pz * dir.z;
        if (!found || d > bestDot) {
            bestDot = d;
            bestPt.x = px;
            bestPt.y = py;
            bestPt.z = pz;
            found = 1;
        }
    }
    if (found) {
        addUniqueExtremeVert(hb, bestPt);
    }
}

static int buildHandBounds(const float* verts, int vertexCount, int strideFloats,
                           float xSign, ControllerHandBounds* hb) {
    memset(hb, 0, sizeof(*hb));
    hb->minBound = (Vec3){  1e30f,  1e30f,  1e30f };
    hb->maxBound = (Vec3){ -1e30f, -1e30f, -1e30f };
    int finiteCount = 0;
    for (int i = 0; i < vertexCount; i++) {
        const float* v = verts + (size_t)i * (size_t)strideFloats;
        float px = xSign * v[0];
        float py = v[1];
        float pz = v[2];
        if (!isfinite(px) || !isfinite(py) || !isfinite(pz)) {
            continue;
        }
        if (px < hb->minBound.x) hb->minBound.x = px;
        if (py < hb->minBound.y) hb->minBound.y = py;
        if (pz < hb->minBound.z) hb->minBound.z = pz;
        if (px > hb->maxBound.x) hb->maxBound.x = px;
        if (py > hb->maxBound.y) hb->maxBound.y = py;
        if (pz > hb->maxBound.z) hb->maxBound.z = pz;
        finiteCount++;
    }
    if (finiteCount <= 0) {
        return 0;
    }

    if (finiteCount <= CONTROLLER_BOUNDS_MAX_VERTS) {
        for (int i = 0; i < vertexCount; i++) {
            const float* v = verts + (size_t)i * (size_t)strideFloats;
            float px = xSign * v[0];
            float py = v[1];
            float pz = v[2];
            if (!isfinite(px) || !isfinite(py) || !isfinite(pz)) {
                continue;
            }
            addUniqueExtremeVert(hb, (Vec3){ px, py, pz });
        }
        return hb->extremeCount > 0 ? 1 : 0;
    }

    // 6 cardinal axes guarantee exact axis-aligned extremes (e.g., upright -Y drop).
    static const Vec3 cardinals[6] = {
        {  1.0f,  0.0f,  0.0f }, { -1.0f,  0.0f,  0.0f },
        {  0.0f,  1.0f,  0.0f }, {  0.0f, -1.0f,  0.0f },
        {  0.0f,  0.0f,  1.0f }, {  0.0f,  0.0f, -1.0f }
    };
    for (int c = 0; c < 6; c++) {
        addSupportForDirection(verts, vertexCount, strideFloats, xSign, cardinals[c], hb);
    }

    // 256 Fibonacci-sphere directions cover arbitrary resting pitch/roll angles
    // within < 1 mm max support error on controller.room.
    const int fibN = 256;
    const float goldenAngle = (float)M_PI * (3.0f - sqrtf(5.0f));
    for (int i = 0; i < fibN; i++) {
        float y = 1.0f - 2.0f * ((float)i + 0.5f) / (float)fibN;
        float rSq = 1.0f - y * y;
        float r = rSq > 0.0f ? sqrtf(rSq) : 0.0f;
        float phi = goldenAngle * (float)i;
        Vec3 dir = { cosf(phi) * r, y, sinf(phi) * r };
        addSupportForDirection(verts, vertexCount, strideFloats, xSign, dir, hb);
    }
    return hb->extremeCount > 0 ? 1 : 0;
}

int controllerMeshBoundsFromVertices(const float* verts, int vertexCount,
                                     int strideFloats, ControllerMeshBounds* out) {
    if (out == NULL) {
        return 0;
    }
    controllerMeshBoundsReset(out);
    if (verts == NULL || vertexCount <= 0 || strideFloats < 3) {
        return 0;
    }
    int okR = buildHandBounds(verts, vertexCount, strideFloats,  1.0f, &out->hand[0]);
    int okL = buildHandBounds(verts, vertexCount, strideFloats, -1.0f, &out->hand[1]);
    if (!okR || !okL) {
        controllerMeshBoundsReset(out);
        return 0;
    }
    out->valid = 1;
    return 1;
}

float controllerBottomOffset(const ControllerMeshBounds* bounds,
                             XrQuaternionf gripOri, int leftHand) {
    int idx = leftHand ? 1 : 0;
    if (bounds == NULL || !bounds->valid || bounds->hand[idx].extremeCount <= 0) {
        return CONTROLLER_BOTTOM_OFFSET_FALLBACK_M;
    }
    XrQuaternionf invQ = quatConj(quatNorm(gripOri));
    Vec3 downInGrip = quatRotate(invQ, (Vec3){ 0.0f, -1.0f, 0.0f });
    const ControllerHandBounds* hb = &bounds->hand[idx];
    float maxDrop = -1e30f;
    for (int i = 0; i < hb->extremeCount; i++) {
        float d = vecDot(hb->extremeVerts[i], downInGrip);
        if (d > maxDrop) {
            maxDrop = d;
        }
    }
    if (!isfinite(maxDrop) || maxDrop < 0.0f) {
        return 0.0f;
    }
    return maxDrop;
}
