// The swapchains the art lives in and the uploads that fill them, from the
// pointer and handle art drawn here to the panels handed over from Java.
#include "xr_renderer.h"

/**
 * Makes the swapchain one piece of art lives in and fetches its images. Fails
 * closed: on any error the handle is left null, so the layer that would show
 * the art stays out of the frame rather than pointing at nothing. A runtime
 * may cap how many a session holds, so a refusal says how many there were.
 */
int createArtSwapchain(XrCtx* ctx, int width, int height, const char* what,
                       XrSwapchain* chain, XrSwapchainImageOpenGLESKHR** images,
                       uint32_t* count) {
    *chain = XR_NULL_HANDLE;
    *images = NULL;
    *count = 0;

    XrSwapchainCreateInfo info = { XR_TYPE_SWAPCHAIN_CREATE_INFO };
    info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    info.format = ctx->swapchainFormat;
    info.sampleCount = 1;
    info.width = width;
    info.height = height;
    info.faceCount = 1;
    info.arraySize = 1;
    info.mipCount = 1;

    XrSwapchain created = XR_NULL_HANDLE;
    if (!checkXr(xrCreateSwapchain(ctx->session, &info, &created), what)) {
        LOGE("%s failed with %d swapchains alive", what, ctx->swapchainsAlive);
        return 0;
    }

    uint32_t n = 0;
    if (!checkXr(xrEnumerateSwapchainImages(created, 0, &n, NULL), what) || n == 0) {
        xrDestroySwapchain(created);
        return 0;
    }
    XrSwapchainImageOpenGLESKHR* fetched = calloc(n, sizeof(XrSwapchainImageOpenGLESKHR));
    if (fetched == NULL) {
        LOGE("%s: no memory for %u swapchain images", what, n);
        xrDestroySwapchain(created);
        return 0;
    }
    for (uint32_t i = 0; i < n; i++) {
        fetched[i].type = XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR;
    }
    if (!checkXr(xrEnumerateSwapchainImages(created, n, &n,
                                            (XrSwapchainImageBaseHeader*)fetched), what)) {
        free(fetched);
        xrDestroySwapchain(created);
        return 0;
    }

    *chain = created;
    *images = fetched;
    *count = n;
    ctx->swapchainsAlive++;
    return 1;
}

// The other half, safe on a chain that was never made
void destroyArtSwapchain(XrCtx* ctx, XrSwapchain* chain, XrSwapchainImageOpenGLESKHR** images) {
    if (*chain != XR_NULL_HANDLE) {
        xrDestroySwapchain(*chain);
        *chain = XR_NULL_HANDLE;
        ctx->swapchainsAlive--;
    }
    free(*images);
    *images = NULL;
}

// Every swapchain the furniture and the panels are shown from. Only the
// pointer's is required: anything else that fails just leaves its layer out.
// Gated strictly by session kind (xr_swapchain_budget.h) so palette sessions
// never allocate the 11 legacy Moonlight bar/cog/picker/kb/exit/report chains,
// Moonlight never allocates palette/ground/transport chains, and rarely-shown
// panels (overlay, report, hand lock hint) are created lazily on first upload.
int createPointerSwapchain(XrCtx* ctx) {
    if (!createArtSwapchain(ctx, PTR_TEX_W, PTR_TEX_H, "create pointer swapchain",
                            &ctx->pointerSwapchain, &ctx->pointerImages,
                            &ctx->pointerImageCount)) {
        return 0;
    }

    if (xrSwapchainWantLegacyBar(ctx->sessionKind)) {
        // Handles get a swapchain each rather than a corner of the atlas, so there
        // is no image rect origin convention to guess at
        createArtSwapchain(ctx, BAR_TEX_W, BAR_TEX_H, "create bar swapchain",
                           &ctx->barSwapchain, &ctx->barImages, &ctx->barImageCount);

        createArtSwapchain(ctx, PICKER_TEX_W, PICKER_TEX_H, "create picker swapchain",
                           &ctx->pickerSwapchain, &ctx->pickerImages, &ctx->pickerImageCount);

        createArtSwapchain(ctx, COG_TEX_W, COG_TEX_H, "create cog panel swapchain",
                           &ctx->cogPanelSwapchain, &ctx->cogPanelImages,
                           &ctx->cogPanelImageCount);
        ctx->cogArtShown = -1;

        createArtSwapchain(ctx, COG_THUMB_TEX, COG_THUMB_TEX, "create cog thumb swapchain",
                           &ctx->cogThumbSwapchain, &ctx->cogThumbImages,
                           &ctx->cogThumbImageCount);
        createArtSwapchain(ctx, COG_READOUT_TEX_W, COG_READOUT_TEX_H,
                           "create cog readout swapchain",
                           &ctx->cogReadoutSwapchain, &ctx->cogReadoutImages,
                           &ctx->cogReadoutImageCount);
        createArtSwapchain(ctx, COG_MARKS_TEX_W, COG_MARKS_TEX_H, "create cog marks swapchain",
                           &ctx->cogMarksSwapchain, &ctx->cogMarksImages,
                           &ctx->cogMarksImageCount);
        createArtSwapchain(ctx, COG_CLOCK_TEX_W, COG_CLOCK_TEX_H, "create cog clock swapchain",
                           &ctx->cogClockSwapchain, &ctx->cogClockImages,
                           &ctx->cogClockImageCount);

        createArtSwapchain(ctx, KB_TEX_W, KB_TEX_H, "create keyboard swapchain",
                           &ctx->kbPanelSwapchain, &ctx->kbPanelImages, &ctx->kbPanelImageCount);
        ctx->kbStateShown = -1;

        createArtSwapchain(ctx, EXIT_TEX_W, EXIT_TEX_H, "create exit prompt swapchain",
                           &ctx->exitPromptSwapchain, &ctx->exitPromptImages,
                           &ctx->exitPromptImageCount);
        ctx->exitArtShown = -1;

        // Every button along the bar and both faces of every switch on it, the
        // 3D switch's cells left empty where there is no stereo to switch
        createArtSwapchain(ctx, BTN_ATLAS_W, BTN_ATLAS_H, "create bar button swapchain",
                           &ctx->buttonSwapchain, &ctx->buttonImages, &ctx->buttonImageCount);
    }

    // Report sheet and hand lock hint swapchains are created lazily on first upload.

    int outlineW = ctx->sessionKind == SESSION_KIND_DREAMA_HOST ? HOST_ATLAS_W : OUTLINE_TEX;
    int outlineH = ctx->sessionKind == SESSION_KIND_DREAMA_HOST ? HOST_ATLAS_H : OUTLINE_TEX;
    createArtSwapchain(ctx, outlineW, outlineH, "create outline swapchain",
                       &ctx->outlineSwapchain, &ctx->outlineImages, &ctx->outlineImageCount);

    // The one chain here that is redrawn every frame rather than filled once,
    // since it is made out of whatever the picture is showing
    createArtSwapchain(ctx, GLOW_TEX, GLOW_TEX, "create glow swapchain",
                       &ctx->glowSwapchain, &ctx->glowImages, &ctx->glowImageCount);

    createArtSwapchain(ctx, CORNER_TEX_W, CORNER_TEX_H, "create corner swapchain",
                       &ctx->cornerSwapchain, &ctx->cornerImages, &ctx->cornerImageCount);

    if (xrSwapchainWantPalette(ctx->sessionKind)) {
        createArtSwapchain(ctx, PALETTE_TEX_W, PALETTE_TEX_H, "create palette swapchain",
                           &ctx->paletteSwapchain, &ctx->paletteImages, &ctx->paletteImageCount);
    }
    createArtSwapchain(ctx, DIMMER_TEX, DIMMER_TEX, "create dimmer swapchain",
                       &ctx->dimmerSwapchain, &ctx->dimmerImages, &ctx->dimmerImageCount);
    // R3: Lightweight ground-reference atlas (1024x1280, palette sessions only, 0 depth buffer)
    if (xrSwapchainWantGround(ctx->sessionKind)) {
        createArtSwapchain(ctx, GROUND_TEX_W, GROUND_TEX_H, "create ground ref swapchain",
                           &ctx->groundSwapchain, &ctx->groundImages, &ctx->groundImageCount);
    }

    LOGEV("swapchains alive %d (sessionKind=%d)", ctx->swapchainsAlive, ctx->sessionKind);
    return 1;
}

// Uploads one CPU buffer into a swapchain and hands the image straight back
static int uploadArt(XrCtx* ctx, XrSwapchain chain, XrSwapchainImageOpenGLESKHR* images,
                     const unsigned char* px, int width, int height) {
    if (chain == XR_NULL_HANDLE) {
        return 0;
    }

    uint32_t index = 0;
    XrSwapchainImageAcquireInfo acquire = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
    if (!checkXr(xrAcquireSwapchainImage(chain, &acquire, &index), "acquire art image")) {
        return 0;
    }
    XrSwapchainImageWaitInfo wait = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
    wait.timeout = XR_INFINITE_DURATION;
    xrWaitSwapchainImage(chain, &wait);

    glBindTexture(GL_TEXTURE_2D, images[index].image);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glBindTexture(GL_TEXTURE_2D, 0);

    XrSwapchainImageReleaseInfo release = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
    xrReleaseSwapchainImage(chain, &release);
    return 1;
}

// Rows arrive bottom up, so a picture uploaded as it comes would put the sky
// underfoot
static int uploadFlipped(XrCtx* ctx, XrSwapchain chain, XrSwapchainImageOpenGLESKHR* images,
                         const unsigned char* px, int width, int height) {
    size_t stride = (size_t)width * 4;
    unsigned char* flipped = malloc(stride * height);
    if (flipped == NULL) {
        return 0;
    }
    for (int y = 0; y < height; y++) {
        memcpy(flipped + stride * y, px + stride * (height - 1 - y), stride);
    }
    int ok = uploadArt(ctx, chain, images, flipped, width, height);
    free(flipped);
    return ok;
}

