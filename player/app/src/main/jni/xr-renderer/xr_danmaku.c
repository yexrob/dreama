// GPU-accelerated instanced danmaku compositor & JNI bridge (ux-spec.md §6.10, §6.13, §7).
// - Staggered 4-stage lazy GL init (1 lightweight stage per frame) triggered ONLY once danmaku
//   or preview is active: videos with danmaku OFF pay 0 VRAM, and enabling mid-playback never
//   stalls the render thread for a full frame.
// - Eye swapchains (3072 x 1152 x 2) render into dynamic viewports matching the resolved
//   danmaku zone (W x zoneH @ 40 texel/deg) and are placed physically at real mid distance d_mid,
//   with off-picture soft dark backing (at far relative disparity) & adjusting outline drawn in
//   the same swapchains (0 extra OpenXR composition layers).
// - Optional screen-plane drop shadow (default OFF) lazily allocates 1 small swapchain ONLY if
//   enabled by the user.

#include "xr_renderer.h"
#include "xr_shaders.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static GLuint linkDanmakuProgram(const char* vsrc, const char* fsrc, const char* label) {
    GLuint vs = compileShader(GL_VERTEX_SHADER, vsrc);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, fsrc);
    if (vs == 0 || fs == 0) {
        if (vs != 0) glDeleteShader(vs);
        if (fs != 0) glDeleteShader(fs);
        LOGE("depth3d: %s shader compile failed", label);
        return 0;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[512];
        glGetProgramInfoLog(prog, sizeof(log), NULL, log);
        LOGE("depth3d: %s program link failed: %s", label, log);
        glDeleteProgram(prog);
        return 0;
    }
    return prog;
}

static void cleanupDanmakuGlResources(XrCtx* ctx) {
    DanmakuState* dm = &ctx->danmaku;
    if (dm->program != 0) {
        glDeleteProgram(dm->program);
        dm->program = 0;
    }
    if (dm->bgProgram != 0) {
        glDeleteProgram(dm->bgProgram);
        dm->bgProgram = 0;
    }
    if (dm->shadowProgram != 0) {
        glDeleteProgram(dm->shadowProgram);
        dm->shadowProgram = 0;
    }
    if (dm->surroundProjProg != 0) {
        glDeleteProgram(dm->surroundProjProg);
        dm->surroundProjProg = 0;
    }
    if (dm->surroundProjVao != 0) {
        glDeleteVertexArrays(1, &dm->surroundProjVao);
        dm->surroundProjVao = 0;
    }
    if (dm->surroundProjVbo != 0) {
        glDeleteBuffers(1, &dm->surroundProjVbo);
        dm->surroundProjVbo = 0;
    }
    if (dm->surroundProjIbo != 0) {
        glDeleteBuffers(1, &dm->surroundProjIbo);
        dm->surroundProjIbo = 0;
    }
    for (int eye = 0; eye < 2; eye++) {
        destroyArtSwapchain(ctx, &dm->surroundProjSwapchain[eye], &dm->surroundProjImages[eye]);
        dm->surroundProjImageCount[eye] = 0;
        dm->surroundProjDrawW[eye] = 0;
        dm->surroundProjDrawH[eye] = 0;
        if (dm->projSrcTex[eye] != 0) {
            glDeleteTextures(1, &dm->projSrcTex[eye]);
            dm->projSrcTex[eye] = 0;
        }
    }
    dm->projSrcW = 0;
    dm->projSrcH = 0;
    overlayDanmakuProjPoolInit(&dm->projPool);
    dm->surroundProjAllocW = 0;
    dm->surroundProjAllocH = 0;
    dm->surroundProjReady = 0;
    dm->surroundProjFailed = 0;
    dm->surroundProjFallbackLogged = 0;
    dm->lastProjLogPos = -1;
    dm->lastProjLogTexW = 0;
    dm->lastProjLogTexH = 0;
    dm->lastProjLogAllocW = 0;
    dm->lastProjLogAllocH = 0;
    dm->drawnSurroundProj = 0;
    dm->zoneActive = 0;
    if (dm->vao != 0) {
        glDeleteVertexArrays(1, &dm->vao);
        dm->vao = 0;
    }
    if (dm->bgVao != 0) {
        glDeleteVertexArrays(1, &dm->bgVao);
        dm->bgVao = 0;
    }
    if (dm->quadVbo != 0) {
        glDeleteBuffers(1, &dm->quadVbo);
        dm->quadVbo = 0;
    }
    if (dm->instVbo != 0) {
        glDeleteBuffers(1, &dm->instVbo);
        dm->instVbo = 0;
    }
    if (dm->atlasTex != 0) {
        glDeleteTextures(1, &dm->atlasTex);
        dm->atlasTex = 0;
    }
    if (dm->fbo != 0) {
        glDeleteFramebuffers(1, &dm->fbo);
        dm->fbo = 0;
    }
    for (int eye = 0; eye < 2; eye++) {
        destroyArtSwapchain(ctx, &dm->eyeSwapchain[eye], &dm->eyeImages[eye]);
        dm->eyeImageCount[eye] = 0;
    }
    destroyArtSwapchain(ctx, &dm->shadowSwapchain, &dm->shadowImages);
    dm->shadowImageCount = 0;
    dm->shadowInitFailed = 0;
    free(dm->uploadScratch);
    dm->uploadScratch = NULL;
    dm->glReady = 0;
    dm->glInitStage = 0;
    dm->allocTexW = 0;
    dm->allocTexH = 0;
    dm->drawnEyes = 0;
    dm->drawnShadow = 0;
    dm->projSrcMipState = -1;
    dm->directCacheValid = 0;
    dm->projSrcCacheValid = 0;
    dm->projSwapCacheValid = 0;
    dm->shadowCacheValid = 0;
}

static void latchDanmakuGlFailed(XrCtx* ctx, const char* reason) {
    LOGW("depth3d: danmaku GPU init failed (%s); latching unavailable for session", reason);
    cleanupDanmakuGlResources(ctx);
    atomic_store_explicit(&ctx->danmaku.glFailed, 1, memory_order_relaxed);
}

static int ensureDanmakuShadowResources(XrCtx* ctx) {
    DanmakuState* dm = &ctx->danmaku;
    if (dm->shadowSwapchain != XR_NULL_HANDLE && dm->shadowProgram != 0) {
        return 1;
    }
    if (dm->shadowInitFailed) {
        return 0;
    }
    if (dm->shadowProgram == 0) {
        dm->shadowProgram = linkDanmakuProgram(DANMAKU_SHADOW_VERTEX_SRC,
                                               DANMAKU_SHADOW_FRAGMENT_SRC,
                                               "danmaku shadow");
        if (dm->shadowProgram == 0) {
            dm->shadowInitFailed = 1;
            return 0;
        }
        dm->shPicRectUniform = glGetUniformLocation(dm->shadowProgram, "u_picRect");
        dm->shOffsetUVUniform = glGetUniformLocation(dm->shadowProgram, "u_offsetUV");
        dm->shAtlasUniform = glGetUniformLocation(dm->shadowProgram, "u_atlas");
        dm->shGlobalOpacityUniform = glGetUniformLocation(dm->shadowProgram, "u_globalOpacity");
        dm->shBlurStepUVUniform = glGetUniformLocation(dm->shadowProgram, "u_blurStepUV");
    }
    if (dm->shadowSwapchain == XR_NULL_HANDLE) {
        if (!createArtSwapchain(ctx, DANMAKU_SHADOW_TEX_W, DANMAKU_SHADOW_TEX_H,
                                "danmaku shadow swapchain",
                                &dm->shadowSwapchain, &dm->shadowImages,
                                &dm->shadowImageCount)) {
            dm->shadowInitFailed = 1;
            return 0;
        }
    }
    return 1;
}

static int danmakuStepInitGl(XrCtx* ctx, int64_t nowNs) {
    DanmakuState* dm = &ctx->danmaku;
    if (dm->glReady) {
        return 1;
    }
    if (atomic_load_explicit(&dm->glFailed, memory_order_relaxed)) {
        return 0;
    }

    if (dm->glInitStage == 0) {
        GLuint prog = linkDanmakuProgram(DANMAKU_VERTEX_SRC, DANMAKU_FRAGMENT_SRC, "danmaku");
        GLuint bgProg = linkDanmakuProgram(DANMAKU_BG_VERTEX_SRC, DANMAKU_BG_FRAGMENT_SRC,
                                           "danmaku backing");
        if (prog == 0 || bgProg == 0) {
            if (prog != 0) glDeleteProgram(prog);
            if (bgProg != 0) glDeleteProgram(bgProg);
            latchDanmakuGlFailed(ctx, "shader link");
            return 0;
        }
        dm->program = prog;
        dm->eyeSignUniform = glGetUniformLocation(prog, "u_eyeSign");
        dm->zoneWidthUniform = glGetUniformLocation(prog, "u_zoneWidthDeg");
        dm->midPhiUniform = glGetUniformLocation(prog, "u_midPhiDeg");
        dm->globalOpacityUniform = glGetUniformLocation(prog, "u_globalOpacity");
        dm->featherUUniform = glGetUniformLocation(prog, "u_featherU");
        dm->atlasUniform = glGetUniformLocation(prog, "u_atlas");

        dm->bgProgram = bgProg;
        dm->bgPassModeUniform = glGetUniformLocation(bgProg, "u_passMode");
        dm->bgBackingAlphaUniform = glGetUniformLocation(bgProg, "u_backingAlpha");
        dm->bgBackingShiftUUniform = glGetUniformLocation(bgProg, "u_backingShiftU");
        dm->bgPicRectUniform = glGetUniformLocation(bgProg, "u_picRect");
        dm->bgFeatherUVUniform = glGetUniformLocation(bgProg, "u_featherUV");
        dm->bgOutlineModeUniform = glGetUniformLocation(bgProg, "u_outlineMode");
        dm->bgTexSizeUniform = glGetUniformLocation(bgProg, "u_texSize");
        dm->bgZoneVUniform = glGetUniformLocation(bgProg, "u_zoneV");

        static const float QUAD_CORNERS[8] = {
            0.0f, 0.0f,
            1.0f, 0.0f,
            0.0f, 1.0f,
            1.0f, 1.0f
        };
        glGenVertexArrays(1, &dm->vao);
        glBindVertexArray(dm->vao);

        glGenBuffers(1, &dm->quadVbo);
        glBindBuffer(GL_ARRAY_BUFFER, dm->quadVbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof(QUAD_CORNERS), QUAD_CORNERS, GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), (void*)0);
        glVertexAttribDivisor(0, 0);

        glGenBuffers(1, &dm->instVbo);
        glBindBuffer(GL_ARRAY_BUFFER, dm->instVbo);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(DANMAKU_MAX_ITEMS * sizeof(DanmakuGpuInstance)),
                     NULL, GL_STREAM_DRAW);
        GLsizei stride = (GLsizei)sizeof(DanmakuGpuInstance);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, stride,
                              (void*)offsetof(DanmakuGpuInstance, rect));
        glVertexAttribDivisor(1, 1);

        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, stride,
                              (void*)offsetof(DanmakuGpuInstance, uv));
        glVertexAttribDivisor(2, 1);

        glEnableVertexAttribArray(3);
        glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, stride,
                              (void*)offsetof(DanmakuGpuInstance, colorAlpha));
        glVertexAttribDivisor(3, 1);

        glEnableVertexAttribArray(4);
        glVertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, stride,
                              (void*)offsetof(DanmakuGpuInstance, phiDeg));
        glVertexAttribDivisor(4, 1);

        // Fullscreen quad VAO sharing quadVbo for backing & outline passes
        glGenVertexArrays(1, &dm->bgVao);
        glBindVertexArray(dm->bgVao);
        glBindBuffer(GL_ARRAY_BUFFER, dm->quadVbo);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), (void*)0);
        glVertexAttribDivisor(0, 0);

        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);

        dm->glInitStage = 1;
        LOGEV("depth3d: danmaku GL stage 0->1 (programs + VAO/VBOs ready)");
        return 0;
    }

    if (dm->glInitStage == 1) {
        GLint prevViewport[4] = { 0, 0, 0, 0 };
        GLint prevActiveTex = GL_TEXTURE0;
        GLint prevFbo = 0;
        GLint prevTex0 = 0;
        glGetIntegerv(GL_VIEWPORT, prevViewport);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTex);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevFbo);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex0);

        while (glGetError() != GL_NO_ERROR) {}
        glGenTextures(1, &dm->atlasTex);
        glBindTexture(GL_TEXTURE_2D, dm->atlasTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, DANMAKU_ATLAS_W, DANMAKU_ATLAS_H, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        GLenum err = glGetError();
        if (dm->atlasTex == 0 || err != GL_NO_ERROR) {
            glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex0);
            glActiveTexture((GLenum)prevActiveTex);
            glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
            glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
            latchDanmakuGlFailed(ctx, "atlas texture allocation");
            return 0;
        }

        glGenFramebuffers(1, &dm->fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, dm->fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               dm->atlasTex, 0);
        glViewport(0, 0, DANMAKU_ATLAS_W, DANMAKU_ATLAS_H);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
        glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
        glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex0);
        glActiveTexture((GLenum)prevActiveTex);

        dm->glInitStage = 2;
        LOGEV("depth3d: danmaku GL stage 1->2 (atlas %dx%d RGBA8 ready)", DANMAKU_ATLAS_W, DANMAKU_ATLAS_H);
        return 0;
    }

    int targetW = dm->allocTexW > 0 ? dm->allocTexW : DANMAKU_TEX_W;
    int targetH = dm->allocTexH > 0 ? dm->allocTexH : DANMAKU_TEX_H;
    if (dm->glInitStage == 2) {
        if (!createArtSwapchain(ctx, targetW, targetH,
                                "danmaku left swapchain",
                                &dm->eyeSwapchain[0], &dm->eyeImages[0],
                                &dm->eyeImageCount[0])) {
            if (overlayDanmakuBucketOnAllocFail(&dm->bucket, nowNs)) {
                dm->allocTexW = dm->bucket.curW;
                dm->allocTexH = dm->bucket.curH;
                dm->glInitStage = 2;
                LOGW("depth3d: danmaku left eye resize to %dx%d failed; falling back to %dx%d",
                     targetW, targetH, dm->allocTexW, dm->allocTexH);
                return 0;
            }
            latchDanmakuGlFailed(ctx, "left eye swapchain");
            return 0;
        }
        dm->glInitStage = 3;
        LOGEV("depth3d: danmaku GL stage 2->3 (left eye swapchain %dx%d ready)", targetW, targetH);
        return 0;
    }

    if (!createArtSwapchain(ctx, targetW, targetH,
                            "danmaku right swapchain",
                            &dm->eyeSwapchain[1], &dm->eyeImages[1],
                            &dm->eyeImageCount[1])) {
        if (overlayDanmakuBucketOnAllocFail(&dm->bucket, nowNs)) {
            destroyArtSwapchain(ctx, &dm->eyeSwapchain[0], &dm->eyeImages[0]);
            dm->eyeImageCount[0] = 0;
            dm->allocTexW = dm->bucket.curW;
            dm->allocTexH = dm->bucket.curH;
            dm->glInitStage = 2;
            LOGW("depth3d: danmaku right eye resize to %dx%d failed; falling back to %dx%d",
                 targetW, targetH, dm->allocTexW, dm->allocTexH);
            return 0;
        }
        latchDanmakuGlFailed(ctx, "right eye swapchain");
        return 0;
    }
    if (dm->uploadScratch == NULL) {
        dm->uploadScratch = (unsigned char*)malloc(DANMAKU_PATCH_MAX_BYTES);
        if (dm->uploadScratch == NULL) {
            latchDanmakuGlFailed(ctx, "uploadScratch malloc");
            return 0;
        }
        danmakuSlotTableClear(&dm->pipe.slotTable);
    }

    overlayDanmakuBucketOnAllocReady(&dm->bucket);
    dm->glInitStage = 4;
    dm->glReady = 1;
    LOGEV("depth3d: danmaku GL stage 3->4 (GPU atlas %dx%d RGBA8 and eye swapchains %dx%d x2 ready)",
          DANMAKU_ATLAS_W, DANMAKU_ATLAS_H, targetW, targetH);
    return 1;
}

void danmakuInit(XrCtx* ctx) {
    if (ctx == NULL) return;
    DanmakuState* dm = &ctx->danmaku;
    memset(dm, 0, sizeof(*dm));
    pthread_mutex_init(&dm->lock, NULL);
    dm->lockReady = 1;
    atomic_init(&dm->glFailed, 0);
    danmakuPipelineInit(&dm->pipe);
    overlayDanmakuGiveWayReset(&dm->giveWay);
    overlayDanmakuBucketInit(&dm->bucket);
    dm->areaBotFrac = 0.5f;
    dm->globalOpacity = 0.8f;
    dm->floatAuto = 1;
    dm->floatPct = OVERLAY_FLOAT_PCT_DEFAULT;
    dm->spreadPct = OVERLAY_SPREAD_MEDIUM_PCT;
    dm->position = DANMAKU_POS_ABOVE;
    dm->area = 1;
    dm->overhangDeg = OVERLAY_STRIP_DEFAULT_OVERHANG_DEG;
    dm->gapDeg = OVERLAY_STRIP_DEFAULT_GAP_DEG;
    dm->rows = OVERLAY_STRIP_DEFAULT_ROWS;
    dm->fontDeg = 1.4f;
    dm->backingMode = DANMAKU_BACKING_AUTO;
    dm->shadowOn = 0;
    dm->surroundManual = 0;
    dm->surroundAzOffsetDeg = 0.0f;
    dm->surroundElevDeg = OVERLAY_SURROUND_DEFAULT_CENTER_DEG;
    dm->surroundRadiusM = OVERLAY_SURROUND_RADIUS_MAX_M;
    dm->lastProjLogPos = -1;
    dm->projSrcMipState = -1;
    overlayDanmakuProjPoolInit(&dm->projPool);
    overlayPosFadeInit(&dm->posFade);
    overlayStripSideInit(&dm->stripSide);
    dm->drawnTexW = 2800;
    dm->drawnTexH = DANMAKU_TEX_H / 2;
    dm->drawnAreaBotFrac = 0.5f;
    dm->drawnMidDistM = 1.95f;
}

void danmakuInvalidatePublishedLayout(XrCtx* ctx) {
    if (ctx == NULL || !ctx->danmaku.lockReady) {
        return;
    }
    DanmakuState* dm = &ctx->danmaku;
    pthread_mutex_lock(&dm->lock);
    dm->publishedLayoutValid = 0;
    pthread_mutex_unlock(&dm->lock);
}

void danmakuDestroy(XrCtx* ctx) {
    if (ctx == NULL) return;
    DanmakuState* dm = &ctx->danmaku;
    dm->publishedLayoutValid = 0;
    cleanupDanmakuGlResources(ctx);
    for (int i = 0; i < DANMAKU_UPLOAD_QUEUE_CAP; i++) {
        free(dm->uploadQueue[i].data);
        dm->uploadQueue[i].data = NULL;
    }
    if (dm->lockReady) {
        pthread_mutex_destroy(&dm->lock);
        dm->lockReady = 0;
    }
}

// Frees idle danmaku swapchains when reclaiming slots for a stereo video
// swapchain upgrade. Any freed swapchain is recreated lazily if needed again.
int danmakuReclaimIdleSwapchains(XrCtx* ctx) {
    if (ctx == NULL) {
        return 0;
    }
    DanmakuState* dm = &ctx->danmaku;
    int enabled = dm->pipe.enabled;
    int before = ctx->swapchainsAlive;
    if ((!enabled || !dm->drawnShadow) && dm->shadowSwapchain != XR_NULL_HANDLE) {
        destroyArtSwapchain(ctx, &dm->shadowSwapchain, &dm->shadowImages);
        dm->shadowImageCount = 0;
        dm->drawnShadow = 0;
        dm->shadowCacheValid = 0;
    }
    if (!enabled || !dm->drawnSurroundProj) {
        for (int eye = 0; eye < 2; eye++) {
            if (dm->surroundProjSwapchain[eye] != XR_NULL_HANDLE) {
                destroyArtSwapchain(ctx, &dm->surroundProjSwapchain[eye],
                                    &dm->surroundProjImages[eye]);
                dm->surroundProjImageCount[eye] = 0;
                dm->surroundProjDrawW[eye] = 0;
                dm->surroundProjDrawH[eye] = 0;
            }
        }
        dm->surroundProjAllocW = 0;
        dm->surroundProjAllocH = 0;
        dm->surroundProjReady = 0;
        dm->drawnSurroundProj = 0;
        dm->projSwapCacheValid = 0;
        overlayDanmakuProjPoolInit(&dm->projPool);
    }
    if (!enabled && dm->glReady) {
        for (int eye = 0; eye < 2; eye++) {
            if (dm->eyeSwapchain[eye] != XR_NULL_HANDLE) {
                destroyArtSwapchain(ctx, &dm->eyeSwapchain[eye], &dm->eyeImages[eye]);
                dm->eyeImageCount[eye] = 0;
            }
        }
        dm->glReady = 0;
        dm->glInitStage = 2;
        dm->drawnEyes = 0;
        dm->directCacheValid = 0;
    }
    return before - ctx->swapchainsAlive;
}

static int drainAtlasUploads(XrCtx* ctx, DanmakuState* dm, DanmakuUploadSlotEvent* events, int maxEvents) {
    if (!dm->glReady || dm->uploadScratch == NULL) {
        return 0;
    }
    int didClear = 0;
    int uploadedPatches = 0;
    int uploadedBytes = 0;
    int eventCount = 0;
    int gpuSlot = -1;

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, dm->atlasTex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

    for (;;) {
        int px = 0, py = 0, pw = 0, ph = 0, pbytes = 0, pSlotIndex = -1;
        uint32_t pSlotGen = 0;
        int havePatch = 0;
        int wantClear = 0;

        pthread_mutex_lock(&dm->lock);
        if (dm->clearAtlasPending && !didClear) {
            wantClear = 1;
            dm->clearAtlasPending = 0;
        }
        else if (dm->uploadCount > 0 && uploadedPatches < DANMAKU_MAX_UPLOADS_PER_FRAME) {
            DanmakuAtlasPatch* slot = &dm->uploadQueue[dm->uploadHead];
            if (uploadedPatches > 0
                    && uploadedBytes + slot->byteCount > DANMAKU_UPLOAD_BYTES_PER_FRAME) {
                pthread_mutex_unlock(&dm->lock);
                break;
            }
            if (slot->data != NULL && slot->byteCount > 0
                    && slot->byteCount <= DANMAKU_PATCH_MAX_BYTES) {
                memcpy(dm->uploadScratch, slot->data, (size_t)slot->byteCount);
                px = slot->x;
                py = slot->y;
                pw = slot->w;
                ph = slot->h;
                pbytes = slot->byteCount;
                pSlotIndex = slot->slotIndex;
                pSlotGen = slot->slotGen;
                havePatch = 1;
            }
            slot->used = 0;
            dm->uploadHead = (dm->uploadHead + 1) % DANMAKU_UPLOAD_QUEUE_CAP;
            dm->uploadCount--;
        }
        pthread_mutex_unlock(&dm->lock);

        if (wantClear) {
            if (gpuSlot < 0) {
                gpuSlot = gpuTimerStageBegin(ctx, GPU_STAGE_DANMAKU);
            }
            didClear = 1;
            GLint prevViewport[4] = { 0, 0, 0, 0 };
            GLint prevFbo = 0;
            glGetIntegerv(GL_VIEWPORT, prevViewport);
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevFbo);
            glBindFramebuffer(GL_FRAMEBUFFER, dm->fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                                   dm->atlasTex, 0);
            glViewport(0, 0, DANMAKU_ATLAS_W, DANMAKU_ATLAS_H);
            glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
            glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
            if (eventCount < maxEvents) {
                events[eventCount].isClear = 1;
                events[eventCount].slotIndex = -1;
                events[eventCount].slotGen = 0;
                eventCount++;
            }
            continue;
        }
        if (!havePatch) {
            break;
        }
        if (pw > 0 && ph > 0 && px >= 0 && py >= 0
                && px + pw <= DANMAKU_ATLAS_W && py + ph <= DANMAKU_ATLAS_H) {
            if (gpuSlot < 0) {
                gpuSlot = gpuTimerStageBegin(ctx, GPU_STAGE_DANMAKU);
            }
            glTexSubImage2D(GL_TEXTURE_2D, 0, px, py, pw, ph,
                            GL_RGBA, GL_UNSIGNED_BYTE, dm->uploadScratch);
            if (eventCount < maxEvents) {
                events[eventCount].isClear = 0;
                events[eventCount].slotIndex = pSlotIndex;
                events[eventCount].slotGen = pSlotGen;
                eventCount++;
            }
            uploadedBytes += pbytes;
        }
        uploadedPatches++;
    }
    if (gpuSlot >= 0) {
        gpuTimerStageEnd(ctx, GPU_STAGE_DANMAKU, gpuSlot);
    }
    if (didClear || uploadedPatches > 0) {
        dm->atlasRevision++;
    }
    return eventCount;
}

static void takePendingSnapshot(DanmakuState* dm, DanmakuSnapshotInput* outSnap) {
    memset(outSnap, 0, sizeof(*outSnap));
    if (!dm->lockReady) {
        return;
    }
    pthread_mutex_lock(&dm->lock);
    if (!dm->snapshotDirty) {
        pthread_mutex_unlock(&dm->lock);
        return;
    }
    dm->snapshotDirty = 0;
    outSnap->hasSnapshot = 1;
    outSnap->enabled = dm->pendingEnabled;
    outSnap->paused = dm->pendingPaused;
    outSnap->anchorTimelineMs = dm->pendingAnchorTimelineMs;
    outSnap->anchorMonoNs = dm->pendingAnchorMonoNs;
    outSnap->clockReset = dm->pendingClockReset;
    dm->pendingClockReset = 0;
    outSnap->animateDepth = dm->pendingAnimateDepth;

    dm->areaBotFrac = clampf(dm->pendingAreaBotFrac, 0.10f, 1.0f);
    dm->globalOpacity = clampf(dm->pendingGlobalOpacity, 0.0f, 1.0f);
    dm->curveMode = dm->pendingCurveMode;
    dm->customCurvePct = clampf(dm->pendingCustomCurvePct, 0.0f, 100.0f);
    dm->floatAuto = dm->pendingFloatAuto;
    dm->floatPct = clampf(dm->pendingFloatPct, 0.0f, OVERLAY_FLOAT_PCT_MAX);
    dm->spreadPct = clampf(dm->pendingSpreadPct, 0.0f, OVERLAY_SPREAD_DEEP_PCT);
    dm->position = dm->pendingPosition;
    dm->area = dm->pendingArea;
    dm->overhangDeg = dm->pendingOverhangDeg;
    dm->gapDeg = dm->pendingGapDeg;
    dm->rows = dm->pendingRows;
    dm->fontDeg = dm->pendingFontDeg > 0.5f ? dm->pendingFontDeg : 1.4f;
    dm->backingMode = dm->pendingBackingMode;
    dm->shadowOn = dm->pendingShadowOn;
    dm->debugLiftInsideCap = dm->pendingDebugLiftInsideCap;
    dm->outlineRequested = dm->pendingOutlineRequested;
    int surChanged = !dm->snapSurroundInit
            || dm->pendingSurroundManual != dm->snapSurroundManual
            || fabsf(dm->pendingSurroundAzOffsetDeg - dm->snapSurroundAzOffsetDeg) > 0.05f
            || fabsf(dm->pendingSurroundElevDeg - dm->snapSurroundElevDeg) > 0.05f
            || fabsf(dm->pendingSurroundRadiusM - dm->snapSurroundRadiusM) > 0.005f;
    if (surChanged) {
        dm->surroundManual = dm->pendingSurroundManual ? 1 : 0;
        dm->surroundAzOffsetDeg = dm->pendingSurroundAzOffsetDeg;
        dm->surroundElevDeg = clampf(dm->pendingSurroundElevDeg,
                                     OVERLAY_SURROUND_DRAG_MIN_ELEV_DEG,
                                     OVERLAY_SURROUND_DRAG_MAX_ELEV_DEG);
        dm->surroundRadiusM = clampf(
                dm->pendingSurroundRadiusM > 0.1f ? dm->pendingSurroundRadiusM : OVERLAY_SURROUND_RADIUS_MAX_M,
                OVERLAY_SURROUND_DRAG_MIN_RADIUS_M,
                OVERLAY_SURROUND_DRAG_MAX_RADIUS_M);
    }
    dm->snapSurroundInit = 1;
    dm->snapSurroundManual = dm->pendingSurroundManual ? 1 : 0;
    dm->snapSurroundAzOffsetDeg = dm->pendingSurroundAzOffsetDeg;
    dm->snapSurroundElevDeg = dm->pendingSurroundElevDeg;
    dm->snapSurroundRadiusM = dm->pendingSurroundRadiusM;

    outSnap->hasLayoutMeta = dm->pendingSnapHasLayoutMeta;
    outSnap->layoutEffectivePos = dm->pendingSnapEffectivePos;
    outSnap->layoutWidthDeg = dm->pendingSnapZoneWidthDeg;
    outSnap->layoutHeightDeg = dm->pendingSnapZoneHeightDeg;
    outSnap->layoutTexMarginDeg = dm->pendingSnapTexMarginDeg;

    int count = dm->pendingCount;
    if (count < 0) count = 0;
    if (count > DANMAKU_MAX_ITEMS) count = DANMAKU_MAX_ITEMS;
    outSnap->itemCount = count;
    if (count > 0) {
        memcpy(dm->snapScratch, dm->pendingItems, (size_t)count * sizeof(DanmakuNativeItem));
        outSnap->items = dm->snapScratch;
    }
    pthread_mutex_unlock(&dm->lock);
}