// Soft edged coverage for a distance from a shape, in pixels
static float edgeAlpha(float distance, float halfStroke) {
    float a = (halfStroke - distance) / 1.5f + 0.5f;
    if (a < 0.0f) return 0.0f;
    if (a > 1.0f) return 1.0f;
    return a;
}

static void buildHandleArt(XrCtx* ctx) {
    unsigned char* bar = calloc(BAR_TEX_W * BAR_TEX_H * 4, 1);
    unsigned char* corner = calloc(CORNER_TEX_W * CORNER_TEX_H * 4, 1);
    if (bar == NULL || corner == NULL) {
        free(bar);
        free(corner);
        return;
    }

    // A rounded bar, symmetric, so the row order does not matter here
    float barR = BAR_TEX_H * 0.5f;
    for (int y = 0; y < BAR_TEX_H; y++) {
        for (int x = 0; x < BAR_TEX_W; x++) {
            float px = x + 0.5f, py = y + 0.5f;
            float cx = px;
            if (cx < barR) cx = barR;
            if (cx > BAR_TEX_W - barR) cx = BAR_TEX_W - barR;
            float dx = px - cx, dy = py - barR;
            float d = sqrtf(dx * dx + dy * dy);
            unsigned char* p = bar + ((y * BAR_TEX_W) + x) * 4;
            unsigned char a = (unsigned char)(edgeAlpha(d, barR - 1.0f) * 235.0f);
            p[0] = p[1] = p[2] = a;
            p[3] = a;
        }
    }

    // A rounded bracket whose outer corner sits at the middle of the tile, with
    // the two runs going right and down from it, so centring the quad on a
    // corner of the screen wraps that corner. Rows are written bottom up: a
    // buffer uploaded the normal way arrives vertically flipped.
    const float mid = CORNER_TEX_W * 0.5f;
    const float arcR = 10.0f;
    const float stroke = 3.0f;
    for (int y = 0; y < CORNER_TEX_H; y++) {
        for (int x = 0; x < CORNER_TEX_W; x++) {
            float px = x + 0.5f, py = y + 0.5f;
            float d;
            if (px < mid + arcR && py < mid + arcR) {
                float ax = px - (mid + arcR), ay = py - (mid + arcR);
                d = fabsf(sqrtf(ax * ax + ay * ay) - arcR);
            }
            else if (px >= mid + arcR) {
                d = fabsf(py - mid);
            }
            else {
                d = fabsf(px - mid);
            }
            unsigned char* p = corner + (((CORNER_TEX_H - 1 - y) * CORNER_TEX_W) + x) * 4;
            unsigned char a = (unsigned char)(edgeAlpha(d, stroke) * 235.0f);
            p[0] = p[1] = p[2] = a;
            p[3] = a;
        }
    }

    if (ctx->sessionKind == SESSION_KIND_DREAMA_HOST) {
        // Dreama Host packs the thin 16:9 hover outline (Tile 0: x=0..511) and the
        // screen move-bar pill (Tile 1: x=512..1023, centered vertically) side-by-side
        // in ctx->outlineSwapchain at full height (offset.y == 0), costing 0 extra swapchains.
        free(ctx->hostAtlasBuf);
        ctx->hostAtlasBuf = calloc((size_t)HOST_ATLAS_W * HOST_ATLAS_H * 4, 1);
        unsigned char* hostOutline = calloc((size_t)HOST_OUTLINE_TEX_W * HOST_OUTLINE_TEX_H * 4, 1);
        unsigned char* hostBar = calloc((size_t)HOST_BAR_TEX_W * HOST_BAR_TEX_H * 4, 1);
        if (ctx->hostAtlasBuf != NULL && hostOutline != NULL && hostBar != NULL) {
            xrMultiScreenBuildHoverOutlineRGBA(hostOutline, HOST_OUTLINE_TEX_W, HOST_OUTLINE_TEX_H);
            xrMultiScreenBuildDefaultMoveBarRGBA(hostBar, HOST_BAR_TEX_W, HOST_BAR_TEX_H);
            for (int y = 0; y < HOST_OUTLINE_TEX_H; y++) {
                memcpy(ctx->hostAtlasBuf + ((size_t)y * HOST_ATLAS_W) * 4,
                       hostOutline + ((size_t)y * HOST_OUTLINE_TEX_W) * 4,
                       (size_t)HOST_OUTLINE_TEX_W * 4);
            }
            int yOff = (HOST_ATLAS_H - HOST_BAR_TEX_H) / 2;
            for (int y = 0; y < HOST_BAR_TEX_H; y++) {
                int dstY = yOff + (HOST_BAR_TEX_H - 1 - y);
                memcpy(ctx->hostAtlasBuf + ((size_t)dstY * HOST_ATLAS_W + HOST_OUTLINE_TEX_W) * 4,
                       hostBar + ((size_t)y * HOST_BAR_TEX_W) * 4,
                       (size_t)HOST_BAR_TEX_W * 4);
            }
            int ok = uploadArt(ctx, ctx->outlineSwapchain, ctx->outlineImages,
                               ctx->hostAtlasBuf, HOST_ATLAS_W, HOST_ATLAS_H);
            ctx->outlineReady = ok;
            ctx->hostBarReady = ok;
        }
        free(hostOutline);
        free(hostBar);
    }
    else {
        unsigned char* outline = calloc(OUTLINE_TEX * OUTLINE_TEX * 4, 1);
        if (outline != NULL) {
            // Rounded rectangle border, used to mark the hovered and the selected
            // cell in the picker
            const float radius = 16.0f;
            const float border = 2.5f;
            const float half = OUTLINE_TEX * 0.5f;
            for (int y = 0; y < OUTLINE_TEX; y++) {
                for (int x = 0; x < OUTLINE_TEX; x++) {
                    // Signed distance to a rounded rectangle, so the ring is just
                    // the pixels whose distance is under the border width
                    float qx = fabsf(x + 0.5f - half) - (half - radius);
                    float qy = fabsf(y + 0.5f - half) - (half - radius);
                    float mx = qx > 0.0f ? qx : 0.0f;
                    float my = qy > 0.0f ? qy : 0.0f;
                    float outside = sqrtf(mx * mx + my * my);
                    float inside = (qx > qy ? qx : qy);
                    if (inside > 0.0f) {
                        inside = 0.0f;
                    }
                    float dist = fabsf(outside + inside);

                    unsigned char a = (unsigned char)(edgeAlpha(dist, border) * 255.0f);
                    unsigned char* p = outline + ((y * OUTLINE_TEX) + x) * 4;
                    p[0] = p[1] = p[2] = a;
                    p[3] = a;
                }
            }
            ctx->outlineReady = uploadArt(ctx, ctx->outlineSwapchain, ctx->outlineImages,
                                          outline, OUTLINE_TEX, OUTLINE_TEX);
            free(outline);
        }
    }

    // The dot a settings slider is dragged by. Round and centred, so like the
    // bar it does not care which way up it is uploaded.
    unsigned char* thumb = calloc(COG_THUMB_TEX * COG_THUMB_TEX * 4, 1);
    if (thumb != NULL) {
        const float thumbMid = COG_THUMB_TEX * 0.5f;
        const float thumbR = COG_THUMB_TEX * 0.42f;
        for (int y = 0; y < COG_THUMB_TEX; y++) {
            for (int x = 0; x < COG_THUMB_TEX; x++) {
                float dx = x + 0.5f - thumbMid, dy = y + 0.5f - thumbMid;
                float d = sqrtf(dx * dx + dy * dy);
                unsigned char* p = thumb + ((y * COG_THUMB_TEX) + x) * 4;
                unsigned char a = (unsigned char)(edgeAlpha(d, thumbR) * 235.0f);
                p[0] = p[1] = p[2] = a;
                p[3] = a;
            }
        }
    }

    int barOk = !xrSwapchainWantLegacyBar(ctx->sessionKind)
            || uploadArt(ctx, ctx->barSwapchain, ctx->barImages, bar, BAR_TEX_W, BAR_TEX_H);
    if (thumb != NULL) {
        if (ctx->cogThumbSwapchain != XR_NULL_HANDLE) {
            ctx->cogThumbReady = uploadArt(ctx, ctx->cogThumbSwapchain, ctx->cogThumbImages,
                                           thumb, COG_THUMB_TEX, COG_THUMB_TEX);
        }
        free(thumb);
    }
    int cornerOk = uploadArt(ctx, ctx->cornerSwapchain, ctx->cornerImages, corner,
                             CORNER_TEX_W, CORNER_TEX_H);
    ctx->handleArtReady = barOk && cornerOk;

    // Static premultiplied dark translucent backdrop for "调暗" passthrough dimming
    unsigned char* dimmer = calloc((size_t)DIMMER_TEX * DIMMER_TEX * 4, 1);
    if (dimmer != NULL) {
        for (int i = 0; i < DIMMER_TEX * DIMMER_TEX; i++) {
            dimmer[i * 4 + 3] = DIMMER_ALPHA_BYTE;
        }
        ctx->dimmerArtReady = uploadArt(ctx, ctx->dimmerSwapchain, ctx->dimmerImages,
                                        dimmer, DIMMER_TEX, DIMMER_TEX);
        free(dimmer);
    }

    // R3: Render static ground-reference atlas ONCE at session startup behind the launch splash:
    // - [0..1024, 0..1024): 28 m x 28 m floor grid (1 m cells) with smooth radial fade out by 14 m
    // - [0..512, 1024..1280): soft floor contact glow + bright tapered under-screen bar
    // Both regions are Y-symmetric with zero alpha at borders and premultiplied RGBA8.
    if (sessionHasPalette(ctx) && ctx->groundSwapchain != XR_NULL_HANDLE) {
        unsigned char* ground = calloc((size_t)GROUND_TEX_W * GROUND_TEX_H * 4, 1);
        if (ground != NULL) {
            const float halfM = SCREEN_GROUND_GRID_SIZE_M * 0.5f;
            const float pxPerM = (float)GROUND_GRID_TEX / SCREEN_GROUND_GRID_SIZE_M;
            const float lineHalfPx = 0.85f;
            for (int y = 0; y < GROUND_GRID_TEX; y++) {
                float wz = ((y + 0.5f) / (float)GROUND_GRID_TEX - 0.5f) * SCREEN_GROUND_GRID_SIZE_M;
                float cz = fabsf(wz - roundf(wz)) * pxPerM;
                for (int x = 0; x < GROUND_GRID_TEX; x++) {
                    float wx = ((x + 0.5f) / (float)GROUND_GRID_TEX - 0.5f)
                            * SCREEN_GROUND_GRID_SIZE_M;
                    float cx = fabsf(wx - roundf(wx)) * pxPerM;
                    float r = sqrtf(wx * wx + wz * wz);
                    if (r >= halfM - 0.15f) {
                        continue;
                    }
                    float dMin = cx < cz ? cx : cz;
                    float lineCov = edgeAlpha(dMin, lineHalfPx);
                    if (lineCov <= 0.001f) {
                        continue;
                    }
                    // Smoothstep radial fade from 3.5 m out to 13.8 m (hits 0 before quad edge)
                    float rt = (r - 3.5f) / (SCREEN_GROUND_GRID_FADE_M - 3.7f);
                    if (rt < 0.0f) rt = 0.0f;
                    if (rt > 1.0f) rt = 1.0f;
                    float radialFade = 1.0f - (rt * rt * (3.0f - 2.0f * rt));
                    float a = lineCov * radialFade * 0.24f;
                    unsigned char* p = ground + (((size_t)y * GROUND_TEX_W) + x) * 4;
                    p[0] = (unsigned char)(0.70f * a * 255.0f + 0.5f);
                    p[1] = (unsigned char)(0.80f * a * 255.0f + 0.5f);
                    p[2] = (unsigned char)(0.94f * a * 255.0f + 0.5f);
                    p[3] = (unsigned char)(a * 255.0f + 0.5f);
                }
            }

            // Bottom region: under-screen line + soft contact glow at [0..512, 1024..1280)
            const float uMargin = (1.0f - SCREEN_GROUND_LINE_SPAN_FRAC) * 0.5f;
            const float uMin = uMargin;
            const float uMax = 1.0f - uMargin;
            for (int y = 0; y < GROUND_CONTACT_TEX_H; y++) {
                float v = (y + 0.5f) / (float)GROUND_CONTACT_TEX_H;
                float dv = (v - 0.5f) * 2.0f; // [-1, +1]
                // Smooth fade to 0 at top/bottom texture border
                float vEdge = 1.0f - fabsf(dv);
                float vWin = vEdge < 0.08f ? (vEdge / 0.08f) : 1.0f;
                for (int x = 0; x < GROUND_CONTACT_TEX_W; x++) {
                    float u = (x + 0.5f) / (float)GROUND_CONTACT_TEX_W;
                    float uEdge = u < 0.5f ? u : (1.0f - u);
                    float uWin = uEdge < 0.04f ? (uEdge / 0.04f) : 1.0f;
                    float clampedU = u < uMin ? uMin : (u > uMax ? uMax : u);
                    float duNorm = (u - clampedU) / (uMargin > 1e-4f ? uMargin : 0.1f); // 0 on bar, 1 at edge
                    // Soft elliptical Gaussian contact glow around the bar
                    float g2 = duNorm * duNorm * 2.6f + dv * dv * 3.4f;
                    float glowA = expf(-g2) * 0.34f * uWin * vWin;
                    float outR = 0.54f * glowA;
                    float outG = 0.78f * glowA;
                    float outB = 1.00f * glowA;
                    float outA = glowA;
                    // Crisp luminous under-screen bar spanning exact [uMin..uMax] at v = 0.5
                    float tSeg = (clampedU - uMin) / (uMax - uMin);
                    float endTaper = 1.0f;
                    if (tSeg < 0.04f) endTaper = tSeg / 0.04f;
                    else if (tSeg > 0.96f) endTaper = (1.0f - tSeg) / 0.04f;
                    float dxPx = fabsf(u - clampedU) * (float)GROUND_CONTACT_TEX_W;
                    float dyPx = fabsf(v - 0.5f) * (float)GROUND_CONTACT_TEX_H;
                    float dBarPx = sqrtf(dxPx * dxPx + dyPx * dyPx);
                    float barCov = edgeAlpha(dBarPx, 2.2f);
                    float barA = barCov * (0.65f + 0.35f * endTaper) * 0.90f * uWin * vWin;
                    if (barA > 0.001f) {
                        outR = 0.88f * barA + outR * (1.0f - barA);
                        outG = 0.96f * barA + outG * (1.0f - barA);
                        outB = 1.00f * barA + outB * (1.0f - barA);
                        outA = barA + outA * (1.0f - barA);
                    }
                    if (outA <= 0.002f) {
                        continue;
                    }
                    unsigned char* p = ground
                            + (((size_t)(GROUND_GRID_TEX + y) * GROUND_TEX_W) + x) * 4;
                    p[0] = (unsigned char)(outR * 255.0f + 0.5f);
                    p[1] = (unsigned char)(outG * 255.0f + 0.5f);
                    p[2] = (unsigned char)(outB * 255.0f + 0.5f);
                    p[3] = (unsigned char)(outA * 255.0f + 0.5f);
                }
            }
            ctx->groundArtReady = uploadArt(ctx, ctx->groundSwapchain, ctx->groundImages,
                                            ground, GROUND_TEX_W, GROUND_TEX_H);
            free(ground);
        }
    }

    free(bar);
    free(corner);
}

// Has to run on the frame loop with the session going. Waiting on a swapchain
// image at init time blocks until the runtime is ready to hand one over, which
// on a session that has not begun is never, and the whole session hangs behind
// it with the shell stuck on its loading screen.
int uploadPointerArt(XrCtx* ctx) {
    unsigned char* px = calloc(PTR_TEX_W * PTR_TEX_H * 4, 1);
    if (px == NULL) {
        return 0;
    }

    const float half = PTR_TEX_W * 0.5f;
    for (int y = 0; y < PTR_BEAM_H; y++) {
        // Fades at both ends. Which end of the texture meets the hand depends
        // on how the runtime orients the image, and symmetric art does not care
        float along = (y + 0.5f) / PTR_BEAM_H;
        float edge = along < 0.5f ? along : 1.0f - along;
        float lengthFade = edge < 0.12f ? edge / 0.12f : 1.0f;
        for (int x = 0; x < PTR_TEX_W; x++) {
            float r = fabsf((x + 0.5f) - half) / half;
            float t = r * 3.2f;
            float a = expf(-t * t) * lengthFade;
            unsigned char* p = px + ((y * PTR_TEX_W) + x) * 4;
            unsigned char lit = (unsigned char)(a * 255.0f + 0.5f);
            p[0] = lit;
            p[1] = lit;
            p[2] = lit;
            p[3] = lit;
        }
    }

    for (int y = 0; y < PTR_DOT_H; y++) {
        for (int x = 0; x < PTR_TEX_W; x++) {
            float dx = ((x + 0.5f) - half) / half;
            float dy = ((y + 0.5f) - PTR_DOT_H * 0.5f) / (PTR_DOT_H * 0.5f);
            float r = sqrtf(dx * dx + dy * dy);
            // Solid core with a soft edge, and a darker rim so it stays
            // visible against a bright picture
            float a = r < 0.45f ? 1.0f : (r < 0.75f ? (0.75f - r) / 0.30f : 0.0f);
            float shade = r < 0.35f ? 1.0f : 0.25f;
            unsigned char* p = px + (((PTR_BEAM_H + y) * PTR_TEX_W) + x) * 4;
            unsigned char lit = (unsigned char)(a * 255.0f * shade + 0.5f);
            p[0] = lit;
            p[1] = lit;
            p[2] = lit;
            p[3] = (unsigned char)(a * 255.0f + 0.5f);
        }
    }

    // Q8/S9 (§6.3): Orientation-independent near-ray beam strip below the dot — Y-symmetric
    // Gaussian cross-section with hand->tip 10% alpha fade strictly along +X (width).
    paletteFillNearBeamStripRgba(px + (PTR_NEAR_BEAM_Y * PTR_TEX_W) * 4,
                                 PTR_TEX_W, PTR_NEAR_BEAM_H);

    uint32_t index = 0;
    XrSwapchainImageAcquireInfo acquire = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
    if (checkXr(xrAcquireSwapchainImage(ctx->pointerSwapchain, &acquire, &index),
                "acquire pointer image")) {
        XrSwapchainImageWaitInfo wait = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
        wait.timeout = XR_INFINITE_DURATION;
        xrWaitSwapchainImage(ctx->pointerSwapchain, &wait);

        glBindTexture(GL_TEXTURE_2D, ctx->pointerImages[index].image);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, PTR_TEX_W, PTR_TEX_H,
                        GL_RGBA, GL_UNSIGNED_BYTE, px);
        glBindTexture(GL_TEXTURE_2D, 0);

        XrSwapchainImageReleaseInfo release = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
        xrReleaseSwapchainImage(ctx->pointerSwapchain, &release);
        // Drawn once and submitted from then on, the art never changes
        ctx->pointerArtReady = 1;
    }

    free(px);
    if (ctx->pointerArtReady) {
        buildHandleArt(ctx);
    }
    return ctx->pointerArtReady;
}

// Whether a direct buffer from Java holds a whole width x height RGBA image.
// One that is not direct or comes up short is refused rather than read past.
static int artBufferFits(JNIEnv* env, jobject buffer, const void* px, int width, int height) {
    jlong need = (jlong)width * height * 4;
    jlong have = (*env)->GetDirectBufferCapacity(env, buffer);
    if (px == NULL || have < need) {
        LOGW("art of %dx%d refused: its buffer holds %lld of the %lld bytes", width, height,
             (long long)have, (long long)need);
        return 0;
    }
    return 1;
}