static int acquireAndWaitDanmakuChain(DanmakuState* dm, XrSwapchain chain,
                                      int64_t nowNs, uint32_t* outIdx, const char* label) {
    XrSwapchainImageAcquireInfo acq = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
    XrResult r = xrAcquireSwapchainImage(chain, &acq, outIdx);
    if (XR_FAILED(r)) {
        if (nowNs - dm->lastAcquireFailLogNs >= 5000000000LL) {
            dm->lastAcquireFailLogNs = nowNs;
            LOGW("depth3d: %s acquire failed: %s (rate-limited)", label, xrResultName(r));
        }
        return 0;
    }
    XrSwapchainImageWaitInfo wait = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
    wait.timeout = XR_INFINITE_DURATION;
    r = xrWaitSwapchainImage(chain, &wait);
    if (XR_FAILED(r)) {
        XrSwapchainImageReleaseInfo rel = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
        xrReleaseSwapchainImage(chain, &rel);
        if (nowNs - dm->lastAcquireFailLogNs >= 5000000000LL) {
            dm->lastAcquireFailLogNs = nowNs;
            LOGW("depth3d: %s wait failed: %s (rate-limited)", label, xrResultName(r));
        }
        return 0;
    }
    return 1;
}

static void renderDanmakuEyePasses(DanmakuState* dm, const OverlayDanmakuZoneLayout* renderLayout,
                                   float midPhiDeg, float farRelPhi,
                                   int visible, int showOutline, int outlineMode,
                                   int texW, int texH, float eyeSign,
                                   float backingFeatherU, float backingFeatherV,
                                   float posFadeAlpha, float effOpacity,
                                   float zoneVMin, float zoneVMax) {
    glViewport(0, 0, texW, texH);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    // Pass 1: Off-picture soft dark backing (at far relative disparity, 0 extra layers)
    if (dm->backingAlphaCurrent > 0.002f) {
        float backingShiftU = eyeSign * (farRelPhi * 0.5f / (renderLayout->widthDeg > 1.0f ? renderLayout->widthDeg : 50.0f));
        glUseProgram(dm->bgProgram);
        glUniform1i(dm->bgPassModeUniform, 0);
        glUniform1f(dm->bgBackingAlphaUniform, dm->backingAlphaCurrent * posFadeAlpha);
        glUniform1f(dm->bgBackingShiftUUniform, backingShiftU);
        glUniform4f(dm->bgPicRectUniform, renderLayout->picU0, renderLayout->picV0, renderLayout->picU1, renderLayout->picV1);
        glUniform2f(dm->bgFeatherUVUniform, backingFeatherU, backingFeatherV);
        glUniform1i(dm->bgOutlineModeUniform, 0);
        glUniform2f(dm->bgTexSizeUniform, (float)texW, (float)texH);
        glUniform2f(dm->bgZoneVUniform, zoneVMin, zoneVMax);
        glBindVertexArray(dm->bgVao);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }

    // Pass 2: Instanced danmaku items with relative disparity around midPhiDeg
    if (visible > 0) {
        glUseProgram(dm->program);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, dm->atlasTex);
        glUniform1i(dm->atlasUniform, 0);
        glUniform1f(dm->zoneWidthUniform, renderLayout->widthDeg > 1.0f ? renderLayout->widthDeg : 50.0f);
        glUniform1f(dm->midPhiUniform, midPhiDeg);
        glUniform1f(dm->globalOpacityUniform, effOpacity);
        glUniform1f(dm->featherUUniform,
                    renderLayout->widthDeg > 1.0f ? (renderLayout->featherDeg / renderLayout->widthDeg) : 0.04f);
        glUniform1f(dm->eyeSignUniform, eyeSign);
        glBindVertexArray(dm->vao);
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, visible);
    }

    // Pass 3: Zone outline during adjustment / hover / grab (0 extra layers)
    if (showOutline) {
        glUseProgram(dm->bgProgram);
        glUniform1i(dm->bgPassModeUniform, 1);
        glUniform1f(dm->bgBackingAlphaUniform, 0.0f);
        glUniform1f(dm->bgBackingShiftUUniform, 0.0f);
        glUniform4f(dm->bgPicRectUniform, renderLayout->picU0, renderLayout->picV0, renderLayout->picU1, renderLayout->picV1);
        glUniform2f(dm->bgFeatherUVUniform, backingFeatherU, backingFeatherV);
        glUniform1i(dm->bgOutlineModeUniform, outlineMode);
        glUniform2f(dm->bgTexSizeUniform, (float)texW, (float)texH);
        glUniform2f(dm->bgZoneVUniform, zoneVMin, zoneVMax);
        glBindVertexArray(dm->bgVao);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
}

static int ensureDanmakuProjGl(XrCtx* ctx) {
    DanmakuState* dm = &ctx->danmaku;
    if (dm->surroundProjFailed) {
        return 0;
    }
    if (dm->surroundProjProg == 0) {
        dm->surroundProjProg = linkDanmakuProgram(DANMAKU_SURROUND_FALLBACK_VERTEX_SRC,
                                                  DANMAKU_SURROUND_FALLBACK_FRAGMENT_SRC,
                                                  "danmaku conical projection");
        if (dm->surroundProjProg == 0) {
            dm->surroundProjFailed = 1;
            return 0;
        }
        dm->surroundProjVpUniform = glGetUniformLocation(dm->surroundProjProg, "u_viewProj");
        dm->surroundProjTexUniform = glGetUniformLocation(dm->surroundProjProg, "u_tex");
        dm->surroundProjUvClampUniform = glGetUniformLocation(dm->surroundProjProg, "u_uvClamp");
    }
    if (dm->surroundProjVao == 0) {
        uint16_t indices[OVERLAY_SURROUND_MAX_SEGMENTS * 6];
        for (int i = 0; i < OVERLAY_SURROUND_MAX_SEGMENTS; i++) {
            uint16_t base = (uint16_t)(i * 4);
            indices[i * 6 + 0] = (uint16_t)(base + 0);
            indices[i * 6 + 1] = (uint16_t)(base + 2);
            indices[i * 6 + 2] = (uint16_t)(base + 1);
            indices[i * 6 + 3] = (uint16_t)(base + 1);
            indices[i * 6 + 4] = (uint16_t)(base + 2);
            indices[i * 6 + 5] = (uint16_t)(base + 3);
        }
        glGenVertexArrays(1, &dm->surroundProjVao);
        glBindVertexArray(dm->surroundProjVao);
        glGenBuffers(1, &dm->surroundProjVbo);
        glBindBuffer(GL_ARRAY_BUFFER, dm->surroundProjVbo);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(dm->surroundVerts), NULL, GL_STREAM_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)(3 * sizeof(float)));
        glGenBuffers(1, &dm->surroundProjIbo);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, dm->surroundProjIbo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)sizeof(indices), indices, GL_STATIC_DRAW);
        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    }
    return 1;
}

// Ensures private GL_RGBA8 mipmapped source textures allocated in bucketed size steps
// (never reallocating while dragging) with capped mip level (<= 3) and trilinear/aniso filtering.
static int ensureDanmakuProjSrcTex(XrCtx* ctx, int texW, int texH, int eyeSrcCount, int dragging) {
    DanmakuState* dm = &ctx->danmaku;
    int needCount = eyeSrcCount == 2 ? 2 : 1;
    int targetW = dm->projSrcW;
    int targetH = dm->projSrcH;
    int needResize = overlaySelectDanmakuSwapchainBucket(texW, texH, dm->projSrcW, dm->projSrcH,
                                                        dragging, &targetW, &targetH);
    if (!needResize && dm->projSrcW > 0 && dm->projSrcH > 0) {
        int allPresent = 1;
        for (int e = 0; e < needCount; e++) {
            if (dm->projSrcTex[e] == 0) {
                allPresent = 0;
                break;
            }
        }
        if (allPresent) {
            return 1;
        }
    }
    if (needResize) {
        for (int e = 0; e < 2; e++) {
            if (dm->projSrcTex[e] != 0) {
                glDeleteTextures(1, &dm->projSrcTex[e]);
                dm->projSrcTex[e] = 0;
            }
        }
        dm->projSrcW = 0;
        dm->projSrcH = 0;
    }

    int useMip = ctx->dmProjMipEnabled ? 1 : 0;
    while (glGetError() != GL_NO_ERROR) {}
    glActiveTexture(GL_TEXTURE0);
    for (int e = 0; e < needCount; e++) {
        if (dm->projSrcTex[e] == 0) {
            glGenTextures(1, &dm->projSrcTex[e]);
        }
        glBindTexture(GL_TEXTURE_2D, dm->projSrcTex[e]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                        useMip ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, OVERLAY_DANMAKU_PROJ_SRC_MAX_MIP_LVL);
        if (ctx->roomAnisotropy > 1.0f) {
            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, ctx->roomAnisotropy);
        }
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, targetW, targetH, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        if (useMip) {
            glGenerateMipmap(GL_TEXTURE_2D);
        }
        GLenum err = glGetError();
        if (dm->projSrcTex[e] == 0 || err != GL_NO_ERROR) {
            LOGW("depth3d: danmaku projSrcTex[%d] %dx%d alloc failed (glErr=0x%x)", e, targetW, targetH, err);
            for (int k = 0; k < 2; k++) {
                if (dm->projSrcTex[k] != 0) {
                    glDeleteTextures(1, &dm->projSrcTex[k]);
                    dm->projSrcTex[k] = 0;
                }
            }
            dm->projSrcW = 0;
            dm->projSrcH = 0;
            dm->projSrcCacheValid = 0;
            dm->projSwapCacheValid = 0;
            dm->surroundProjFailed = 1;
            return 0;
        }
    }
    dm->projSrcW = targetW;
    dm->projSrcH = targetH;
    dm->projSrcMipState = useMip;
    dm->projSrcCacheValid = 0;
    dm->projSwapCacheValid = 0;
    return 1;
}

static int ensureDanmakuProjSwapchains(XrCtx* ctx, int wantW, int wantH,
                                       int dragging, int64_t frameMonoNs) {
    DanmakuState* dm = &ctx->danmaku;
    if (dm->surroundProjFailed) {
        return 0;
    }
    int maxCapW = OVERLAY_DANMAKU_PROJ_MAX_DIM;
    int maxCapH = OVERLAY_DANMAKU_PROJ_MAX_DIM;
    if (ctx->glMaxTextureSize > 0 && ctx->glMaxTextureSize < maxCapW) maxCapW = ctx->glMaxTextureSize;
    if (ctx->glMaxTextureSize > 0 && ctx->glMaxTextureSize < maxCapH) maxCapH = ctx->glMaxTextureSize;
    if (ctx->maxEyeWidth > 0 && ctx->maxEyeWidth < maxCapW) maxCapW = ctx->maxEyeWidth;
    if (ctx->maxEyeHeight > 0 && ctx->maxEyeHeight < maxCapH) maxCapH = ctx->maxEyeHeight;
    if (maxCapW < OVERLAY_DANMAKU_PROJ_MIN_DIM) maxCapW = OVERLAY_DANMAKU_PROJ_MIN_DIM;
    if (maxCapH < OVERLAY_DANMAKU_PROJ_MIN_DIM) maxCapH = OVERLAY_DANMAKU_PROJ_MIN_DIM;

    if (dm->surroundProjSwapchain[0] == XR_NULL_HANDLE
            || dm->surroundProjSwapchain[1] == XR_NULL_HANDLE) {
        overlayDanmakuProjPoolInit(&dm->projPool);
    }

    int bucketW = dm->surroundProjAllocW;
    int bucketH = dm->surroundProjAllocH;
    int needRealloc = overlayStepDanmakuProjPool(&dm->projPool, wantW, wantH,
                                                 maxCapW, maxCapH, dragging, frameMonoNs,
                                                 &bucketW, &bucketH);
    if (!needRealloc
            && dm->surroundProjSwapchain[0] != XR_NULL_HANDLE
            && dm->surroundProjSwapchain[1] != XR_NULL_HANDLE) {
        return 1;
    }

    for (int eye = 0; eye < 2; eye++) {
        destroyArtSwapchain(ctx, &dm->surroundProjSwapchain[eye], &dm->surroundProjImages[eye]);
        dm->surroundProjImageCount[eye] = 0;
    }
    dm->surroundProjAllocW = 0;
    dm->surroundProjAllocH = 0;
    dm->surroundProjReady = 0;

    for (int eye = 0; eye < 2; eye++) {
        if (!createArtSwapchain(ctx, bucketW, bucketH,
                                eye == 0 ? "danmaku conical proj left" : "danmaku conical proj right",
                                &dm->surroundProjSwapchain[eye], &dm->surroundProjImages[eye],
                                &dm->surroundProjImageCount[eye])) {
            for (int k = 0; k <= eye; k++) {
                destroyArtSwapchain(ctx, &dm->surroundProjSwapchain[k], &dm->surroundProjImages[k]);
                dm->surroundProjImageCount[k] = 0;
            }
            overlayDanmakuProjPoolInit(&dm->projPool);
            dm->surroundProjFailed = 1;
            return 0;
        }
    }
    dm->surroundProjAllocW = bucketW;
    dm->surroundProjAllocH = bucketH;
    dm->surroundProjReady = 1;
    dm->projSwapCacheValid = 0;
    return 1;
}

static inline uint64_t fnvMixU32(uint64_t h, uint32_t v) {
    h ^= (uint64_t)v;
    h *= 1099511628211ULL;
    return h;
}

static inline uint32_t floatBitsU32(float f) {
    uint32_t b = 0;
    memcpy(&b, &f, sizeof(b));
    return b;
}