// One sheet of art drawn in Java, a direct buffer of RGBA rows running top
// down. A sheet that never arrived leaves the swapchain and its ready flag as
// they were, so a panel that failed to draw is simply not shown.
static void uploadSheet(JNIEnv* env, XrCtx* ctx, jobject buffer, XrSwapchain chain,
                        XrSwapchainImageOpenGLESKHR* images, int width, int height,
                        int* ready) {
    if (buffer == NULL) {
        return;
    }
    const unsigned char* px = (*env)->GetDirectBufferAddress(env, buffer);
    if (artBufferFits(env, buffer, px, width, height)) {
        *ready = uploadFlipped(ctx, chain, images, px, width, height);
    }
}

// A sheet from Java kept in memory the way it goes up, rows flipped, in a
// slot made the first time one arrives for it. Says whether it was kept: one
// that never arrived or will not fit leaves the slot as it was.
static int keepSheet(JNIEnv* env, jobject buffer, unsigned char** slot, int width, int height) {
    if (buffer == NULL) {
        return 0;
    }
    const unsigned char* px = (*env)->GetDirectBufferAddress(env, buffer);
    if (!artBufferFits(env, buffer, px, width, height)) {
        return 0;
    }
    size_t stride = (size_t)width * 4;
    if (*slot == NULL) {
        *slot = malloc(stride * height);
        if (*slot == NULL) {
            LOGE("no memory to keep a sheet of %dx%d", width, height);
            return 0;
        }
    }
    for (int y = 0; y < height; y++) {
        memcpy(*slot + stride * y, px + stride * (height - 1 - y), stride);
    }
    return 1;
}

// Puts one kept sheet up in a chain that shows one of several, unless it is
// the one up already. Every image of the chain may be handed to the
// compositor, so it is always the whole sheet. One that will not go up is not
// ready any more, so its layer stays out rather than showing another sheet.
static int showSheet(XrCtx* ctx, XrSwapchain chain, XrSwapchainImageOpenGLESKHR* images,
                     unsigned char* const* sheets, int* ready, int which, int* shown,
                     int width, int height) {
    if (!ready[which] || sheets[which] == NULL) {
        return 0;
    }
    if (*shown == which) {
        return 1;
    }
    if (!uploadArt(ctx, chain, images, sheets[which], width, height)) {
        ready[which] = 0;
        *shown = -1;
        return 0;
    }
    *shown = which;
    return 1;
}

// Frame loop only, with the context current, like every other upload
int showCogArt(XrCtx* ctx, int art) {
    if (art < 0 || art >= COG_ART_COUNT) {
        return 0;
    }
    return showSheet(ctx, ctx->cogPanelSwapchain, ctx->cogPanelImages, ctx->cogPanelPixels,
                     ctx->cogPanelReady, art, &ctx->cogArtShown, COG_TEX_W, COG_TEX_H);
}

int showKbSheet(XrCtx* ctx, int state) {
    if (state < 0 || state >= KB_STATE_COUNT) {
        return 0;
    }
    return showSheet(ctx, ctx->kbPanelSwapchain, ctx->kbPanelImages, ctx->kbPanelPixels,
                     ctx->kbPanelReady, state, &ctx->kbStateShown, KB_TEX_W, KB_TEX_H);
}

int showExitSheet(XrCtx* ctx, int zone) {
    if (zone < 0 || zone >= EXIT_ART_COUNT) {
        return 0;
    }
    return showSheet(ctx, ctx->exitPromptSwapchain, ctx->exitPromptImages,
                     ctx->exitPromptPixels, ctx->exitPromptReady, zone, &ctx->exitArtShown,
                     EXIT_TEX_W, EXIT_TEX_H);
}

// One face of a button along the bar into its cell of the kept texture, made
// the first time a face arrives. Says whether it was written.
static int putButtonFace(JNIEnv* env, XrCtx* ctx, jobject buffer, int cell) {
    if (buffer == NULL || ctx->buttonSwapchain == XR_NULL_HANDLE) {
        return 0;
    }
    const unsigned char* px = (*env)->GetDirectBufferAddress(env, buffer);
    if (!artBufferFits(env, buffer, px, BUTTON_TEX, BUTTON_TEX)) {
        return 0;
    }
    if (ctx->buttonAtlas == NULL) {
        ctx->buttonAtlas = calloc((size_t)BTN_ATLAS_W * BTN_ATLAS_H * 4, 1);
        if (ctx->buttonAtlas == NULL) {
            LOGE("no memory for the bar's buttons");
            return 0;
        }
    }
    return buttonCellPut(ctx->buttonAtlas, cell, px);
}

// The whole of the buttons' texture up again, every face in it
static int uploadButtons(XrCtx* ctx) {
    return ctx->buttonAtlas != NULL
            && uploadArt(ctx, ctx->buttonSwapchain, ctx->buttonImages, ctx->buttonAtlas,
                         BTN_ATLAS_W, BTN_ATLAS_H);
}

// A button with one face, its ready flag left as it was when none arrived
static void uploadButton(JNIEnv* env, XrCtx* ctx, jobject buffer, int cell, int* ready) {
    if (putButtonFace(env, ctx, buffer, cell)) {
        *ready = uploadButtons(ctx);
    }
}

// A switch's two faces, off in its cell and on in the next, both or neither
static int uploadSwitch(JNIEnv* env, XrCtx* ctx, jobject off, jobject on, int cell) {
    int put = putButtonFace(env, ctx, off, cell);
    put = putButtonFace(env, ctx, on, cell + 1) && put;
    return put && uploadButtons(ctx);
}

// The kept sheets and the buttons' texture, at the end of the session
void freeArtSheets(XrCtx* ctx) {
    for (int art = 0; art < COG_ART_COUNT; art++) {
        free(ctx->cogPanelPixels[art]);
        ctx->cogPanelPixels[art] = NULL;
    }
    for (int state = 0; state < KB_STATE_COUNT; state++) {
        free(ctx->kbPanelPixels[state]);
        ctx->kbPanelPixels[state] = NULL;
    }
    for (int sheet = 0; sheet < EXIT_ART_COUNT; sheet++) {
        free(ctx->exitPromptPixels[sheet]);
        ctx->exitPromptPixels[sheet] = NULL;
    }
    free(ctx->buttonAtlas);
    ctx->buttonAtlas = NULL;
    free(ctx->readoutFlipBuf);
    ctx->readoutFlipBuf = NULL;
    free(ctx->paletteFlipBuf);
    ctx->paletteFlipBuf = NULL;
    free(ctx->dockFlipBuf);
    ctx->dockFlipBuf = NULL;
    free(ctx->subtitleFlipBuf);
    ctx->subtitleFlipBuf = NULL;
    free(ctx->stickBadgeFlipBuf);
    ctx->stickBadgeFlipBuf = NULL;
    free(ctx->hostAtlasBuf);
    ctx->hostAtlasBuf = NULL;
}

// The thumbnail grid and the button that opens it, both drawn as Bitmaps in
// Java. Same frame loop rule as the rest of the art. Flipped on the way in,
// since a Bitmap runs top down and a texture does not. Java says how many
// cells it filled, and any past those are blank tiles.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadPicker(JNIEnv* env, jobject thiz,
                                                               jlong handle, jobject grid,
                                                               jobject button, jint cells) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    ctx->pickerCells = cells < 0 ? 0 : (cells > PICKER_CELLS ? PICKER_CELLS : cells);
    uploadSheet(env, ctx, grid, ctx->pickerSwapchain, ctx->pickerImages,
                PICKER_TEX_W, PICKER_TEX_H, &ctx->pickerReady);
    uploadButton(env, ctx, button, BTN_CELL_ENV, &ctx->envButtonReady);
    LOGI("picker art %s, button %s, %d of %d cells", ctx->pickerReady ? "ready" : "missing",
         ctx->envButtonReady ? "ready" : "missing", ctx->pickerCells, PICKER_CELLS);
}

// One settings panel sheet, handed over individually in COG_ART_ order so Java
// can reuse a single staging buffer instead of holding all 13 sheets (~25.6 MB)
// on the Java heap at once.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadCogSheet(JNIEnv* env, jobject thiz,
                                                                 jlong handle, jint art,
                                                                 jobject sheet) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || !xrSwapchainWantLegacyBar(ctx->sessionKind)
            || sheet == NULL || art < 0 || art >= COG_ART_COUNT) {
        return;
    }
    if (keepSheet(env, sheet, &ctx->cogPanelPixels[art], COG_TEX_W, COG_TEX_H)) {
        ctx->cogPanelReady[art] = ctx->cogPanelSwapchain != XR_NULL_HANDLE;
        if (art == ctx->cogArtShown) {
            ctx->cogArtShown = -1;
            showCogArt(ctx, art);
        }
    }
}

// The cog button that opens the settings panel, uploaded once the cog sheets
// have been streamed across.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadCogButton(JNIEnv* env, jobject thiz,
                                                                  jlong handle, jobject button) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    uploadButton(env, ctx, button, BTN_CELL_COG, &ctx->cogButtonReady);
    int ready = 0;
    for (int art = 0; art < COG_ART_COUNT; art++) {
        ready += ctx->cogPanelReady[art] ? 1 : 0;
    }
    LOGI("cog sheets %d of %d ready, button %s", ready, COG_ART_COUNT,
         ctx->cogButtonReady ? "ready" : "missing");
}

// The strip of values beside the Room or Picture tab's tracks, drawn in Java
// whenever the frame before said one of them had moved, and the values it was
// drawn with. The panel only shows it while those are still the values in
// force.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadCogReadout(JNIEnv* env, jobject thiz,
                                                                   jlong handle, jobject strip,
                                                                   jintArray values) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || strip == NULL || values == NULL
            || (*env)->GetArrayLength(env, values) < READOUT_VALUES) {
        return;
    }
    int drawn[READOUT_VALUES];
    (*env)->GetIntArrayRegion(env, values, 0, READOUT_VALUES, drawn);
    uploadSheet(env, ctx, strip, ctx->cogReadoutSwapchain, ctx->cogReadoutImages,
                COG_READOUT_TEX_W, COG_READOUT_TEX_H, &ctx->cogReadoutReady);
    memcpy(ctx->cogReadoutDrawn, drawn, sizeof(drawn));
}