// Quantized (to-the-texel) content/layout fingerprint for S3 redundant-render avoidance.
static uint64_t computeDanmakuContentHash(const DanmakuState* dm,
                                          const OverlayDanmakuZoneLayout* renderLayout,
                                          float midPhiDeg, float farRelPhi,
                                          int visible, int showOutline, int outlineMode,
                                          int texW, int texH, int eyeCount, int dragging,
                                          float backingFeatherU, float backingFeatherV,
                                          float posFadeAlpha, float effOpacity) {
    uint64_t h = 14695981039346656037ULL;
    h = fnvMixU32(h, (uint32_t)texW);
    h = fnvMixU32(h, (uint32_t)texH);
    h = fnvMixU32(h, (uint32_t)eyeCount);
    h = fnvMixU32(h, (uint32_t)visible);
    h = fnvMixU32(h, (uint32_t)showOutline);
    h = fnvMixU32(h, (uint32_t)outlineMode);
    h = fnvMixU32(h, (uint32_t)dragging);
    h = fnvMixU32(h, (uint32_t)(dm->atlasRevision & 0xFFFFFFFFu));
    h = fnvMixU32(h, (uint32_t)(dm->atlasRevision >> 32));
    h = fnvMixU32(h, (uint32_t)renderLayout->effectivePos);
    h = fnvMixU32(h, (uint32_t)lrintf(renderLayout->widthDeg * 100.0f));
    h = fnvMixU32(h, (uint32_t)lrintf(renderLayout->heightDeg * 100.0f));
    h = fnvMixU32(h, (uint32_t)lrintf(renderLayout->featherDeg * 100.0f));
    h = fnvMixU32(h, (uint32_t)lrintf(renderLayout->texMarginV * 10000.0f));
    h = fnvMixU32(h, (uint32_t)lrintf(renderLayout->picU0 * 10000.0f));
    h = fnvMixU32(h, (uint32_t)lrintf(renderLayout->picV0 * 10000.0f));
    h = fnvMixU32(h, (uint32_t)lrintf(renderLayout->picU1 * 10000.0f));
    h = fnvMixU32(h, (uint32_t)lrintf(renderLayout->picV1 * 10000.0f));
    h = fnvMixU32(h, (uint32_t)lrintf(midPhiDeg * 100.0f));
    h = fnvMixU32(h, (uint32_t)lrintf(farRelPhi * 100.0f));
    h = fnvMixU32(h, (uint32_t)lrintf(dm->backingAlphaCurrent * 1000.0f));
    h = fnvMixU32(h, (uint32_t)lrintf(posFadeAlpha * 1000.0f));
    h = fnvMixU32(h, (uint32_t)lrintf(effOpacity * 1000.0f));
    h = fnvMixU32(h, (uint32_t)lrintf(backingFeatherU * 10000.0f));
    h = fnvMixU32(h, (uint32_t)lrintf(backingFeatherV * 10000.0f));
    float fw = (float)texW;
    float fh = (float)texH;
    for (int i = 0; i < visible; i++) {
        const DanmakuGpuInstance* inst = &dm->gpuInst[i];
        h = fnvMixU32(h, (uint32_t)lrintf(inst->rect[0] * fw));
        h = fnvMixU32(h, (uint32_t)lrintf(inst->rect[1] * fh));
        h = fnvMixU32(h, (uint32_t)lrintf(inst->rect[2] * fw));
        h = fnvMixU32(h, (uint32_t)lrintf(inst->rect[3] * fh));
        h = fnvMixU32(h, floatBitsU32(inst->uv[0]));
        h = fnvMixU32(h, floatBitsU32(inst->uv[1]));
        h = fnvMixU32(h, floatBitsU32(inst->uv[2]));
        h = fnvMixU32(h, floatBitsU32(inst->uv[3]));
        h = fnvMixU32(h, (uint32_t)lrintf(inst->colorAlpha[0] * 255.0f));
        h = fnvMixU32(h, (uint32_t)lrintf(inst->colorAlpha[1] * 255.0f));
        h = fnvMixU32(h, (uint32_t)lrintf(inst->colorAlpha[2] * 255.0f));
        h = fnvMixU32(h, (uint32_t)lrintf(inst->colorAlpha[3] * 255.0f));
        h = fnvMixU32(h, (uint32_t)lrintf(inst->phiDeg * 100.0f));
    }
    return h;
}

static int poseNearEqual(XrPosef a, XrPosef b, float posEps) {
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

static int danmakuProjSwapUnchanged(const DanmakuState* dm,
                                    const XrView locatedViews[ROOM_EYES],
                                    const OverlayDanmakuProjView pv[ROOM_EYES]) {
    if (!dm->projSwapCacheValid
            || dm->surroundProjAllocW != dm->projSwapCacheAllocW
            || dm->surroundProjAllocH != dm->projSwapCacheAllocH) {
        return 0;
    }
    const OverlaySurfaceGeom* a = &dm->lastSurface;
    const OverlaySurfaceGeom* b = &dm->projSwapCacheSurface;
    if (a->useCylinder != b->useCylinder
            || a->useConicalProjection != b->useConicalProjection
            || !poseNearEqual(a->axisPose, b->axisPose, 1e-4f)
            || !poseNearEqual(a->quadPose, b->quadPose, 1e-4f)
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
    for (int e = 0; e < ROOM_EYES; e++) {
        if (pv[e].visible != dm->projSwapCachePvVis[e]
                || pv[e].width != dm->projSwapCachePvW[e]
                || pv[e].height != dm->projSwapCachePvH[e]) {
            return 0;
        }
        if (!poseNearEqual(locatedViews[e].pose, dm->projSwapCacheViews[e].pose, 1e-4f)) {
            return 0;
        }
        if (fabsf(locatedViews[e].fov.angleLeft - dm->projSwapCacheViews[e].fov.angleLeft) > 1e-4f
                || fabsf(locatedViews[e].fov.angleRight - dm->projSwapCacheViews[e].fov.angleRight) > 1e-4f
                || fabsf(locatedViews[e].fov.angleUp - dm->projSwapCacheViews[e].fov.angleUp) > 1e-4f
                || fabsf(locatedViews[e].fov.angleDown - dm->projSwapCacheViews[e].fov.angleDown) > 1e-4f) {
            return 0;
        }
    }
    return 1;
}

// Renders great-circle SURROUND or hinged curved ABOVE/BELOW strips into per-eye narrowed-FOV
// projection swapchains with mipmapped/trilinear+aniso source sampling.
// Returns +1 on success, 0 on transient skip (outside FOV / pose invalid) or permanent failure
// (which sets dm->surroundProjFailed = 1 so caller immediately falls back to cylinder/quad).
static int renderConicalDanmakuProjection(XrCtx* ctx, DanmakuState* dm,
                                          const OverlayDanmakuZoneLayout* renderLayout,
                                          float midPhiDeg, float farRelPhi,
                                          int visible, int showOutline, int outlineMode,
                                          int texW, int texH, int eyeSrcCount, int dragging,
                                          float backingFeatherU, float backingFeatherV,
                                          float posFadeAlpha, float effOpacity,
                                          float zoneVMin, float zoneVMax,
                                          XrSpace viewSpace, int64_t frameMonoNs,
                                          int contentDirty) {
    if (!ensureDanmakuProjGl(ctx)) {
        dm->projSwapCacheValid = 0;
        return 0;
    }

    XrViewLocateInfo locateInfo = { XR_TYPE_VIEW_LOCATE_INFO };
    locateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    locateInfo.displayTime = ctx->predictedDisplayTime;
    locateInfo.space = viewSpace;
    XrViewState state = { XR_TYPE_VIEW_STATE };
    uint32_t viewCount = 0;
    XrView locatedViews[ROOM_EYES];
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        memset(&locatedViews[eye], 0, sizeof(locatedViews[eye]));
        locatedViews[eye].type = XR_TYPE_VIEW;
    }
    if (XR_FAILED(xrLocateViews(ctx->session, &locateInfo, &state, ROOM_EYES,
                                &viewCount, locatedViews))
            || viewCount < ROOM_EYES) {
        dm->projSwapCacheValid = 0;
        return 0;
    }
    XrViewStateFlags needed = XR_VIEW_STATE_ORIENTATION_VALID_BIT
            | XR_VIEW_STATE_POSITION_VALID_BIT;
    if ((state.viewStateFlags & needed) != needed) {
        dm->projSwapCacheValid = 0;
        return 0;
    }
    updateEyeSeparationFromViews(ctx, locatedViews);

    // Compute tight per-eye asymmetric FOV and native-density viewport from predicted eye poses
    OverlayDanmakuProjView pv[ROOM_EYES];
    int anyEyeVisible = 0;
    int maxWantW = OVERLAY_DANMAKU_PROJ_MIN_DIM;
    int maxWantH = OVERLAY_DANMAKU_PROJ_MIN_DIM;
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        overlayComputeDanmakuProjView(&dm->lastSurface,
                                      locatedViews[eye].pose, locatedViews[eye].fov,
                                      ctx->recommendedEyeWidth, ctx->recommendedEyeHeight,
                                      ctx->maxEyeWidth, ctx->maxEyeHeight, ctx->glMaxTextureSize,
                                      OVERLAY_DANMAKU_PROJ_FOV_MARGIN_DEG, &pv[eye]);
        if (pv[eye].visible) {
            anyEyeVisible = 1;
            if (pv[eye].width > maxWantW) maxWantW = pv[eye].width;
            if (pv[eye].height > maxWantH) maxWantH = pv[eye].height;
        }
    }
    if (!anyEyeVisible) {
        dm->projSwapCacheValid = 0;
        return 0;
    }

    OverlaySurroundSegment segs[OVERLAY_SURROUND_MAX_SEGMENTS];
    int segCount = overlayBuildSurroundFlatSegments(&dm->lastSurface, segs,
                                                    OVERLAY_SURROUND_MAX_SEGMENTS);
    if (segCount <= 0) {
        dm->projSwapCacheValid = 0;
        return 0;
    }

    if (!ensureDanmakuProjSrcTex(ctx, texW, texH, eyeSrcCount, dragging)
            || !ensureDanmakuProjSwapchains(ctx, maxWantW, maxWantH, dragging, frameMonoNs)) {
        dm->projSwapCacheValid = 0;
        return 0;
    }

    // Clamp active draw sub-rect inside current bucketed projSrcTex (drag may temporarily exceed)
    int drawTexW = texW > dm->projSrcW ? dm->projSrcW : texW;
    int drawTexH = texH > dm->projSrcH ? dm->projSrcH : texH;

    // Log resulting angular density once per configuration
    int logEye = pv[0].visible ? 0 : 1;
    if (dm->lastProjLogPos != renderLayout->effectivePos
            || dm->lastProjLogTexW != drawTexW || dm->lastProjLogTexH != drawTexH
            || dm->lastProjLogAllocW != dm->surroundProjAllocW
            || dm->lastProjLogAllocH != dm->surroundProjAllocH) {
        dm->lastProjLogPos = renderLayout->effectivePos;
        dm->lastProjLogTexW = drawTexW;
        dm->lastProjLogTexH = drawTexH;
        dm->lastProjLogAllocW = dm->surroundProjAllocW;
        dm->lastProjLogAllocH = dm->surroundProjAllocH;
        LOGI("depth3d: danmaku proj cfg pos=%d fov=%.1fx%.1f deg vp=%dx%d (alloc %dx%d) "
             "density=%.1fx%.1f px/deg (native %.1fx%.1f, src %dx%d in %dx%d)%s",
             renderLayout->effectivePos,
             pv[logEye].fovWDeg, pv[logEye].fovHDeg,
             pv[logEye].width, pv[logEye].height,
             dm->surroundProjAllocW, dm->surroundProjAllocH,
             pv[logEye].pxPerDegX, pv[logEye].pxPerDegY,
             pv[logEye].nativePxPerDegX, pv[logEye].nativePxPerDegY,
             drawTexW, drawTexH, dm->projSrcW, dm->projSrcH,
             (pv[logEye].cappedX || pv[logEye].cappedY) ? " [capped]" : "");
    }

    // 1. Render danmaku eye texture(s) into bucketed GL_RGBA8 projSrcTex sub-rect & build mips:
    //    clear the full bucket to transparent (0,0,0,0) first so unused area never bleeds into mips.
    //    S3: skip projSrcTex + mipgen whenever content/layout (to the texel) did not change;
    //    also obey debug.dreama.dm.projmip (0 = GL_LINEAR without glGenerateMipmap).
    int srcCount = eyeSrcCount == 2 ? 2 : 1;
    int useMip = ctx->dmProjMipEnabled ? 1 : 0;
    int mipToggled = (dm->projSrcMipState != useMip);
    if (mipToggled) {
        glActiveTexture(GL_TEXTURE0);
        for (int e = 0; e < srcCount; e++) {
            if (dm->projSrcTex[e] != 0) {
                glBindTexture(GL_TEXTURE_2D, dm->projSrcTex[e]);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                                useMip ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
            }
        }
        dm->projSrcMipState = useMip;
        dm->projSrcCacheValid = 0;
        dm->projSwapCacheValid = 0;
    }

    int needProjSrc = contentDirty || !dm->projSrcCacheValid
            || dm->projSrcCacheCount != srcCount
            || dm->projSrcCacheDrawW != drawTexW || dm->projSrcCacheDrawH != drawTexH
            || dm->projSrcCacheAllocW != dm->projSrcW || dm->projSrcCacheAllocH != dm->projSrcH;

    if (!needProjSrc && danmakuProjSwapUnchanged(dm, locatedViews, pv)) {
        ctx->frameProf.dmReused++;
        return 1;
    }

    if (needProjSrc) {
        // Source texture is changing, so the projection swapchain images are now
        // stale until both eyes are re-rendered and released below.
        dm->projSwapCacheValid = 0;
        if (visible > 0) {
            glBindBuffer(GL_ARRAY_BUFFER, dm->instVbo);
            glBufferSubData(GL_ARRAY_BUFFER, 0,
                            (GLsizeiptr)((size_t)visible * sizeof(DanmakuGpuInstance)),
                            dm->gpuInst);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
        }
        int srcGpuSlot = gpuTimerStageBegin(ctx, GPU_STAGE_DANMAKU);
        for (int e = 0; e < srcCount; e++) {
            glBindFramebuffer(GL_FRAMEBUFFER, dm->fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                                   dm->projSrcTex[e], 0);
            glViewport(0, 0, dm->projSrcW, dm->projSrcH);
            glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            float eyeSign = srcCount == 1 ? 0.0f : (e == 0 ? 1.0f : -1.0f);
            renderDanmakuEyePasses(dm, renderLayout, midPhiDeg, farRelPhi,
                                   visible, showOutline, outlineMode,
                                   drawTexW, drawTexH, eyeSign,
                                   backingFeatherU, backingFeatherV,
                                   posFadeAlpha, effOpacity, zoneVMin, zoneVMax);
            // Detach before glGenerateMipmap to avoid FBO feedback hazards on mobile GPUs
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
            if (useMip) {
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, dm->projSrcTex[e]);
                glGenerateMipmap(GL_TEXTURE_2D);
            }
        }
        gpuTimerStageEnd(ctx, GPU_STAGE_DANMAKU, srcGpuSlot);
        dm->projSrcCacheValid = 1;
        dm->projSrcCacheCount = srcCount;
        dm->projSrcCacheDrawW = drawTexW;
        dm->projSrcCacheDrawH = drawTexH;
        dm->projSrcCacheAllocW = dm->projSrcW;
        dm->projSrcCacheAllocH = dm->projSrcH;
    }

    // 2. Build N watertight flat trapezoid vertices with sub-rect UV scale inside projSrcTex
    float uScale = dm->projSrcW > 0 ? ((float)drawTexW / (float)dm->projSrcW) : 1.0f;
    float vScale = dm->projSrcH > 0 ? ((float)drawTexH / (float)dm->projSrcH) : 1.0f;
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
        float* vDst = dm->surroundVerts + i * 4 * 6;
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

    // 3. Acquire per-eye narrowed-FOV projection swapchains BEFORE opening GPU timer
    dm->projSwapCacheValid = 0;
    int acquired[ROOM_EYES] = { 0, 0 };
    uint32_t imgIdx[ROOM_EYES] = { 0, 0 };
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        if (!acquireAndWaitDanmakuChain(dm, dm->surroundProjSwapchain[eye], frameMonoNs,
                                        &imgIdx[eye], "danmaku conical projection")) {
            for (int k = 0; k < eye; k++) {
                if (acquired[k]) {
                    XrSwapchainImageReleaseInfo rel = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
                    xrReleaseSwapchainImage(dm->surroundProjSwapchain[k], &rel);
                }
            }
            dm->projSwapCacheValid = 0;
            return 0;
        }
        acquired[eye] = 1;
    }

    int projGpuSlot = gpuTimerStageBegin(ctx, GPU_STAGE_DANMAKU);
    glBindVertexArray(dm->surroundProjVao);
    glBindBuffer(GL_ARRAY_BUFFER, dm->surroundProjVbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0,
                    (GLsizeiptr)((size_t)segCount * 4 * 6 * sizeof(float)),
                    dm->surroundVerts);
    glUseProgram(dm->surroundProjProg);
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(dm->surroundProjTexUniform, 0);
    // Clamp UVs half a texel inside the active sub-rect to prevent sub-rect border bleed
    float halfU = dm->projSrcW > 0 ? (0.5f / (float)dm->projSrcW) : 0.0f;
    float halfV = dm->projSrcH > 0 ? (0.5f / (float)dm->projSrcH) : 0.0f;
    float maxU = uScale - halfU;
    float maxV = vScale - halfV;
    if (maxU < halfU) maxU = halfU;
    if (maxV < halfV) maxV = halfV;
    glUniform4f(dm->surroundProjUvClampUniform, halfU, halfV, maxU, maxV);

    glBindFramebuffer(GL_FRAMEBUFFER, dm->fbo);
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        int vpW = pv[eye].visible ? pv[eye].width : OVERLAY_DANMAKU_PROJ_MIN_DIM;
        int vpH = pv[eye].visible ? pv[eye].height : OVERLAY_DANMAKU_PROJ_MIN_DIM;
        if (vpW > dm->surroundProjAllocW) vpW = dm->surroundProjAllocW;
        if (vpH > dm->surroundProjAllocH) vpH = dm->surroundProjAllocH;

        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               dm->surroundProjImages[eye][imgIdx[eye]].image, 0);
        // Clear dynamic viewport + 4 px transparent border guard so shrinking vpW/vpH never bleeds
        int clearW = vpW + 4;
        if (clearW > dm->surroundProjAllocW) clearW = dm->surroundProjAllocW;
        int clearH = vpH + 4;
        if (clearH > dm->surroundProjAllocH) clearH = dm->surroundProjAllocH;
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, clearW, clearH);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);

        dm->surroundProjViews[eye].type = XR_TYPE_VIEW;
        dm->surroundProjViews[eye].next = NULL;
        dm->surroundProjViews[eye].pose = locatedViews[eye].pose;
        dm->surroundProjDrawW[eye] = vpW;
        dm->surroundProjDrawH[eye] = vpH;

        if (pv[eye].visible) {
            dm->surroundProjViews[eye].fov = pv[eye].fov;
            glBindTexture(GL_TEXTURE_2D, dm->projSrcTex[srcCount == 2 ? eye : 0]);
            glViewport(0, 0, vpW, vpH);
            float proj[16], view[16], viewProj[16];
            projectionFromFov(proj, pv[eye].fov, ROOM_NEAR_M, ROOM_FAR_MIN_M);
            viewFromPose(view, locatedViews[eye].pose);
            matMul(viewProj, proj, view);
            glUniformMatrix4fv(dm->surroundProjVpUniform, 1, GL_FALSE, viewProj);
            glDrawElements(GL_TRIANGLES, segCount * 6, GL_UNSIGNED_SHORT, (void*)0);
        }
        else {
            // Eye cannot see danmaku this frame: submit valid tiny transparent 1 deg frustum
            XrFovf f = locatedViews[eye].fov;
            float cx = 0.5f * (f.angleLeft + f.angleRight);
            float cy = 0.5f * (f.angleDown + f.angleUp);
            float half = 0.5f * ((float)M_PI / 180.0f);
            dm->surroundProjViews[eye].fov.angleLeft = cx - half;
            dm->surroundProjViews[eye].fov.angleRight = cx + half;
            dm->surroundProjViews[eye].fov.angleDown = cy - half;
            dm->surroundProjViews[eye].fov.angleUp = cy + half;
        }
    }
    gpuTimerStageEnd(ctx, GPU_STAGE_DANMAKU, projGpuSlot);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    int releaseOk = 1;
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        XrSwapchainImageReleaseInfo rel = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
        if (XR_FAILED(xrReleaseSwapchainImage(dm->surroundProjSwapchain[eye], &rel))) {
            releaseOk = 0;
        }
        dm->projSwapCacheViews[eye] = locatedViews[eye];
        dm->projSwapCachePvVis[eye] = pv[eye].visible;
        dm->projSwapCachePvW[eye] = pv[eye].width;
        dm->projSwapCachePvH[eye] = pv[eye].height;
    }
    if (releaseOk) {
        dm->projSwapCacheSurface = dm->lastSurface;
        dm->projSwapCacheAllocW = dm->surroundProjAllocW;
        dm->projSwapCacheAllocH = dm->surroundProjAllocH;
        dm->projSwapCacheValid = 1;
    }
    else {
        dm->projSwapCacheValid = 0;
    }
    return 1;
}