// The marks on the display tab's cells, drawn in Java the frame one of them
// moved, so the strip is up to date by the time the frame that moved it ends
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadCogMarks(JNIEnv* env, jobject thiz,
                                                                 jlong handle, jobject strip) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || strip == NULL) {
        return;
    }
    uploadSheet(env, ctx, strip, ctx->cogMarksSwapchain, ctx->cogMarksImages, COG_MARKS_TEX_W,
                COG_MARKS_TEX_H, &ctx->cogMarksReady);
}

// The clock line over the settings panel, drawn in Java when the panel comes
// up and whenever the minute or the battery moves while it is
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadCogClock(JNIEnv* env, jobject thiz,
                                                                 jlong handle, jobject strip) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || strip == NULL) {
        return;
    }
    uploadSheet(env, ctx, strip, ctx->cogClockSwapchain, ctx->cogClockImages, COG_CLOCK_TEX_W,
                COG_CLOCK_TEX_H, &ctx->cogClockReady);
}

// Keyboard button and key layout (rectangles and codes per state). The four
// keyboard art sheets themselves arrive one at a time via nativeUploadKeyboardSheet
// so Java only keeps one staging buffer alive at a time.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadKeyboardMeta(JNIEnv* env, jobject thiz,
                                                                     jlong handle,
                                                                     jobject buttonIcon,
                                                                     jfloatArray keyRects,
                                                                     jobjectArray codes) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }

    uploadButton(env, ctx, buttonIcon, BTN_CELL_KB, &ctx->kbButtonReady);

    if (keyRects != NULL && codes != NULL
            && (*env)->GetArrayLength(env, codes) >= KB_STATE_COUNT) {
        jintArray tables[KB_STATE_COUNT];
        int count = (*env)->GetArrayLength(env, keyRects) / 4;
        int ok = 1;
        for (int state = 0; state < KB_STATE_COUNT; state++) {
            tables[state] = (jintArray)(*env)->GetObjectArrayElement(env, codes, state);
            if (tables[state] == NULL) {
                ok = 0;
                continue;
            }
            int length = (*env)->GetArrayLength(env, tables[state]);
            if (length < count) {
                count = length;
            }
        }
        if (count > KB_MAX_KEYS) {
            LOGW("keyboard layout has %d keys, keeping the first %d", count, KB_MAX_KEYS);
            count = KB_MAX_KEYS;
        }
        if (ok) {
            (*env)->GetFloatArrayRegion(env, keyRects, 0, count * 4, ctx->kbKeyRects);
            for (int state = 0; state < KB_STATE_COUNT; state++) {
                (*env)->GetIntArrayRegion(env, tables[state], 0, count, ctx->kbCodes[state]);
            }
            ctx->kbKeyCount = count;
        }
        for (int state = 0; state < KB_STATE_COUNT; state++) {
            if (tables[state] != NULL) {
                (*env)->DeleteLocalRef(env, tables[state]);
            }
        }
    }

    int ready = 0;
    for (int state = 0; state < KB_STATE_COUNT; state++) {
        ready += ctx->kbPanelReady[state] ? 1 : 0;
    }
    LOGI("keyboard art %d of %d sheets ready, button %s, %d keys", ready, KB_STATE_COUNT,
         ctx->kbButtonReady ? "ready" : "missing", ctx->kbKeyCount);
}

// One keyboard sheet drawn (initial load or redrawn with lit modifiers).
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadKeyboardSheet(JNIEnv* env, jobject thiz,
                                                                       jlong handle, jint state,
                                                                       jobject sheet) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || !xrSwapchainWantLegacyBar(ctx->sessionKind)
            || sheet == NULL || state < 0 || state >= KB_STATE_COUNT) {
        return;
    }
    if (keepSheet(env, sheet, &ctx->kbPanelPixels[state], KB_TEX_W, KB_TEX_H)) {
        ctx->kbPanelReady[state] = ctx->kbPanelSwapchain != XR_NULL_HANDLE;
        if (state == ctx->kbStateShown) {
            ctx->kbStateShown = -1;
            showKbSheet(ctx, state);
        }
    }
}

// One sheet of the exit prompt, handed over in EXIT_ZONE_ order.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadExitSheet(JNIEnv* env, jobject thiz,
                                                                  jlong handle, jint sheet,
                                                                  jobject pixels) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || !xrSwapchainWantLegacyBar(ctx->sessionKind)
            || pixels == NULL || sheet < 0 || sheet >= EXIT_ART_COUNT) {
        return;
    }
    if (keepSheet(env, pixels, &ctx->exitPromptPixels[sheet], EXIT_TEX_W, EXIT_TEX_H)) {
        ctx->exitPromptReady[sheet] = ctx->exitPromptSwapchain != XR_NULL_HANDLE;
        if (sheet == ctx->exitArtShown) {
            ctx->exitArtShown = -1;
            showExitSheet(ctx, sheet);
        }
    }
}

// The exit button and completion marker for the streamed panel art pipeline.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadExitButton(JNIEnv* env, jobject thiz,
                                                                   jlong handle, jobject button,
                                                                   jboolean markComplete) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    uploadButton(env, ctx, button, BTN_CELL_EXIT, &ctx->exitButtonReady);
    if (markComplete) {
        // The last of the panels' art to arrive, so the splash has stopped waiting
        // on them whatever made it up
        ctx->panelArtArrived = 1;
        LOGI("exit button %s, prompt %s, %s and %s",
             ctx->exitButtonReady ? "ready" : "missing",
             ctx->exitPromptReady[EXIT_ZONE_NONE] ? "ready" : "missing",
             ctx->exitPromptReady[EXIT_ZONE_EXIT] ? "ready" : "missing",
             ctx->exitPromptReady[EXIT_ZONE_CANCEL] ? "ready" : "missing");
    }
}

// The environment loader failed before the last of the panels' art, so the
// exit button that marks it complete is never coming: the splash stops
// waiting on the panels now rather than at its ceiling. What did go up stays.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativePanelArtGaveUp(JNIEnv* env, jobject thiz,
                                                                 jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || ctx->panelArtArrived) {
        return;
    }
    ctx->panelArtArrived = 1;
    LOGEV("panel art gave up: the environment loader failed, the splash stops waiting on it");
}

// The report sheet drawn again, with what is in its fields now. Java only
// hands over a sheet drawn for the opening that is up. Lazily allocates
// reportSwapchain so sessions that never open the report form pay 0 swapchains.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadReport(JNIEnv* env, jobject thiz,
                                                               jlong handle, jobject sheet) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || sheet == NULL || !ctx->reportOpen) {
        return;
    }
    if (ctx->reportSwapchain == XR_NULL_HANDLE && ctx->session != XR_NULL_HANDLE) {
        if (!createArtSwapchain(ctx, REPORT_TEX_W, REPORT_TEX_H, "create report swapchain",
                                &ctx->reportSwapchain, &ctx->reportImages,
                                &ctx->reportImageCount)) {
            return;
        }
    }
    uploadSheet(env, ctx, sheet, ctx->reportSwapchain, ctx->reportImages, REPORT_TEX_W,
                REPORT_TEX_H, &ctx->reportReady);
}

// Whether the report's note and address will do, which Send waits on. Java
// says so whenever it changes, on the frame loop.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetReportSend(JNIEnv* env, jobject thiz,
                                                                jlong handle, jboolean ready) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx != NULL) {
        ctx->reportSendReady = ready;
    }
}

// The launch splash's sheet, every number of dots one under the other. Drawn
// before the session's first frame, so it is up from that frame on.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadSplash(JNIEnv* env, jobject thiz,
                                                               jlong handle, jobject sheet) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    uploadSheet(env, ctx, sheet, ctx->splashSwapchain, ctx->splashImages, SPLASH_TEX_W,
                SPLASH_TEX_H, &ctx->splashArtReady);
    LOGI("splash art %s", ctx->splashArtReady ? "ready" : "missing");
}

// The toast's words for the notice up now, drawn in Java the frame it went up.
// The layer only shows while the notice it was drawn for is the one up.
// Screen-adjust readout reuses the same swapchain but uploads only its spec
// 960x112 sub-region using a persistent flip buffer (zero malloc per update).
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadToast(JNIEnv* env, jobject thiz,
                                                              jlong handle, jobject sheet,
                                                              jint kind, jint arg) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || sheet == NULL) {
        return;
    }
    int prevKind = ctx->toastDrawnKind;
    if (kind == TOAST_SCREEN_READOUT) {
        const unsigned char* px = (*env)->GetDirectBufferAddress(env, sheet);
        if (!artBufferFits(env, sheet, px, READOUT_TEX_W, READOUT_TEX_H)) {
            return;
        }
        size_t stride = (size_t)READOUT_TEX_W * 4;
        if (ctx->readoutFlipBuf == NULL) {
            ctx->readoutFlipBuf = malloc(stride * READOUT_TEX_H);
            if (ctx->readoutFlipBuf == NULL) {
                return;
            }
        }
        for (int y = 0; y < READOUT_TEX_H; y++) {
            memcpy(ctx->readoutFlipBuf + stride * y,
                   px + stride * (READOUT_TEX_H - 1 - y), stride);
        }
        ctx->toastArtReady = uploadArt(ctx, ctx->toastSwapchain, ctx->toastImages,
                                       ctx->readoutFlipBuf, READOUT_TEX_W, READOUT_TEX_H);
        ctx->toastDrawnKind = kind;
        ctx->toastDrawnArg = arg;
        if (prevKind != TOAST_SCREEN_READOUT) {
            LOGEV("depth3d: screen readout toast up");
        }
        return;
    }
    uploadSheet(env, ctx, sheet, ctx->toastSwapchain, ctx->toastImages, TOAST_TEX_W,
                TOAST_TEX_H, &ctx->toastArtReady);
    ctx->toastDrawnKind = kind;
    ctx->toastDrawnArg = arg;
    LOGEV("toast up: kind %d, %d", kind, arg);
}

// A notice Java has to say, its words kept on that side under the number.
// Frame loop only, like everything else the board is touched from.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativePushNotice(JNIEnv* env, jobject thiz,
                                                             jlong handle, jint kind, jint arg) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx != NULL) {
        noticePush(&ctx->notices, kind, arg);
    }
}

// The 3D switch's two faces, off and on. Both or neither.
// Never called in a session without stereo, and refused in one all the same,
// since a switch with nothing to switch must never be ready.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadStereoButton(JNIEnv* env, jobject thiz,
                                                                     jlong handle, jobject off,
                                                                     jobject on) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || off == NULL || on == NULL || ctx->stereoMode == DEPTH_MODE_OFF) {
        return;
    }
    ctx->stereoButtonReady = uploadSwitch(env, ctx, off, on, BTN_CELL_STEREO);
    LOGI("3d button art %s", ctx->stereoButtonReady ? "ready" : "missing");
}

// The ray switch's two faces, off and on, both or neither
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadRayButton(JNIEnv* env, jobject thiz,
                                                                  jlong handle, jobject off,
                                                                  jobject on) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || off == NULL || on == NULL) {
        return;
    }
    ctx->rayButtonReady = uploadSwitch(env, ctx, off, on, BTN_CELL_RAY);
    LOGI("ray button art %s", ctx->rayButtonReady ? "ready" : "missing");
}

// Head aim's switch's two faces, off and on, both or neither
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadAimButton(JNIEnv* env, jobject thiz,
                                                                  jlong handle, jobject off,
                                                                  jobject on) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || off == NULL || on == NULL) {
        return;
    }
    ctx->aimButtonReady = uploadSwitch(env, ctx, off, on, BTN_CELL_AIM);
    LOGI("head aim button art %s", ctx->aimButtonReady ? "ready" : "missing");
}

// Gamepad mode's switch's two faces, pointer and gamepad, both or neither
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadPadButton(JNIEnv* env, jobject thiz,
                                                                  jlong handle, jobject off,
                                                                  jobject on) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || off == NULL || on == NULL) {
        return;
    }
    ctx->padButtonReady = uploadSwitch(env, ctx, off, on, BTN_CELL_PAD);
    LOGI("gamepad button art %s", ctx->padButtonReady ? "ready" : "missing");
}

// The hand lock hint's sheet, drawn once at the start of a session that may
// show it. Until it is up the hint waits, since a modal nobody can see would
// swallow every press. Lazily creates hintSwapchain only when hand tracking is
// enabled and the hint art is actually uploaded.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadHandHint(JNIEnv* env, jobject thiz,
                                                                 jlong handle, jobject sheet) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || sheet == NULL || !ctx->handsEnabled) {
        return;
    }
    if (ctx->hintSwapchain == XR_NULL_HANDLE && ctx->session != XR_NULL_HANDLE) {
        if (!createArtSwapchain(ctx, HINT_TEX_W, HINT_TEX_H, "create hand lock hint swapchain",
                                &ctx->hintSwapchain, &ctx->hintImages, &ctx->hintImageCount)) {
            return;
        }
    }
    uploadSheet(env, ctx, sheet, ctx->hintSwapchain, ctx->hintImages, HINT_TEX_W, HINT_TEX_H,
                &ctx->hintReady);
    LOGI("hand lock hint art %s", ctx->hintReady ? "ready" : "missing");
}

// Seed the Stream quick-menu cell selections (resolution, bitrate, mouse)
// from the current preferences before the first frame.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetStreamOptions(JNIEnv* env, jobject thiz,
                                                                   jlong handle, jint resCell,
                                                                   jint bitrateCell,
                                                                   jint mouseCell) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    ctx->streamResCell = (resCell >= 0 && resCell < COG_STREAM_RES_CELLS) ? resCell : -1;
    ctx->streamBitrateCell = (bitrateCell >= 0 && bitrateCell < COG_STREAM_BITRATE_CELLS)
            ? bitrateCell : -1;
    ctx->streamMouseCell = (mouseCell >= 0 && mouseCell < COG_STREAM_MOUSE_CELLS) ? mouseCell : 0;
}

// Which room a picker cell puts up, 0 for a cell that is not a room. The one
// place the two numberings meet: Java names a room by its cell, and a baked
// room's assets arrive tagged the same way.
int roomStyleForCell(int cell) {
    if (cell == ENV_CELL_HOME_THEATER) {
        return ROOM_STYLE_THEATER;
    }
    if (cell == ENV_CELL_GRAND_CINEMA) {
        return ROOM_STYLE_GRAND_CINEMA;
    }
    if (cell == ENV_CELL_SYNTHWAVE) {
        return ROOM_STYLE_SYNTHWAVE;
    }
    return 0;
}

// The other way round, so a room's own setting goes back to Java under the
// cell that shows it, or -1 for no room
int roomCellForStyle(int style) {
    for (int cell = 0; cell < ENV_CELL_COUNT; cell++) {
        if (style > 0 && roomStyleForCell(cell) == style) {
            return cell;
        }
    }
    return -1;
}

// Which cell the picker is showing as chosen, so it survives a restart
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetEnvironment(JNIEnv* env, jobject thiz,
                                                                 jlong handle, jint choice) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    ctx->pickerChoice = choice;
    int style = roomStyleForCell(choice);
    if (style != ctx->roomStyle) {
        // What the hold on the room standing counts its grace from, and the
        // room it may hold: the one on screen as the pick moves off it, now
        // (this is not the frame loop, whose clock is from the last frame)
        int64_t now = nowNs();
        ctx->roomHoldStyle = ctx->roomReady ? roomShownAt(ctx, now) : 0;
        ctx->roomWantedSinceNs = now;
    }
    ctx->roomStyle = style;
    if (choice != ctx->loggedChoice) {
        ctx->loggedChoice = choice;
        LOGEV("environment %d, room %d", choice, roomEffective(ctx));
    }
}

// Pixels come from a Bitmap the stats are drawn into on the Java side, which
// is the only place Android will lay out text. Runs on the frame loop thread
// so the GL context is current, and only when the text actually changed.
// Lazily allocates overlaySwapchain only once the stats overlay is visible.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadOverlay(JNIEnv* env, jobject thiz,
                                                                jlong handle, jobject buffer,
                                                                jint width, jint height) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || buffer == NULL || width != OVERLAY_WIDTH || height != OVERLAY_HEIGHT) {
        return;
    }
    if (ctx->overlaySwapchain == XR_NULL_HANDLE) {
        if (!ctx->overlayVisible || ctx->session == XR_NULL_HANDLE) {
            return;
        }
        if (!createArtSwapchain(ctx, OVERLAY_WIDTH, OVERLAY_HEIGHT, "create overlay swapchain",
                                &ctx->overlaySwapchain, &ctx->overlayImages,
                                &ctx->overlayImageCount)) {
            return;
        }
    }
    void* pixels = (*env)->GetDirectBufferAddress(env, buffer);
    if (!artBufferFits(env, buffer, pixels, width, height)) {
        return;
    }

    if (uploadArt(ctx, ctx->overlaySwapchain, ctx->overlayImages, pixels, width, height)) {
        ctx->overlayHasContent = 1;
    }
}

// depth3d: the transport strip, drawn on the Java side like the stats. Frame
// loop thread, so the GL context is current.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadTransport(JNIEnv* env, jobject thiz,
                                                                  jlong handle, jobject buffer) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || ctx->transportSwapchain == XR_NULL_HANDLE || buffer == NULL) {
        return;
    }
    void* pixels = (*env)->GetDirectBufferAddress(env, buffer);
    if (!artBufferFits(env, buffer, pixels, TRANSPORT_WIDTH, TRANSPORT_HEIGHT)) {
        return;
    }
    if (uploadArt(ctx, ctx->transportSwapchain, ctx->transportImages, pixels,
                  TRANSPORT_WIDTH, TRANSPORT_HEIGHT)) {
        ctx->transportHasContent = 1;
    }
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetTransport(JNIEnv* env, jobject thiz,
                                                               jlong handle, jboolean visible) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx != NULL) {
        ctx->transportVisible = visible ? 1 : 0;
    }
}

// A local file has no host to type to or play a pad on, so those two buttons
// stay off the bar, which leaves room in the layer budget for the strip
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetLocalMedia(JNIEnv* env, jobject thiz,
                                                                jlong handle, jboolean on) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx != NULL) {
        ctx->localMedia = on ? 1 : 0;
        ctx->sessionKind = on ? SESSION_KIND_LOCAL_FILE : SESSION_KIND_MOONLIGHT;
        LOGI("local media %s: keyboard and gamepad buttons %s", on ? "on" : "off",
             on ? "hidden" : "shown");
    }
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetSessionKind(JNIEnv* env, jobject thiz,
                                                                 jlong handle, jint kind) {
    (void)env;
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx != NULL) {
        ctx->sessionKind = (kind == SESSION_KIND_LOCAL_FILE
                            || kind == SESSION_KIND_DREAMA_HOST)
                ? (int)kind : SESSION_KIND_MOONLIGHT;
        ctx->localMedia = (ctx->sessionKind == SESSION_KIND_LOCAL_FILE) ? 1 : 0;
        LOGI("session kind %d (localMedia=%d, palette=%d, remoteDesktop=%d)",
             ctx->sessionKind, ctx->localMedia, sessionHasPalette(ctx),
             sessionIsRemoteDesktop(ctx));
    }
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetPerfOverlayVisible(JNIEnv* env, jobject thiz,
                                                                        jlong handle,
                                                                        jboolean visible) {
    (void)env;
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx != NULL) {
        ctx->overlayVisible = visible ? 1 : 0;
    }
}