void danmakuRenderEyes(XrCtx* ctx, XrPosef screenPose,
                       float screenWidth, float screenHeight,
                       float screenRadius, int screenCurved,
                       int roomOn, float roomMaxWidthDeg,
                       float screenFovDeg, float screenVFovDeg,
                       float screenDistM, float viewerDistM,
                       float screenCenterElevDeg, float screenPitchDeg,
                       float subtitleBelowReserveDeg,
                       int headLocked, XrSpace viewSpace,
                       float dimmerAlpha, int inRoomOrVoid,
                       int outlineModeOverride,
                       float dt, int64_t frameMonoNs, int stereoActive) {
    if (ctx == NULL || !ctx->localMedia) {
        return;
    }
    DanmakuState* dm = &ctx->danmaku;
    dm->drawnScreenCenterElevDeg = screenCenterElevDeg;
    dm->drawnScreenPitchDeg = screenPitchDeg;
    dm->drawnSubtitleBelowReserveDeg = subtitleBelowReserveDeg > 0.0f ? subtitleBelowReserveDeg : 0.0f;

    // 0. Check for position-switch 200 ms fade-out (§6.13, B6d):
    //    when switching position with flying items on screen, hold incoming snapshot & atlas
    //    uploads while existing items fade 1.0 -> 0.0 at the old position, then switch cleanly.
    int hasPendingSnap = 0;
    int pendingEnabled = 0;
    int pendingPos = dm->position;
    int clearPending = 0;
    if (dm->lockReady) {
        pthread_mutex_lock(&dm->lock);
        hasPendingSnap = dm->snapshotDirty;
        pendingEnabled = dm->pendingEnabled;
        pendingPos = dm->pendingPosition;
        clearPending = dm->clearAtlasPending;
        pthread_mutex_unlock(&dm->lock);
    }
    int wasManualFading = dm->posFade.fadingOut;
    int adoptNow = overlayPosFadeStep(&dm->posFade, hasPendingSnap, pendingEnabled, pendingPos,
                                      dm->position,
                                      (dm->pipe.enabled && dm->pipe.itemCount > 0) ? 1 : 0,
                                      clearPending, dt);

    // 1. Drain atlas uploads FIRST when GL is already initialized so newly uploaded slot
    //    generations are recorded BEFORE the incoming snapshot is absorbed.
    DanmakuUploadSlotEvent uploadEvents[DANMAKU_MAX_UPLOADS_PER_FRAME + 2];
    int uploadEventCount = (adoptNow && dm->glReady)
            ? drainAtlasUploads(ctx, dm, uploadEvents, DANMAKU_MAX_UPLOADS_PER_FRAME + 2)
            : 0;

    // 2. Pop pending snapshot metadata
    DanmakuSnapshotInput snap;
    memset(&snap, 0, sizeof(snap));
    if (adoptNow) {
        takePendingSnapshot(dm, &snap);
    }

    // Effective zone live values (direct drag overrides stored overhang/gap/rows or surround sphere smoothly!)
    int liveSurroundDrag = (ctx->dmZoneDrag.active && ctx->dmZoneDrag.isSurroundDrag) ? 1 : 0;
    float effOverhang = (ctx->dmZoneDrag.active && !liveSurroundDrag)
            ? ctx->dmZoneDrag.curOverhangDeg : dm->overhangDeg;
    float effGap = (ctx->dmZoneDrag.active && !liveSurroundDrag)
            ? ctx->dmZoneDrag.curGapDeg : dm->gapDeg;
    int effRows = (ctx->dmZoneDrag.active && !liveSurroundDrag)
            ? ctx->dmZoneDrag.curRows : dm->rows;
    int effSurroundManual = liveSurroundDrag ? 1 : dm->surroundManual;
    float effSurroundAz = liveSurroundDrag ? ctx->dmZoneDrag.curSurroundAzOffsetDeg : dm->surroundAzOffsetDeg;
    float effSurroundElev = liveSurroundDrag ? ctx->dmZoneDrag.curSurroundElevDeg : dm->surroundElevDeg;
    float effSurroundRadius = liveSurroundDrag ? ctx->dmZoneDrag.curSurroundRadiusM : dm->surroundRadiusM;

    // Update surround anchor (head position at placement/recentre; re-anchors on > 0.5 m head move)
    Vec3 surroundAnchorPos = { 0.0f, 0.0f, 0.0f };
    if (headLocked && !roomOn) {
        dm->surroundAnchor.valid = 1;
        dm->surroundAnchor.pos = surroundAnchorPos;
        dm->surroundReanchorPending = 0;
    }
    else {
        Vec3 headNow = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
        overlayUpdateSurroundAnchor(&dm->surroundAnchor, headNow, 1, dm->surroundReanchorPending);
        dm->surroundReanchorPending = 0;
        surroundAnchorPos = dm->surroundAnchor.pos;
    }

    // Screen bottom-edge elevation profile across its full azimuth span relative to surround anchor
    OverlaySurroundEdgeProfile scrBotProfile;
    overlayComputeScreenBottomEdgeProfile(
            surroundAnchorPos, screenPose, screenWidth, screenHeight, screenRadius, screenCurved,
            &scrBotProfile);
    float scrBotWorldElevDeg = overlayComputeScreenBottomWorldElevDeg(
            surroundAnchorPos, screenPose, screenWidth, screenHeight, screenRadius, screenCurved,
            screenCenterElevDeg - screenVFovDeg * 0.5f);

    // 3. Resolve G5a + surround danmaku zone geometry & narrowing order
    OverlayDanmakuZoneConfig zcfg;
    memset(&zcfg, 0, sizeof(zcfg));
    zcfg.requestedPos = dm->position;
    zcfg.screenFovDeg = screenFovDeg;
    zcfg.screenVFovDeg = screenVFovDeg;
    zcfg.screenCenterElevDeg = screenCenterElevDeg;
    zcfg.hasScreenPitch = 1;
    zcfg.screenPitchDeg = screenPitchDeg;
    zcfg.hasScreenBotWorldElev = 1;
    zcfg.screenBotWorldElevDeg = scrBotWorldElevDeg;
    if (scrBotProfile.count > 0) {
        zcfg.hasScreenBotProfile = 1;
        zcfg.screenBotProfile = scrBotProfile;
    }
    zcfg.screenDistM = screenDistM;
    zcfg.cylinderSupported = ctx->cylinderSupported;
    zcfg.screenCurved = screenCurved;
    zcfg.screenRadius = screenRadius;
    zcfg.roomOn = roomOn;
    zcfg.roomMaxWidthDeg = roomMaxWidthDeg;
    zcfg.area = dm->area;
    zcfg.fontDeg = dm->fontDeg;
    zcfg.requestedOverhangDeg = effOverhang;
    zcfg.requestedGapDeg = effGap;
    zcfg.requestedRows = effRows;
    zcfg.belowTopOffsetDeg = subtitleBelowReserveDeg > 0.0f ? subtitleBelowReserveDeg : 0.0f;
    zcfg.surroundManual = effSurroundManual;
    zcfg.surroundAzOffsetDeg = effSurroundAz;
    zcfg.surroundElevDeg = effSurroundElev;
    zcfg.surroundRadiusM = effSurroundRadius;
    // The automatic band's near-screen fallback reads where the screen was put, latched, so a
    // head leaning in or back never swaps band and strip (and Kotlin reads the same state back)
    float placedForNear = ctx->screenSetDistM > 0.0f ? ctx->screenSetDistM : screenDistM;
    overlaySurroundNearStep(&dm->screenNear, &dm->screenNearSeeded, placedForNear);
    zcfg.hasScreenNear = 1;
    zcfg.screenNear = dm->screenNear;
    OverlaySurroundEdgeProfile stackBotProfile;
    memset(&stackBotProfile, 0, sizeof(stackBotProfile));
    if (zcfg.requestedPos == DANMAKU_POS_SURROUND && !zcfg.surroundManual && zcfg.belowTopOffsetDeg > 1e-4f) {
        // T3: Full-width world elevation profile of the under-screen stack bottom (subtitles + bar)
        // across the screen's horizontal span relative to surroundAnchorPos.
        float picBotRel = -screenVFovDeg * 0.5f;
        float subBotRel = picBotRel - zcfg.belowTopOffsetDeg;
        float barBotRel = overlayComputeControlBarBottomRelDeg(
                0, DANMAKU_POS_SURROUND, 0.0f, 1, subBotRel,
                screenFovDeg, screenVFovDeg, 1.0f);
        float stackBotRel = barBotRel < subBotRel ? barBotRel : subBotRel;
        overlayComputeUnderScreenStackBottomEdgeProfile(
                surroundAnchorPos, screenPose, screenWidth, screenRadius, screenCurved,
                screenDistM, stackBotRel, &stackBotProfile);
        if (stackBotProfile.count > 0) {
            zcfg.hasUnderScreenStackBotProfile = 1;
            zcfg.underScreenStackBotProfile = stackBotProfile;
        }
        float stackWorldElev = overlayComputeUnderScreenStackBottomWorldElevDeg(
                surroundAnchorPos, screenPose, screenWidth, screenRadius, screenCurved,
                screenDistM, stackBotRel, scrBotWorldElevDeg - (picBotRel - stackBotRel));
        zcfg.hasUnderScreenStackBotWorldElev = 1;
        zcfg.underScreenStackBotWorldElevDeg = stackWorldElev;
    }

    OverlayDanmakuZoneLayout layout;
    overlayResolveDanmakuZoneWithSideLatch(&zcfg, &dm->stripSide, &layout);

    // S7: A resize-driven effective position change (e.g. BELOW <-> ABOVE fallback) uses the
    // same 200 ms fade-out as a manual switch while holding the previous layout for rendering.
    int wantEnabled = snap.hasSnapshot ? snap.enabled : dm->pipe.enabled;
    if (wasManualFading && !dm->posFade.fadingOut && adoptNow) {
        overlayPosFadeSyncEffective(&dm->posFade, layout.effectivePos);
        dm->heldFadeLayout = layout;
        dm->heldFadeScreenNear = dm->screenNear;
        dm->hasHeldFadeLayout = 1;
    }
    int useHeldFadeLayout = overlayPosFadeStepEffective(
            &dm->posFade, layout.effectivePos,
            (dm->pipe.enabled && dm->pipe.itemCount > 0) ? 1 : 0,
            clearPending, wantEnabled, dt);
    if (!useHeldFadeLayout) {
        dm->heldFadeLayout = layout;
        dm->heldFadeScreenNear = dm->screenNear;
        dm->hasHeldFadeLayout = 1;
    }
    const OverlayDanmakuZoneLayout* renderLayout = (useHeldFadeLayout && dm->hasHeldFadeLayout)
            ? &dm->heldFadeLayout : &layout;
    // Published with the layout it goes with: while the fade holds the old zone, the old state
    int pubScreenNear = (useHeldFadeLayout && dm->hasHeldFadeLayout)
            ? dm->heldFadeScreenNear : dm->screenNear;

    // Publish picture-overlap vertical band atomically to xr_depth.c (0,0 = zero overlap!)
    uint32_t topBits = 0, botBits = 0;
    memcpy(&topBits, &renderLayout->picOverlapTopFrac, sizeof(topBits));
    memcpy(&botBits, &renderLayout->picOverlapBotFrac, sizeof(botBits));
    atomic_store_explicit(&ctx->danmakuBandTopBits, topBits, memory_order_relaxed);
    atomic_store_explicit(&ctx->danmakuBandBotBits, botBits, memory_order_relaxed);

    // 4. Step smoothed foreground content depth (0 when danmaku zone does NOT overlap picture!)
    int overlapsPicture = (renderLayout->picOverlapBotFrac > renderLayout->picOverlapTopFrac + 1e-3f) ? 1 : 0;
    float targetContentPhi = 0.0f;
    if (overlapsPicture) {
        uint32_t rawBits = atomic_load_explicit(&ctx->depthContentPhiBits, memory_order_relaxed);
        float measuredPhi = 0.0f;
        memcpy(&measuredPhi, &rawBits, sizeof(measuredPhi));
        targetContentPhi = overlayResolveContentPhi(stereoActive, ctx->stereoSourceFormat,
                                                    measuredPhi);
    }
    ctx->danmakuContentPhiSmoothed = overlayStepContentDepth(ctx->danmakuContentPhiSmoothed,
                                                             targetContentPhi, dt);

    // M1: Use placed screenDistM to ignore light head lean while strictly enforcing the 1.50 m
    // comfort floor and 1.5 deg disparity limit against the real viewer distance `viewerDistM`.
    overlayComputeDepthLayersPctForViewer(ctx->danmakuContentPhiSmoothed, dm->floatAuto,
                                          dm->floatPct, dm->spreadPct, screenDistM, viewerDistM,
                                          renderLayout->effectivePos, dm->debugLiftInsideCap,
                                          &snap.nextDepth);
    // T3: Publish the active (held during fade, else resolved) layout so control-bar yield,
    // toast/readout drop, zone hit test, shadow clip, readout, and Kotlin lane layout stay aligned.
    overlayPublishDanmakuLayout(&layout, &dm->heldFadeLayout,
                                useHeldFadeLayout, dm->hasHeldFadeLayout,
                                &snap.nextDepth, &dm->lastLayout);
    dm->lastDepth = snap.nextDepth;
    if (dm->lockReady) {
        pthread_mutex_lock(&dm->lock);
        dm->publishedLayout = dm->lastLayout;
        dm->publishedLayoutLiveDrag = ctx->dmZoneDrag.active ? 1 : 0;
        dm->publishedLayoutReqPos = dm->position;
        dm->publishedLayoutReqArea = dm->area;
        dm->publishedLayoutReqRows = dm->rows;
        dm->publishedLayoutReqFontDeg = dm->fontDeg;
        dm->publishedLayoutReqOverhangDeg = dm->overhangDeg;
        dm->publishedLayoutReqGapDeg = dm->gapDeg;
        dm->publishedLayoutReqSurroundManual = dm->surroundManual;
        dm->publishedScreenNear = pubScreenNear;
        dm->publishedLayoutValid = 1;
        pthread_mutex_unlock(&dm->lock);
    }

    // Pre-compute 3D surface placement at real mid distance d_mid (shared by xr_input.c ray hit!).
    // Great-circle SURROUND submits directly as a native pitched cylinder layer whenever
    // XR_KHR_composition_layer_cylinder is supported (debug.dreama.dm.proj=2 forces segmented
    // projection for headset A/B comparison).
    // The band is levelled at the viewer's head yaw (no tracked head yet: at the content centre,
    // i.e. the fixed band of a viewer facing it).
    // SURROUND levels its band where the viewer looks: in the anchor's (LOCAL) frame, the yaw
    // that makes the band level where the gaze column crosses it (the head's heading with the
    // head at the anchor), 0 when head-locked (the band then sits in the head frame, levelled
    // straight ahead). From the head's orientation whenever tracking has one: with
    // orientation-only tracking the position is the last one known and the band still turns.
    if (headLocked && !roomOn) {
        dm->surroundHeadYawRad = 0.0f;
        dm->surroundHeadYawValid = 1;
    }
    else if (ctx->headWorldOriValid || ctx->headWorldPoseValid) {
        XrQuaternionf ori = ctx->headWorldOriValid ? ctx->headWorldOri
                                                   : ctx->headWorldPose.orientation;
        Vec3 headNow = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
        int yawValid = 0;
        dm->surroundHeadYawRad = overlaySurroundStepLevelYaw(
                ori, headNow, surroundAnchorPos, &dm->lastLayout, screenDistM,
                dm->surroundHeadYawRad, dm->surroundHeadYawValid, &yawValid);
        dm->surroundHeadYawValid = yawValid;
    }
    float surroundLevelYaw = dm->surroundHeadYawValid
            ? dm->surroundHeadYawRad
            : overlaySurroundContentYawRad(surroundAnchorPos, screenPose, &dm->lastLayout);
    float surroundCenterElevDeg = 0.5f * (dm->lastLayout.topElevDeg + dm->lastLayout.botElevDeg);
    // The texture (band frame, comment layout, clearance fade) follows the level yaw in steps;
    // every surface below is computed at the texture yaw and then turned onto the level yaw.
    if (dm->surroundHeadYawValid) {
        dm->surroundTexYawRad = overlaySurroundStepTexYaw(
                surroundLevelYaw, surroundCenterElevDeg, dm->surroundTexYawRad,
                dm->surroundTexYawValid);
        dm->surroundTexYawValid = 1;
    }
    else {
        dm->surroundTexYawRad = surroundLevelYaw;
        dm->surroundTexYawValid = 0;
    }
    float surroundHeadYaw = dm->surroundTexYawRad;
    int surroundTurnLayer = dm->lastLayout.effectivePos == DANMAKU_POS_SURROUND ? 1 : 0;
    if (dm->lastLayout.effectivePos == DANMAKU_POS_SURROUND) {
        int surCylSup = (ctx->dmProjEnabled == 2) ? 0 : ctx->cylinderSupported;
        dm->lastSurfaceValid = overlayComputeSurroundSurfaceAtHeadYaw(
                surroundAnchorPos, screenPose, screenDistM,
                surCylSup, &dm->lastLayout, surroundHeadYaw, &dm->lastSurface);
        overlaySurroundApplyLevelResidual(&dm->lastSurface, surroundAnchorPos,
                                          surroundCenterElevDeg, surroundHeadYaw,
                                          surroundLevelYaw);
        overlayComputeSurroundBandFrame(surroundAnchorPos, screenPose, &dm->lastLayout,
                                        surroundHeadYaw, &dm->surroundBand);
    }
    else {
        dm->lastSurfaceValid = overlayComputeDanmakuZoneSurface(
                screenPose, screenWidth, screenHeight, screenRadius, screenCurved,
                ctx->cylinderSupported, roomOn, screenDistM, screenCenterElevDeg,
                snap.nextDepth.midDistM, &dm->lastLayout, &dm->lastSurface);
    }

    // 5. Staggered 4-stage lazy GL init & bucketed swapchain sizing (B4/S1/T5)
    int outlineMode = wantEnabled
            ? (outlineModeOverride > DANMAKU_OUTLINE_NONE ? outlineModeOverride : dm->outlineRequested)
            : DANMAKU_OUTLINE_NONE;
    int dragging = overlayIsDanmakuBucketDragActive(
            ctx->dmZoneDrag.active, ctx->screenAdjustActive, ctx->grabMode,
            ctx->paletteSliderDragging, ctx->palette.handRowDragging,
            ctx->screenCtrl.stickXIntent == SCREEN_STICK_INTENT_PALETTE_ROW ? 1 : 0);
    if (overlayShouldInitDanmakuGl(wantEnabled, outlineMode)
            && !atomic_load_explicit(&dm->glFailed, memory_order_relaxed)) {
        int nextAllocW = dm->bucket.curW;
        int nextAllocH = dm->bucket.curH;
        int needBucket = overlayDanmakuBucketShouldResize(
                &dm->bucket, renderLayout->texW, renderLayout->texH, dragging, frameMonoNs,
                &nextAllocW, &nextAllocH);
        if (dm->glReady && needBucket) {
            // Recreate ONLY the eye swapchains outside active drag; shaders & atlas remain intact!
            for (int eye = 0; eye < 2; eye++) {
                destroyArtSwapchain(ctx, &dm->eyeSwapchain[eye], &dm->eyeImages[eye]);
                dm->eyeImageCount[eye] = 0;
            }
            overlayDanmakuBucketBeginResize(&dm->bucket, nextAllocW, nextAllocH);
            dm->allocTexW = dm->bucket.curW;
            dm->allocTexH = dm->bucket.curH;
            dm->glReady = 0;
            dm->glInitStage = 2;
            dm->directCacheValid = 0;
        }
        else if (!dm->glReady && dm->bucket.curW <= 0) {
            overlayDanmakuBucketBeginResize(&dm->bucket, nextAllocW, nextAllocH);
            dm->allocTexW = dm->bucket.curW;
            dm->allocTexH = dm->bucket.curH;
        }
        if (!dm->glReady) {
            if (danmakuStepInitGl(ctx, frameMonoNs) && adoptNow) {
                uploadEventCount = drainAtlasUploads(ctx, dm, uploadEvents,
                                                     DANMAKU_MAX_UPLOADS_PER_FRAME + 2);
            }
        }
    }

    // 6. Execute shared pure-C render-frame pipeline (passing renderLayout so any transient
    //    row-count/height change before Kotlin's next tick remaps surviving lanes at 1:1 aspect)
    int anyParallax = 0;
    snap.renderLayout = renderLayout;
    int visible = danmakuPipelineStepFrame(&dm->pipe,
                                           uploadEvents, uploadEventCount,
                                           &snap,
                                           frameMonoNs, dt,
                                           dm->gpuInst, DANMAKU_MAX_ITEMS,
                                           &anyParallax);

    // SURROUND: the pipeline lays content out in world azimuth across the content window; map it
    // onto the band levelled at this frame's head yaw. The texture then covers the band angles of
    // the content window (renderBand below), and in auto placement comments entering the screen /
    // under-screen stack clearance at this head yaw fade out (rows never change with head yaw).
    int surroundBandActive = (renderLayout->effectivePos == DANMAKU_POS_SURROUND
            && dm->lastLayout.effectivePos == DANMAKU_POS_SURROUND
            && dm->surroundBand.valid) ? 1 : 0;
    OverlaySurroundClearance surroundClr;
    memset(&surroundClr, 0, sizeof(surroundClr));
    OverlayDanmakuZoneLayout renderBand;
    if (surroundBandActive) {
        if (!dm->lastLayout.surroundManual && scrBotProfile.count > 0) {
            surroundClr.active = 1;
            surroundClr.screenBot = scrBotProfile;
            if (zcfg.hasUnderScreenStackBotProfile) {
                surroundClr.hasStackBot = 1;
                surroundClr.stackBot = stackBotProfile;
            }
        }
        visible = overlaySurroundRemapInstancesCached(&dm->surroundBand,
                                                      surroundClr.active ? &surroundClr : NULL,
                                                      &dm->surroundRemapCache,
                                                      dm->gpuInst, visible);
        renderBand = *renderLayout;
        renderBand.widthDeg = dm->surroundBand.bandWidthDeg;
        float hole[4];
        overlaySurroundClearanceBackingHole(&dm->surroundBand,
                                            surroundClr.active ? &surroundClr : NULL,
                                            renderLayout->texMarginV, hole);
        renderBand.picU0 = hole[0];
        renderBand.picV0 = hole[1];
        renderBand.picU1 = hole[2];
        renderBand.picV1 = hole[3];
        if (!(hole[0] < hole[2] && hole[1] < hole[3])) {
            renderBand.picU0 = 1.0f;
            renderBand.picU1 = 0.0f;
            renderBand.picV0 = 1.0f;
            renderBand.picV1 = 0.0f;
        }
    }
    // Texture-space layout of what is drawn (the band for SURROUND); the shadow below keeps the
    // picture rectangle of the resolved layout.
    const OverlayDanmakuZoneLayout* texLayout = surroundBandActive ? &renderBand : renderLayout;

    // Step off-picture soft backing opacity with 300 ms smooth ease
    float backingTarget = (wantEnabled && (visible > 0 || outlineMode > DANMAKU_OUTLINE_NONE))
            ? overlayComputeBackingTargetAlpha(dm->backingMode, inRoomOrVoid, dimmerAlpha)
            : 0.0f;
    if (renderLayout->effectivePos == DANMAKU_POS_INSIDE) {
        backingTarget = 0.0f;
    }
    dm->backingAlphaCurrent = overlayStepBackingAlpha(dm->backingAlphaCurrent, backingTarget, dt);

    int showOutline = (wantEnabled && outlineMode > DANMAKU_OUTLINE_NONE
            && (renderLayout->effectivePos != DANMAKU_POS_SURROUND
                || outlineMode == DANMAKU_OUTLINE_HOVER
                || outlineMode == DANMAKU_OUTLINE_GRAB)) ? 1 : 0;
    if (!dm->glReady || !dm->lastSurfaceValid || (visible == 0 && !showOutline)) {
        dm->zoneActive = 0;
        dm->drawnEyes = 0;
        dm->drawnShadow = 0;
        dm->drawnSurroundProj = 0;
        dm->directCacheValid = 0;
        dm->projSrcCacheValid = 0;
        dm->projSwapCacheValid = 0;
        dm->shadowCacheValid = 0;
        return;
    }

    // S1: Surround band uses real spherical depth only (no extra stereo pop-out -> 1 eye texture).
    if (renderLayout->effectivePos == DANMAKU_POS_SURROUND) {
        anyParallax = 0;
    }

    // If off-picture backing is visible and far != mid, need 2 eyes so backing sits at far depth
    float farRelPhi = snap.nextDepth.farPhiDeg - snap.nextDepth.midPhiDeg;
    if (dm->backingAlphaCurrent > 0.002f && fabsf(farRelPhi) > 0.002f) {
        anyParallax = 1;
    }

    int texW = texLayout->texW;
    int texH = texLayout->texH;
    if (dm->allocTexW > 0 && texW > dm->allocTexW) texW = dm->allocTexW;
    if (dm->allocTexH > 0 && texH > dm->allocTexH) texH = dm->allocTexH;
    int eyeCount = anyParallax ? 2 : 1;
    // Hinged curved ABOVE/BELOW strips (when a rigid tilted cylinder would pull the hinge edge
    // > 2 mm off the screen edge) and cylinderless SURROUND (or debug.dreama.dm.proj=2) render
    // into a single stereo projection layer of watertight flat segments; cylinder-capable SURROUND
    // submits directly as a native pitched XrCompositionLayerCylinderKHR without a projection pass.
    int needConicalProj = dm->lastSurface.useConicalProjection ? 1 : 0;
    // S3: debug.dreama.dm.proj=0 forces the non-projection cylinder/quad fallback path for A/B
    // testing without latching surroundProjFailed so flipping back to 1/2 works live.
    if (needConicalProj && !ctx->dmProjEnabled) {
        dm->lastSurfaceValid = overlayComputeDanmakuFallbackSurfaceAtHeadYaw(
                surroundAnchorPos, screenPose, screenWidth, screenHeight,
                screenRadius, screenCurved, ctx->cylinderSupported, roomOn,
                screenDistM, screenCenterElevDeg, snap.nextDepth.midDistM,
                &dm->lastLayout, surroundHeadYaw, &dm->lastSurface);
        if (surroundTurnLayer) {
            overlaySurroundApplyLevelResidual(&dm->lastSurface, surroundAnchorPos,
                                              surroundCenterElevDeg, surroundHeadYaw,
                                              surroundLevelYaw);
        }
        needConicalProj = 0;
        dm->projSwapCacheValid = 0;
    }

    if (ctx->srgbWriteControl) {
        glDisable(GL_FRAMEBUFFER_SRGB_EXT);
    }
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glBindFramebuffer(GL_FRAMEBUFFER, dm->fbo);

    float paddedH = (renderLayout->texMarginV > 0.001f && renderLayout->texMarginV < 0.45f)
            ? (renderLayout->heightDeg / (1.0f - 2.0f * renderLayout->texMarginV))
            : (renderLayout->heightDeg + OVERLAY_ZONE_TEX_MARGIN_DEG);
    float backingFeatherU = OVERLAY_BACKING_FEATHER_DEG / (texLayout->widthDeg > 1.0f ? texLayout->widthDeg : 50.0f);
    float backingFeatherV = OVERLAY_BACKING_FEATHER_DEG / (paddedH > 0.15f ? paddedH : 10.0f);
    if (backingFeatherV > 0.25f) backingFeatherV = 0.25f;
    float posFadeAlpha = dm->posFade.alpha;
    float effOpacity = dm->globalOpacity * posFadeAlpha;
    float zoneVMin = renderLayout->texMarginV;
    float zoneVMax = 1.0f - renderLayout->texMarginV;

    // Danmaku gives way to the subtitles showing (as drawn last frame, carried on by their
    // motion): the comments crossing them, seen from the head, fade there. On the surface the
    // comments are drawn on this frame, before the content hash (alpha is part of the content).
    {
        for (int i = 0; i < uploadEventCount; i++) {
            if (uploadEvents[i].isClear) {
                // Slot generations start over with the atlas
                overlayDanmakuGiveWayReset(&dm->giveWay);
                break;
            }
        }
        int subShowing = (ctx->subtitleVisible && ctx->subtitleSwapchain != XR_NULL_HANDLE
                && ctx->subtitleCueId != 0u
                && ctx->subtitleArtReady == (int)ctx->subtitleCueId) ? 1 : 0;
        Vec3 eye = { 0.0f, 0.0f, 0.0f };
        if (!(headLocked && !roomOn)) {
            eye = (Vec3){ ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
        }
        OverlayGiveWayKeepOut giveWayKo;
        int giveWayOn = (subShowing && overlayGiveWayKeepOutBuild(&ctx->subtitleGiveWay,
                                                                  ctx->subtitleContentFrac, eye,
                                                                  OVERLAY_GIVEWAY_MARGIN_DEG,
                                                                  &giveWayKo)) ? 1 : 0;
        OverlaySurfaceGeom gwSurf = dm->lastSurface;
        if (needConicalProj && dm->surroundProjFailed) {
            // Drawn on the fallback layer below
            overlayComputeDanmakuFallbackSurfaceAtHeadYaw(
                    surroundAnchorPos, screenPose, screenWidth, screenHeight,
                    screenRadius, screenCurved, ctx->cylinderSupported, roomOn,
                    screenDistM, screenCenterElevDeg, snap.nextDepth.midDistM,
                    &dm->lastLayout, surroundHeadYaw, &gwSurf);
            if (surroundTurnLayer) {
                overlaySurroundApplyLevelResidual(&gwSurf, surroundAnchorPos,
                                                  surroundCenterElevDeg, surroundHeadYaw,
                                                  surroundLevelYaw);
            }
        }
        overlayDanmakuGiveWayStep(&dm->giveWay, giveWayOn ? &giveWayKo : NULL,
                                  &gwSurf, texLayout->widthDeg > 1.0f ? texLayout->widthDeg : 50.0f,
                                  paddedH, snap.nextDepth.midPhiDeg, dt, dm->gpuInst, visible);
    }

    uint64_t contentHash = computeDanmakuContentHash(
            dm, texLayout, snap.nextDepth.midPhiDeg, farRelPhi,
            visible, showOutline, outlineMode, texW, texH, eyeCount, dragging,
            backingFeatherU, backingFeatherV, posFadeAlpha, effOpacity);
    int contentDirty = (contentHash != dm->lastContentHash
            || visible != dm->lastContentVisible
            || texW != dm->lastContentTexW
            || texH != dm->lastContentTexH
            || eyeCount != dm->lastContentEyeCount
            || showOutline != dm->lastContentShowOutline
            || outlineMode != dm->lastContentOutlineMode
            || dm->atlasRevision != dm->lastContentAtlasRev);

    int projRendered = 0;
    int directDrawn = 0;
    int instUploaded = 0;
    if (needConicalProj) {
        if (!dm->surroundProjFailed) {
            projRendered = renderConicalDanmakuProjection(
                    ctx, dm, texLayout, snap.nextDepth.midPhiDeg, farRelPhi,
                    visible, showOutline, outlineMode,
                    texW, texH, eyeCount, dragging,
                    backingFeatherU, backingFeatherV,
                    posFadeAlpha, effOpacity, zoneVMin, zoneVMax,
                    viewSpace, frameMonoNs, contentDirty);
            if (projRendered) {
                dm->directCacheValid = 0;
                instUploaded = 1;
            }
        }
        if (dm->surroundProjFailed) {
            // Fall back to coplanar strip or pitched great-circle surround cylinder/quad so danmaku
            // never disappears for the session when projection GL/swapchain setup fails.
            if (!dm->surroundProjFallbackLogged) {
                dm->surroundProjFallbackLogged = 1;
                LOGW("depth3d: danmaku projection pass failed; falling back to %s layer",
                     dm->lastLayout.effectivePos == DANMAKU_POS_SURROUND
                             ? "pitched surround cylinder/quad" : "coplanar strip cylinder/quad");
            }
            dm->lastSurfaceValid = overlayComputeDanmakuFallbackSurfaceAtHeadYaw(
                    surroundAnchorPos, screenPose, screenWidth, screenHeight,
                    screenRadius, screenCurved, ctx->cylinderSupported, roomOn,
                    screenDistM, screenCenterElevDeg, snap.nextDepth.midDistM,
                    &dm->lastLayout, surroundHeadYaw, &dm->lastSurface);
            if (surroundTurnLayer) {
                overlaySurroundApplyLevelResidual(&dm->lastSurface, surroundAnchorPos,
                                                  surroundCenterElevDeg, surroundHeadYaw,
                                                  surroundLevelYaw);
            }
            needConicalProj = 0;
            dm->projSwapCacheValid = 0;
        }
    }

    if (!needConicalProj && dm->lastSurfaceValid) {
        dm->projSwapCacheValid = 0;
        int canReuseDirect = !contentDirty && dm->directCacheValid
                && dm->directCacheEyeCount == eyeCount
                && dm->directCacheTexW == texW
                && dm->directCacheTexH == texH;
        if (canReuseDirect) {
            directDrawn = eyeCount;
            ctx->frameProf.dmReused++;
        }
        else {
            // Invalidate before acquire/draw so any failure never reuses stale images.
            dm->directCacheValid = 0;
            dm->projSwapCacheValid = 0;
            if (visible > 0) {
                glBindBuffer(GL_ARRAY_BUFFER, dm->instVbo);
                glBufferSubData(GL_ARRAY_BUFFER, 0,
                                (GLsizeiptr)((size_t)visible * sizeof(DanmakuGpuInstance)),
                                dm->gpuInst);
                glBindBuffer(GL_ARRAY_BUFFER, 0);
                instUploaded = 1;
            }
            int allReleased = 1;
            for (int eye = 0; eye < eyeCount; eye++) {
                uint32_t imgIdx = 0;
                if (!acquireAndWaitDanmakuChain(dm, dm->eyeSwapchain[eye], frameMonoNs,
                                                &imgIdx, "danmaku eye")) {
                    allReleased = 0;
                    break;
                }
                int eyeGpuSlot = gpuTimerStageBegin(ctx, GPU_STAGE_DANMAKU);
                glBindFramebuffer(GL_FRAMEBUFFER, dm->fbo);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                                       dm->eyeImages[eye][imgIdx].image, 0);
                float eyeSign = eyeCount == 1 ? 0.0f : (eye == 0 ? 1.0f : -1.0f);
                renderDanmakuEyePasses(dm, texLayout, snap.nextDepth.midPhiDeg, farRelPhi,
                                       visible, showOutline, outlineMode,
                                       texW, texH, eyeSign,
                                       backingFeatherU, backingFeatherV,
                                       posFadeAlpha, effOpacity, zoneVMin, zoneVMax);
                gpuTimerStageEnd(ctx, GPU_STAGE_DANMAKU, eyeGpuSlot);
                XrSwapchainImageReleaseInfo rel = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
                if (XR_FAILED(xrReleaseSwapchainImage(dm->eyeSwapchain[eye], &rel))) {
                    allReleased = 0;
                }
                directDrawn++;
            }
            if (allReleased && directDrawn == eyeCount) {
                dm->directCacheValid = 1;
                dm->directCacheEyeCount = eyeCount;
                dm->directCacheTexW = texW;
                dm->directCacheTexH = texH;
            }
        }
    }

    OverlayDanmakuFrameState frameState;
    overlayResolveDanmakuFrameState(dm->glReady, dm->lastSurfaceValid,
                                    visible, showOutline,
                                    needConicalProj, projRendered,
                                    eyeCount, directDrawn, &frameState);
    int anyLayerSubmitted = (frameState.submitProjLayer || frameState.submitDirectEyes > 0) ? 1 : 0;

    // Optional screen-plane drop shadow (default OFF, 1 lazily-allocated layer when enabled & overlapping picture)
    int drawnShadow = 0;
    if (anyLayerSubmitted && dm->shadowOn && visible > 0 && overlapsPicture
            && renderLayout->picU0 < renderLayout->picU1
            && renderLayout->picV0 < renderLayout->picV1
            && ensureDanmakuShadowResources(ctx)) {
        if (!contentDirty && dm->shadowCacheValid && dm->shadowCacheVisible == visible) {
            drawnShadow = 1;
        }
        else {
            dm->shadowCacheValid = 0;
            if (!instUploaded && visible > 0) {
                glBindBuffer(GL_ARRAY_BUFFER, dm->instVbo);
                glBufferSubData(GL_ARRAY_BUFFER, 0,
                                (GLsizeiptr)((size_t)visible * sizeof(DanmakuGpuInstance)),
                                dm->gpuInst);
                glBindBuffer(GL_ARRAY_BUFFER, 0);
            }
            uint32_t shIdx = 0;
            if (acquireAndWaitDanmakuChain(dm, dm->shadowSwapchain, frameMonoNs,
                                           &shIdx, "danmaku shadow")) {
                int shGpuSlot = gpuTimerStageBegin(ctx, GPU_STAGE_DANMAKU);
                glBindFramebuffer(GL_FRAMEBUFFER, dm->fbo);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                                       dm->shadowImages[shIdx].image, 0);
                glViewport(0, 0, DANMAKU_SHADOW_TEX_W, DANMAKU_SHADOW_TEX_H);
                glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
                glClear(GL_COLOR_BUFFER_BIT);

                glUseProgram(dm->shadowProgram);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, dm->atlasTex);
                glUniform1i(dm->shAtlasUniform, 0);
                glUniform4f(dm->shPicRectUniform, renderLayout->picU0, renderLayout->picV0,
                            renderLayout->picU1, renderLayout->picV1);
                glUniform2f(dm->shOffsetUVUniform,
                            OVERLAY_SHADOW_OFFSET_DEG / (renderLayout->widthDeg > 1.0f ? renderLayout->widthDeg : 50.0f),
                            OVERLAY_SHADOW_OFFSET_DEG / (paddedH > 0.5f ? paddedH : 10.0f));
                glUniform1f(dm->shGlobalOpacityUniform, effOpacity);
                // ~0.3 deg half-kernel step in atlas UV space -> ~0.6 deg soft blur
                glUniform2f(dm->shBlurStepUVUniform, 6.0f / (float)DANMAKU_ATLAS_W,
                            6.0f / (float)DANMAKU_ATLAS_H);
                glBindVertexArray(dm->vao);
                glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, visible);
                gpuTimerStageEnd(ctx, GPU_STAGE_DANMAKU, shGpuSlot);

                XrSwapchainImageReleaseInfo rel = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
                if (XR_SUCCEEDED(xrReleaseSwapchainImage(dm->shadowSwapchain, &rel))) {
                    dm->shadowCacheValid = 1;
                    dm->shadowCacheVisible = visible;
                }
                drawnShadow = 1;
            }
        }
    }
    else {
        dm->shadowCacheValid = 0;
    }

    if (anyLayerSubmitted) {
        dm->lastContentHash = contentHash;
        dm->lastContentVisible = visible;
        dm->lastContentTexW = texW;
        dm->lastContentTexH = texH;
        dm->lastContentEyeCount = eyeCount;
        dm->lastContentShowOutline = showOutline;
        dm->lastContentOutlineMode = outlineMode;
        dm->lastContentAtlasRev = dm->atlasRevision;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindVertexArray(0);
    glDisable(GL_BLEND);

    dm->zoneActive = frameState.zoneActive;
    dm->drawnEyes = frameState.submitDirectEyes;
    dm->drawnShadow = drawnShadow;
    dm->drawnSurroundProj = frameState.submitProjLayer;
    dm->drawnTexW = texW;
    dm->drawnTexH = texH;
    dm->drawnAreaBotFrac = dm->areaBotFrac;
    dm->drawnMidDistM = snap.nextDepth.midDistM;
    dm->drawnScreenCenterElevDeg = screenCenterElevDeg;
    dm->drawnScreenPitchDeg = screenPitchDeg;
    dm->drawnSubtitleBelowReserveDeg = subtitleBelowReserveDeg > 0.0f ? subtitleBelowReserveDeg : 0.0f;
}