// depth3d G2: uploads the 1024x768 VR Quick Palette sheet on the frame loop
// using a persistent flip buffer (zero per-update malloc).
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadPalette(JNIEnv* env, jobject thiz,
                                                                jlong handle, jobject sheet) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || ctx->paletteSwapchain == XR_NULL_HANDLE || sheet == NULL) {
        return;
    }
    const unsigned char* px = (*env)->GetDirectBufferAddress(env, sheet);
    if (!artBufferFits(env, sheet, px, PALETTE_TEX_W, PALETTE_TEX_H)) {
        return;
    }
    size_t stride = (size_t)PALETTE_TEX_W * 4;
    if (ctx->paletteFlipBuf == NULL) {
        ctx->paletteFlipBuf = malloc(stride * PALETTE_TEX_H);
        if (ctx->paletteFlipBuf == NULL) {
            LOGE("depth3d: no memory for palette flip buffer");
            return;
        }
    }
    for (int y = 0; y < PALETTE_TEX_H; y++) {
        memcpy(ctx->paletteFlipBuf + stride * y,
               px + stride * (PALETTE_TEX_H - 1 - y), stride);
    }
    if (uploadArt(ctx, ctx->paletteSwapchain, ctx->paletteImages,
                  ctx->paletteFlipBuf, PALETTE_TEX_W, PALETTE_TEX_H)) {
        ctx->paletteArtReady = 1;
    }
}

// In local playback (both flat and immersive), the transport dock sits over
// the palette's top edge (DOCK_TEX_W x DOCK_TEX_H, rows top down like the
// palette's). Its swapchain is created lazily on the first upload (streaming
// sessions never allocate one); if creation fails that is latched, and in
// immersive playback the screen-attached bar stays up as a fallback. scrub
// says whether this sheet's seek track can be dragged on press.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadDock(JNIEnv* env, jobject thiz,
                                                             jlong handle, jobject sheet,
                                                             jboolean scrub) {
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || !sessionHasPalette(ctx) || sheet == NULL || ctx->dockSwapchainFailed) {
        return;
    }
    const unsigned char* px = (*env)->GetDirectBufferAddress(env, sheet);
    if (!artBufferFits(env, sheet, px, DOCK_TEX_W, DOCK_TEX_H)) {
        return;
    }
    if (ctx->dockSwapchain == XR_NULL_HANDLE) {
        if (!createArtSwapchain(ctx, DOCK_TEX_W, DOCK_TEX_H, "create dock swapchain",
                                &ctx->dockSwapchain, &ctx->dockImages, &ctx->dockImageCount)) {
            LOGW("depth3d: dock swapchain creation failed; the bar stays up round the viewer");
            ctx->dockSwapchainFailed = 1;
            return;
        }
        LOGI("depth3d: dock swapchain made, swapchains alive %d", ctx->swapchainsAlive);
    }
    size_t stride = (size_t)DOCK_TEX_W * 4;
    if (ctx->dockFlipBuf == NULL) {
        ctx->dockFlipBuf = malloc(stride * DOCK_TEX_H);
        if (ctx->dockFlipBuf == NULL) {
            LOGE("depth3d: no memory for dock flip buffer");
            return;
        }
    }
    for (int y = 0; y < DOCK_TEX_H; y++) {
        memcpy(ctx->dockFlipBuf + stride * y, px + stride * (DOCK_TEX_H - 1 - y), stride);
    }
    if (uploadArt(ctx, ctx->dockSwapchain, ctx->dockImages, ctx->dockFlipBuf,
                  DOCK_TEX_W, DOCK_TEX_H)) {
        ctx->dockArtReady = 1;
        ctx->dockScrub = scrub ? 1 : 0;
    }
}

// depth3d G3: uploads the 1440x400 single-layer static subtitle sheet on the render thread.
// Lazily allocates subtitleSwapchain strictly for localMedia on first actual subtitle display
// (PC streaming and videos without subtitles allocate 0 bytes). Latches failure without retry spam.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadSubtitle(JNIEnv* env, jobject thiz,
                                                                 jlong handle, jobject sheet,
                                                                 jint cueId) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || !ctx->localMedia || sheet == NULL
            || atomic_load_explicit(&ctx->subtitleSwapchainFailed, memory_order_relaxed)) {
        return;
    }
    const unsigned char* px = (*env)->GetDirectBufferAddress(env, sheet);
    if (!artBufferFits(env, sheet, px, SUBTITLE_TEX_W, SUBTITLE_TEX_H)) {
        return;
    }
    if (ctx->subtitleSwapchain == XR_NULL_HANDLE) {
        if (!createArtSwapchain(ctx, SUBTITLE_TEX_W, SUBTITLE_TEX_H,
                                "create subtitle swapchain",
                                &ctx->subtitleSwapchain, &ctx->subtitleImages,
                                &ctx->subtitleImageCount)) {
            LOGW("depth3d: subtitle swapchain creation failed; latching unavailable for session");
            atomic_store_explicit(&ctx->subtitleSwapchainFailed, 1, memory_order_relaxed);
            return;
        }
    }
    size_t stride = (size_t)SUBTITLE_TEX_W * 4;
    if (ctx->subtitleFlipBuf == NULL) {
        ctx->subtitleFlipBuf = malloc(stride * SUBTITLE_TEX_H);
        if (ctx->subtitleFlipBuf == NULL) {
            LOGE("depth3d: no memory for subtitle flip buffer");
            atomic_store_explicit(&ctx->subtitleSwapchainFailed, 1, memory_order_relaxed);
            return;
        }
    }
    for (int y = 0; y < SUBTITLE_TEX_H; y++) {
        memcpy(ctx->subtitleFlipBuf + stride * y,
               px + stride * (SUBTITLE_TEX_H - 1 - y), stride);
    }
    if (uploadArt(ctx, ctx->subtitleSwapchain, ctx->subtitleImages,
                  ctx->subtitleFlipBuf, SUBTITLE_TEX_W, SUBTITLE_TEX_H)) {
        ctx->subtitleArtReady = (int)cueId;
    }
}

// G1: Lazily allocates 256x256 stickBadgeSwapchain strictly for localMedia on first actual
// badge render (PC streaming allocates 0 swapchains & 0 bytes). Persistent flip buffer keeps
// subsequent render-thread uploads completely allocation-free.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadStickBadge(JNIEnv* env, jobject thiz,
                                                                   jlong handle, jobject sheet) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || !sessionHasPalette(ctx) || sheet == NULL
            || atomic_load_explicit(&ctx->stickBadgeSwapchainFailed, memory_order_relaxed)) {
        return;
    }
    const unsigned char* px = (*env)->GetDirectBufferAddress(env, sheet);
    if (!artBufferFits(env, sheet, px, STICK_BADGE_TEX_SIZE, STICK_BADGE_TEX_SIZE)) {
        return;
    }
    if (ctx->stickBadgeSwapchain == XR_NULL_HANDLE) {
        if (!createArtSwapchain(ctx, STICK_BADGE_TEX_SIZE, STICK_BADGE_TEX_SIZE,
                                "create stick badge swapchain",
                                &ctx->stickBadgeSwapchain, &ctx->stickBadgeImages,
                                &ctx->stickBadgeImageCount)) {
            LOGW("depth3d: stick badge swapchain creation failed; latching unavailable");
            atomic_store_explicit(&ctx->stickBadgeSwapchainFailed, 1, memory_order_relaxed);
            return;
        }
    }
    size_t stride = (size_t)STICK_BADGE_TEX_SIZE * 4;
    if (ctx->stickBadgeFlipBuf == NULL) {
        ctx->stickBadgeFlipBuf = malloc(stride * STICK_BADGE_TEX_SIZE);
        if (ctx->stickBadgeFlipBuf == NULL) {
            LOGE("depth3d: no memory for stick badge flip buffer");
            atomic_store_explicit(&ctx->stickBadgeSwapchainFailed, 1, memory_order_relaxed);
            return;
        }
    }
    for (int y = 0; y < STICK_BADGE_TEX_SIZE; y++) {
        memcpy(ctx->stickBadgeFlipBuf + stride * y,
               px + stride * (STICK_BADGE_TEX_SIZE - 1 - y), stride);
    }
    if (uploadArt(ctx, ctx->stickBadgeSwapchain, ctx->stickBadgeImages,
                  ctx->stickBadgeFlipBuf, STICK_BADGE_TEX_SIZE, STICK_BADGE_TEX_SIZE)) {
        ctx->stickBadgeArtReady = 1;
    }
}

// depth3d G3: updates subtitle visibility, cue id, position, curvature, and shared float depth
// settings from any worker thread without blocking the XR render loop.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetSubtitleState(
        JNIEnv* env, jobject thiz, jlong handle, jboolean visible, jint cueId,
        jfloat posDeg, jint curveMode, jfloat customCurvePct,
        jboolean floatAuto, jint floatAutoOffset, jint floatFixedSteps,
        jboolean animateDepth, jint posMode, jboolean trackActive,
        jfloat contentHeightFrac, jfloat reserveHeightFrac, jboolean authoredTop) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || !ctx->localMedia || !ctx->localCmdLockReady) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.hasSubtitleState = 1;
    ctx->localPending.subtitleVisible = visible ? 1 : 0;
    ctx->localPending.subtitleCueId = cueId > 0 ? (uint32_t)cueId : 0u;
    ctx->localPending.subtitlePosDeg = posDeg;
    ctx->localPending.subtitleCurveMode = curveMode;
    ctx->localPending.subtitleCustomCurvePct = customCurvePct;
    ctx->localPending.subtitleFloatAuto = floatAuto ? 1 : 0;
    ctx->localPending.subtitleFloatAutoOffset = floatAutoOffset;
    ctx->localPending.subtitleFloatFixedSteps = floatFixedSteps;
    ctx->localPending.subtitlePosMode = (posMode == SUBTITLE_POS_INSIDE)
            ? SUBTITLE_POS_INSIDE : SUBTITLE_POS_BELOW;
    ctx->localPending.subtitleTrackActive = trackActive ? 1 : 0;
    ctx->localPending.subtitleContentFrac = contentHeightFrac;
    ctx->localPending.subtitleReserveFrac = reserveHeightFrac;
    ctx->localPending.subtitleAuthoredTop = authoredTop ? 1 : 0;
    if (animateDepth) {
        ctx->localPending.subtitleAnimateDepth = 1;
    }
    pthread_mutex_unlock(&ctx->localCmdLock);
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetPaletteHand(JNIEnv* env, jobject thiz,
                                                                 jlong handle,
                                                                 jboolean rightHand) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.hasHand = 1;
    ctx->localPending.handRight = rightHand ? 1 : 0;
    pthread_mutex_unlock(&ctx->localCmdLock);
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetPaletteRowMask(JNIEnv* env, jobject thiz,
                                                                    jlong handle, jint mask) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.hasRowMask = 1;
    // Bits 0..3: adjustable rows; bits 4..7: continuous slider rows (§6.3 near-ray drag vs
    // release-lock); bits 8..11: which of those have a chip and a short track
    ctx->localPending.rowMask = mask & 0xFFF;
    pthread_mutex_unlock(&ctx->localCmdLock);
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetPaletteOptions(JNIEnv* env, jobject thiz,
                                                                    jlong handle,
                                                                    jboolean raiseToShow,
                                                                    jboolean debugPoke,
                                                                    jboolean debugHandRaise,
                                                                    jboolean debugHandPoke) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.hasRaiseToShow = 1;
    ctx->localPending.raiseToShow = raiseToShow ? 1 : 0;
    ctx->localPending.hasDebugPoke = 1;
    ctx->localPending.hasDebugHandRaise = 1;
    ctx->localPending.hasDebugHandPoke = 1;
#ifdef XR_DEBUG_KNOBS
    ctx->localPending.debugPoke = debugPoke ? 1 : 0;
    ctx->localPending.debugHandRaise = debugHandRaise ? 1 : 0;
    ctx->localPending.debugHandPoke = debugHandPoke ? 1 : 0;
#else
    (void)debugPoke;
    (void)debugHandRaise;
    (void)debugHandPoke;
    ctx->localPending.debugPoke = 0;
    ctx->localPending.debugHandRaise = 0;
    ctx->localPending.debugHandPoke = 0;
#endif
    pthread_mutex_unlock(&ctx->localCmdLock);
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeNotifyPalettePlaybackStart(JNIEnv* env,
                                                                             jobject thiz,
                                                                             jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    paletteMailboxPostPlaybackStart(&ctx->localPending.paletteMailbox);
    pthread_mutex_unlock(&ctx->localCmdLock);
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeMarkPaletteEdited(JNIEnv* env, jobject thiz,
                                                                    jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    paletteMailboxPostMarkEdited(&ctx->localPending.paletteMailbox);
    pthread_mutex_unlock(&ctx->localCmdLock);
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeOpenPaletteFromBar(JNIEnv* env, jobject thiz,
                                                                     jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.barOpen = 1;
    ctx->localPending.close = 0;
    pthread_mutex_unlock(&ctx->localCmdLock);
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSummonPalette(JNIEnv* env, jobject thiz,
                                                                jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.summon = 1;
    ctx->localPending.close = 0;
    pthread_mutex_unlock(&ctx->localCmdLock);
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeTogglePalettePin(JNIEnv* env, jobject thiz,
                                                                   jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.pinToggle = 1;
    pthread_mutex_unlock(&ctx->localCmdLock);
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeClosePalette(JNIEnv* env, jobject thiz,
                                                               jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.close = 1;
    ctx->localPending.barOpen = 0;
    ctx->localPending.summon = 0;
    pthread_mutex_unlock(&ctx->localCmdLock);
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetPassthroughDim(JNIEnv* env, jobject thiz,
                                                                    jlong handle, jboolean dim) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.hasPassthroughDim = 1;
    ctx->localPending.passthroughDim = dim ? 1 : 0;
    pthread_mutex_unlock(&ctx->localCmdLock);
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetStereoStrength(JNIEnv* env, jobject thiz,
                                                                    jlong handle, jboolean on,
                                                                    jfloat separation,
                                                                    jfloat convergence,
                                                                    jfloat depthLocal) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.hasStereoStrength = 1;
    ctx->localPending.stereoOn = on ? 1 : 0;
    ctx->localPending.stereoSeparation = separation;
    ctx->localPending.stereoConvergence = convergence;
    ctx->localPending.stereoDepthLocal = depthLocal;
    pthread_mutex_unlock(&ctx->localCmdLock);
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetStereoSourceFormat(JNIEnv* env, jobject thiz,
                                                                        jlong handle, jint format) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    if (format < STEREO_SRC_AUTO || format > STEREO_SRC_OU) {
        format = STEREO_SRC_AUTO;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.hasSourceFormat = 1;
    ctx->localPending.sourceFormat = format;
    pthread_mutex_unlock(&ctx->localCmdLock);
}

// Enqueues palette screen settings (FOV, distance, curvature) to be applied on
// the render thread via screenApplyLocalDims (preserving grabbed pose and never
// perturbing lastDistance/lastQuadWidth).
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetLocalScreenDimensions(JNIEnv* env,
                                                                           jobject thiz,
                                                                           jlong handle,
                                                                           jfloat fovDeg,
                                                                           jfloat distM,
                                                                           jfloat curvature,
                                                                           jfloat nominalW) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.hasScreenDims = 1;
    ctx->localPending.screenFovDeg = fovDeg;
    ctx->localPending.screenDistM = distM;
    ctx->localPending.screenCurve = curvature;
    ctx->localPending.screenNominalW = nominalW;
    ctx->localPending.screenDimsSeq = ++ctx->localScreenCmdSeq;
    pthread_mutex_unlock(&ctx->localCmdLock);
}

// Enqueues the palette's 巨幕 preset: on with its dimensions, off with the ones it replaced.
// Applied on the render thread in the order sent relative to plain dimensions queued with it.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetLocalScreenGiant(JNIEnv* env,
                                                                     jobject thiz,
                                                                     jlong handle,
                                                                     jboolean on,
                                                                     jfloat fovDeg,
                                                                     jfloat distM,
                                                                     jfloat curvature,
                                                                     jfloat nominalW) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.hasScreenGiant = 1;
    ctx->localPending.screenGiantOn = on ? 1 : 0;
    ctx->localPending.giantFovDeg = fovDeg;
    ctx->localPending.giantDistM = distM;
    ctx->localPending.giantCurve = curvature;
    ctx->localPending.giantNominalW = nominalW;
    ctx->localPending.screenGiantSeq = ++ctx->localScreenCmdSeq;
    pthread_mutex_unlock(&ctx->localCmdLock);
}

// The nominal width stored with the local placement (0 for none), sent once at the start so a
// screen left pushed out past 12 deg keeps the width it had; checked, once, against the screen
// as it was put back (screenNominalWidthForPlacement, in updateLocalMediaInput)
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetLocalScreenNominalWidth(JNIEnv* env,
                                                                            jobject thiz,
                                                                            jlong handle,
                                                                            jfloat nominalW) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.hasNominalW = 1;
    ctx->localPending.nominalW = nominalW;
    pthread_mutex_unlock(&ctx->localCmdLock);
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeTriggerPaletteHaptic(JNIEnv* env, jobject thiz,
                                                                       jlong handle, jint kind) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx != NULL && kind > PALETTE_HAPTIC_NONE && kind <= PALETTE_HAPTIC_LIMIT) {
        pthread_mutex_lock(&ctx->localCmdLock);
        ctx->localPending.pendingHaptic = paletteMergeHaptic(ctx->localPending.pendingHaptic, kind);
        pthread_mutex_unlock(&ctx->localCmdLock);
    }
}

// Render-thread only: lazily builds depth-model EGL contexts, PBOs, and upsample
// passes the first time local playback turns 3D ON in AUTO mode.
JNIEXPORT jboolean JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeEnsureDepthModel(JNIEnv* env, jobject thiz,
                                                                   jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return JNI_FALSE;
    }
    return ensureDepthModelGl(ctx) ? JNI_TRUE : JNI_FALSE;
}

// Render-thread only: updates Tile 1 (move-bar pill with screen name) in Dreama Host's
// shared outlineSwapchain atlas without disturbing Tile 0 (thin hover outline) or
// allocating an extra swapchain.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadHostMoveBar(JNIEnv* env, jobject thiz,
                                                                    jlong handle, jobject sheet) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || sheet == NULL || ctx->sessionKind != SESSION_KIND_DREAMA_HOST
            || ctx->outlineSwapchain == XR_NULL_HANDLE || ctx->hostAtlasBuf == NULL) {
        return;
    }
    const unsigned char* src = (const unsigned char*)(*env)->GetDirectBufferAddress(env, sheet);
    jlong cap = (*env)->GetDirectBufferCapacity(env, sheet);
    const jlong need = (jlong)HOST_BAR_TEX_W * HOST_BAR_TEX_H * 4;
    if (src == NULL || cap < need) {
        return;
    }
    // Clear Tile 1 completely, then copy incoming top-down Bitmap flipped vertically into
    // the vertically-centered band so offset.y == 0 renders right-side up on every runtime.
    for (int y = 0; y < HOST_ATLAS_H; y++) {
        memset(ctx->hostAtlasBuf + ((size_t)y * HOST_ATLAS_W + HOST_OUTLINE_TEX_W) * 4,
               0, (size_t)HOST_BAR_TEX_W * 4);
    }
    int yOff = (HOST_ATLAS_H - HOST_BAR_TEX_H) / 2;
    for (int y = 0; y < HOST_BAR_TEX_H; y++) {
        int dstY = yOff + (HOST_BAR_TEX_H - 1 - y);
        memcpy(ctx->hostAtlasBuf + ((size_t)dstY * HOST_ATLAS_W + HOST_OUTLINE_TEX_W) * 4,
               src + ((size_t)y * HOST_BAR_TEX_W) * 4,
               (size_t)HOST_BAR_TEX_W * 4);
    }
    int ok = uploadArt(ctx, ctx->outlineSwapchain, ctx->outlineImages,
                       ctx->hostAtlasBuf, HOST_ATLAS_W, HOST_ATLAS_H);
    if (ok) {
        ctx->outlineReady = 1;
        ctx->hostBarReady = 1;
    }
}