// ---- JNI bridge called strictly off render thread (from dedicated danmaku worker) ----

JNIEXPORT jint JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeGetDanmakuUploadQueueFree(
        JNIEnv* env, jobject thiz, jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || !ctx->localMedia || !ctx->danmaku.lockReady
            || atomic_load_explicit(&ctx->danmaku.glFailed, memory_order_relaxed)) {
        return 0;
    }
    DanmakuState* dm = &ctx->danmaku;
    pthread_mutex_lock(&dm->lock);
    int freeSlots = DANMAKU_UPLOAD_QUEUE_CAP - dm->uploadCount;
    pthread_mutex_unlock(&dm->lock);
    return freeSlots > 0 ? freeSlots : 0;
}

JNIEXPORT jboolean JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadDanmakuAtlasPatch(
        JNIEnv* env, jobject thiz, jlong handle, jint x, jint y, jint w, jint h,
        jint slotIndex, jint slotGen, jobject rgbaPixels) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || !ctx->localMedia || !ctx->danmaku.lockReady || rgbaPixels == NULL
            || atomic_load_explicit(&ctx->danmaku.glFailed, memory_order_relaxed)) {
        return JNI_FALSE;
    }
    if (slotIndex < 0 || slotIndex >= DANMAKU_MAX_SLOTS || slotGen <= 0) {
        return JNI_FALSE;
    }
    int bytes = w * h * 4;
    if (w <= 0 || h <= 0 || bytes <= 0 || bytes > DANMAKU_PATCH_MAX_BYTES
            || x < 0 || y < 0 || x + w > DANMAKU_ATLAS_W || y + h > DANMAKU_ATLAS_H) {
        return JNI_FALSE;
    }
    void* src = (*env)->GetDirectBufferAddress(env, rgbaPixels);
    jlong cap = (*env)->GetDirectBufferCapacity(env, rgbaPixels);
    if (src == NULL || cap < bytes) {
        return JNI_FALSE;
    }

    DanmakuState* dm = &ctx->danmaku;
    pthread_mutex_lock(&dm->lock);
    if (dm->uploadCount >= DANMAKU_UPLOAD_QUEUE_CAP) {
        pthread_mutex_unlock(&dm->lock);
        return JNI_FALSE;
    }
    DanmakuAtlasPatch* slot = &dm->uploadQueue[dm->uploadTail];
    if (slot->data == NULL) {
        slot->data = (unsigned char*)malloc(DANMAKU_PATCH_MAX_BYTES);
        if (slot->data == NULL) {
            pthread_mutex_unlock(&dm->lock);
            return JNI_FALSE;
        }
    }
    memcpy(slot->data, src, (size_t)bytes);
    slot->used = 1;
    slot->x = x;
    slot->y = y;
    slot->w = w;
    slot->h = h;
    slot->byteCount = bytes;
    slot->slotIndex = slotIndex;
    slot->slotGen = (uint32_t)slotGen;
    dm->uploadTail = (dm->uploadTail + 1) % DANMAKU_UPLOAD_QUEUE_CAP;
    dm->uploadCount++;
    pthread_mutex_unlock(&dm->lock);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeClearDanmakuAtlas(
        JNIEnv* env, jobject thiz, jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || !ctx->localMedia || !ctx->danmaku.lockReady) {
        return;
    }
    DanmakuState* dm = &ctx->danmaku;
    pthread_mutex_lock(&dm->lock);
    dm->clearAtlasPending = 1;
    dm->uploadHead = 0;
    dm->uploadTail = 0;
    dm->uploadCount = 0;
    dm->publishedLayoutValid = 0;
    pthread_mutex_unlock(&dm->lock);
}

JNIEXPORT jboolean JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeGetDanmakuResolvedLayout(
        JNIEnv* env, jobject thiz, jlong handle, jfloatArray outArr) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || !ctx->localMedia || !ctx->danmaku.lockReady || outArr == NULL) {
        return JNI_FALSE;
    }
    if ((*env)->GetArrayLength(env, outArr) < 31) {
        return JNI_FALSE;
    }
    DanmakuState* dm = &ctx->danmaku;
    pthread_mutex_lock(&dm->lock);
    if (!dm->publishedLayoutValid) {
        pthread_mutex_unlock(&dm->lock);
        return JNI_FALSE;
    }
    const OverlayDanmakuZoneLayout lay = dm->publishedLayout;
    float buf[31];
    buf[0]  = (float)lay.effectivePos;
    buf[1]  = (float)lay.rows;
    buf[2]  = (float)lay.trackCount;
    buf[3]  = lay.widthDeg;
    buf[4]  = lay.overhangDeg;
    buf[5]  = lay.minWidthDeg;
    buf[6]  = lay.maxWidthDeg;
    buf[7]  = lay.topElevDeg;
    buf[8]  = lay.botElevDeg;
    buf[9]  = lay.heightDeg;
    buf[10] = lay.gapDeg;
    buf[11] = lay.featherDeg;
    buf[12] = (float)lay.isViewerCylinder;
    buf[13] = (float)lay.clampMask;
    buf[14] = lay.picOverlapTopFrac;
    buf[15] = lay.picOverlapBotFrac;
    buf[16] = (float)lay.texW;
    buf[17] = (float)lay.texH;
    buf[18] = lay.texMarginV;
    buf[19] = (float)lay.surroundManual;
    buf[20] = lay.surroundAzOffsetDeg;
    buf[21] = lay.surroundRadiusM;
    buf[22] = (float)dm->publishedLayoutLiveDrag;
    buf[23] = (float)dm->publishedLayoutReqPos;
    buf[24] = (float)dm->publishedLayoutReqArea;
    buf[25] = (float)dm->publishedLayoutReqRows;
    buf[26] = dm->publishedLayoutReqFontDeg;
    buf[27] = dm->publishedLayoutReqOverhangDeg;
    buf[28] = dm->publishedLayoutReqGapDeg;
    buf[29] = (float)dm->publishedLayoutReqSurroundManual;
    buf[30] = (float)dm->publishedScreenNear;
    pthread_mutex_unlock(&dm->lock);
    (*env)->SetFloatArrayRegion(env, outArr, 0, 31, buf);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetDanmakuSnapshot(
        JNIEnv* env, jobject thiz, jlong handle, jboolean enabled, jboolean paused,
        jlong anchorTimelineMs, jlong anchorMonoNs, jboolean clockReset,
        jfloat areaBotFrac, jfloat globalOpacity,
        jint curveMode, jfloat customCurvePct,
        jboolean floatAuto, jfloat floatPct, jfloat spreadPct,
        jint position, jint area, jfloat overhangDeg, jfloat gapDeg, jint rows,
        jfloat fontDeg, jint backingMode, jboolean shadowOn,
        jboolean debugLiftInsideCap, jint outlineMode,
        jboolean animateDepth,
        jboolean surroundManual, jfloat surroundAzOffsetDeg,
        jfloat surroundElevDeg, jfloat surroundRadiusM,
        jint snapEffectivePos,
        jfloat snapZoneWidthDeg, jfloat snapZoneHeightDeg, jfloat snapTexMarginDeg,
        jfloatArray instancesArr, jint count) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || !ctx->localMedia || !ctx->danmaku.lockReady) {
        return;
    }
    int n = count;
    if (n < 0) n = 0;
    if (n > DANMAKU_MAX_ITEMS) n = DANMAKU_MAX_ITEMS;

    float raw[DANMAKU_MAX_ITEMS * DANMAKU_INSTANCE_FLOATS];
    if (n > 0 && instancesArr != NULL) {
        jsize len = (*env)->GetArrayLength(env, instancesArr);
        if (len < n * DANMAKU_INSTANCE_FLOATS) {
            n = len / DANMAKU_INSTANCE_FLOATS;
        }
        if (n > 0) {
            (*env)->GetFloatArrayRegion(env, instancesArr, 0, n * DANMAKU_INSTANCE_FLOATS, raw);
        }
    }
    else {
        n = 0;
    }

    DanmakuState* dm = &ctx->danmaku;
    pthread_mutex_lock(&dm->lock);
    dm->pendingEnabled = enabled ? 1 : 0;
    dm->pendingPaused = paused ? 1 : 0;
    dm->pendingAnchorTimelineMs = (int64_t)anchorTimelineMs;
    dm->pendingAnchorMonoNs = (int64_t)anchorMonoNs;
    if (clockReset) {
        dm->pendingClockReset = 1;
    }
    dm->pendingAreaBotFrac = areaBotFrac;
    dm->pendingGlobalOpacity = globalOpacity;
    dm->pendingCurveMode = curveMode;
    dm->pendingCustomCurvePct = customCurvePct;
    dm->pendingFloatAuto = floatAuto ? 1 : 0;
    dm->pendingFloatPct = floatPct;
    dm->pendingSpreadPct = spreadPct;
    dm->pendingPosition = position;
    dm->pendingArea = area;
    dm->pendingOverhangDeg = overhangDeg;
    dm->pendingGapDeg = gapDeg;
    dm->pendingRows = rows;
    dm->pendingFontDeg = fontDeg;
    dm->pendingBackingMode = backingMode;
    dm->pendingShadowOn = shadowOn ? 1 : 0;
    dm->pendingDebugLiftInsideCap = debugLiftInsideCap ? 1 : 0;
    dm->pendingOutlineRequested = outlineMode;
    dm->pendingAnimateDepth = animateDepth ? 1 : 0;
    dm->pendingSurroundManual = surroundManual ? 1 : 0;
    dm->pendingSurroundAzOffsetDeg = surroundAzOffsetDeg;
    dm->pendingSurroundElevDeg = surroundElevDeg;
    dm->pendingSurroundRadiusM = surroundRadiusM;
    dm->pendingSnapHasLayoutMeta = (snapZoneWidthDeg > 1.0f && snapZoneHeightDeg > 0.1f) ? 1 : 0;
    dm->pendingSnapEffectivePos = snapEffectivePos;
    dm->pendingSnapZoneWidthDeg = snapZoneWidthDeg;
    dm->pendingSnapZoneHeightDeg = snapZoneHeightDeg;
    dm->pendingSnapTexMarginDeg = snapTexMarginDeg;
    dm->pendingCount = n;
    for (int i = 0; i < n; i++) {
        const float* f = raw + i * DANMAKU_INSTANCE_FLOATS;
        DanmakuNativeItem* dst = &dm->pendingItems[i];
        dst->x0 = f[0];
        dst->y0 = f[1];
        dst->w = f[2];
        dst->h = f[3];
        dst->velXPerSec = f[4];
        dst->u0 = f[5];
        dst->v0 = f[6];
        dst->du = f[7];
        dst->dv = f[8];
        dst->r = f[9];
        dst->g = f[10];
        dst->b = f[11];
        dst->baseAlpha = f[12];
        dst->spawnTimeSec = f[13];
        dst->durationSec = f[14];
        dst->fadeSec = f[15];
        int packedModeLayer = (int)f[16];
        dst->mode = packedModeLayer & 0xFF;
        dst->layerBand = (packedModeLayer >> 8) & 0xFF;
        dst->trackIndex = (packedModeLayer >> 16) & 0xFF;
        dst->fixedPhiDeg = f[17];
        dst->animFromPhi = dst->fixedPhiDeg;
        dst->animToPhi = dst->fixedPhiDeg;
        dst->slotIndex = (int)f[18];
        dst->slotGen = f[19] > 0.0f ? (uint32_t)f[19] : 0u;
    }
    dm->snapshotDirty = 1;
    pthread_mutex_unlock(&dm->lock);
}
