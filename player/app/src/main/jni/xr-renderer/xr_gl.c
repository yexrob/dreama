// GL setup and the passes that turn a decoded frame into the stereo pair
// the compositor shows: depth upsample, offset search, warp, and the GPU
// timer that says what they cost.
#include "xr_renderer.h"
#include "xr_shaders.h"

PFNGENQUERIESEXT pfnGenQueries;
PFNBEGINQUERYEXT pfnBeginQuery;
PFNENDQUERYEXT pfnEndQuery;
PFNGETQUERYOBJECTUIVEXT pfnGetQueryObjectuiv;
PFNGETQUERYOBJECTUI64VEXT pfnGetQueryObjectui64v;
PFNDELETEQUERIESEXT pfnDeleteQueries;

// Same fullscreen strip as the 2d GL path, x y u v
const float VERTEX_DATA[16] = {
    -1.0f, -1.0f, 0.0f, 0.0f,
     1.0f, -1.0f, 1.0f, 0.0f,
    -1.0f,  1.0f, 0.0f, 1.0f,
     1.0f,  1.0f, 1.0f, 1.0f,
};

GLuint compileShader(GLenum type, const char* src) {
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &src, NULL);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetShaderInfoLog(shader, sizeof(log), NULL, log);
        LOGE("shader compile failed: %s", log);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

// Builds the hardcoded depth map for the stereo test path. Depth convention:
// 0 far, 1 near, 0.5 sits exactly on the screen plane (zero disparity)
static int fillSyntheticDepth(XrCtx* ctx) {
    const int w = ctx->depthTexW;
    const int h = ctx->depthTexH;
    // RGBA throughout: depth in alpha, guide colour in rgb. The synthetic
    // patterns have no guide, so it stays neutral and the upsample falls back
    // to a plain blur on them.
    unsigned char* buf = malloc((size_t)w * h * 4);
    if (buf == NULL) {
        LOGE("no memory for the depth texture");
        return 0;
    }

    // In map uv, so every pattern covers the frame the same way at any size
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            float fx = x / (float)(w - 1);
            float fy = y / (float)(h - 1);
            float d;
            switch (ctx->stereoMode) {
                case DEPTH_MODE_RAMP:
                    d = fx;
                    break;
                case DEPTH_MODE_BLOB: {
                    float dx = fx - 0.5f;
                    float dy = fy - 0.5f;
                    float sigma = 0.15f;
                    d = 0.35f + 0.5f * expf(-(dx * dx + dy * dy) / (2.0f * sigma * sigma));
                    break;
                }
                case DEPTH_MODE_SHIFTTEST:
                    // Constant near depth so the whole bar shifts uniformly
                    d = 0.85f;
                    break;
                case DEPTH_MODE_FLAT:
                default:
                    d = 0.5f;
                    break;
            }
            if (d < 0.0f) d = 0.0f;
            if (d > 1.0f) d = 1.0f;
            unsigned char* px = buf + ((size_t)y * w + x) * 4;
            px[0] = px[1] = px[2] = 128;
            px[3] = (unsigned char)(d * 255.0f + 0.5f);
        }
    }

    for (int i = 0; i < DEPTH_TEX_COUNT; i++) {
        glBindTexture(GL_TEXTURE_2D, ctx->depthTextures[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    free(buf);
    return 1;
}

int linkProgram(GLuint* out, const char* fragmentSrc, const char* what) {
    GLuint vs = compileShader(GL_VERTEX_SHADER, VERTEX_SRC);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, fragmentSrc);
    if (vs == 0 || fs == 0) {
        return 0;
    }
    GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "a_position");
    glBindAttribLocation(program, 1, "a_texcoord");
    glLinkProgram(program);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[512];
        glGetProgramInfoLog(program, sizeof(log), NULL, log);
        LOGE("%s program link failed: %s", what, log);
        return 0;
    }
    *out = program;
    return 1;
}

// Compiles a GL_TEXTURE_2D mirror of an OES fragment shader by stripping the
// external-image extension directive and swapping samplerExternalOES -> sampler2D.
// Called once during lazy aligned-ring init (never per frame).
int linkProgram2D(GLuint* out, const char* oesFragmentSrc, const char* what) {
    if (oesFragmentSrc == NULL) {
        return 0;
    }
    size_t len = strlen(oesFragmentSrc);
    char* buf = malloc(len + 1);
    if (buf == NULL) {
        return 0;
    }
    static const char EXT_LINE[] = "#extension GL_OES_EGL_image_external_essl3 : require\n";
    static const char OES_TOK[] = "samplerExternalOES";
    static const char SAMPLER2D[] = "sampler2D";
    const size_t extLen = sizeof(EXT_LINE) - 1;
    const size_t oesLen = sizeof(OES_TOK) - 1;
    const size_t s2dLen = sizeof(SAMPLER2D) - 1;
    const char* p = oesFragmentSrc;
    char* q = buf;
    while (*p != '\0') {
        if (strncmp(p, EXT_LINE, extLen) == 0) {
            p += extLen;
        }
        else if (strncmp(p, OES_TOK, oesLen) == 0) {
            memcpy(q, SAMPLER2D, s2dLen);
            q += s2dLen;
            p += oesLen;
        }
        else {
            *q++ = *p++;
        }
    }
    *q = '\0';
    int ok = linkProgram(out, buf, what);
    free(buf);
    return ok;
}

// The picture grade into a program that carries GRADE_GLSL. With it off only
// the switch goes in, and the shader never reads the rest.
void setGradeUniforms(XrCtx* ctx, GLint onUniform, GLint gradeUniform, int on) {
    glUniform1f(onUniform, on ? 1.0f : 0.0f);
    if (on) {
        glUniform4f(gradeUniform, ctx->grade.offset, ctx->grade.contrast, ctx->grade.exponent,
                    ctx->grade.saturation);
    }
}

// Quarter resolution is enough: at 1920x1080 the measured edge width was the
// same 5 px, so the extra four times the pixels bought nothing.
static int initUpsample(XrCtx* ctx) {
    ctx->upsampleWidth = ctx->videoWidth / 4;
    ctx->upsampleHeight = ctx->videoHeight / 4;
    if (ctx->upsampleWidth < 1) ctx->upsampleWidth = 1;
    if (ctx->upsampleHeight < 1) ctx->upsampleHeight = 1;

    if (!linkProgram(&ctx->upsampleProgram, UPSAMPLE_FRAGMENT_SRC, "upsample")) {
        return 0;
    }
    ctx->upsampleTexMatrixUniform = glGetUniformLocation(ctx->upsampleProgram, "u_texmatrix");
    ctx->upsampleSigmaUniform = glGetUniformLocation(ctx->upsampleProgram, "u_sigmaR");
    ctx->upsampleSharpUniform = glGetUniformLocation(ctx->upsampleProgram, "u_sharp");
    ctx->upsampleCropUniform = glGetUniformLocation(ctx->upsampleProgram, "u_crop");
    ctx->upsampleConvUniform = glGetUniformLocation(ctx->upsampleProgram, "u_convergence");
    ctx->upsampleSrcTexelUniform = glGetUniformLocation(ctx->upsampleProgram, "u_srcTexel");
    ctx->upsampleBoxOffsetUniform = glGetUniformLocation(ctx->upsampleProgram, "u_jbuBoxOffset");
    ctx->upsampleJbuBoxUniform = glGetUniformLocation(ctx->upsampleProgram, "u_jbuBox");
    glUseProgram(ctx->upsampleProgram);
    glUniform1i(glGetUniformLocation(ctx->upsampleProgram, "u_texture"), 0);
    glUniform1i(glGetUniformLocation(ctx->upsampleProgram, "u_depth"), 1);
    // The map's size is the session's, so it is set once here
    glUniform2f(glGetUniformLocation(ctx->upsampleProgram, "u_depthSize"),
                (float)ctx->depthTexW, (float)ctx->depthTexH);
    glUniform4f(ctx->upsampleCropUniform, 0.0f, 0.0f, 1.0f, 1.0f);
    glUniform1f(ctx->upsampleConvUniform, ctx->convergence);
    {
        float tx = 0.0f, ty = 0.0f, ox = 0.0f, oy = 0.0f;
        depthUpsampleSrcTexel(
                0, ctx->alignRingW, ctx->alignRingH,
                atomic_load_explicit(&ctx->sourceVideoWidth, memory_order_relaxed),
                atomic_load_explicit(&ctx->sourceVideoHeight, memory_order_relaxed),
                ctx->videoWidth, ctx->videoHeight, &tx, &ty);
        depthUpsampleBoxOffset(ctx->upsampleWidth, ctx->upsampleHeight, &ox, &oy);
        glUniform2f(ctx->upsampleSrcTexelUniform, tx, ty);
        glUniform2f(ctx->upsampleBoxOffsetUniform, ox, oy);
        glUniform1f(ctx->upsampleJbuBoxUniform, ctx->depthJbuBox ? 1.0f : 0.0f);
    }

    glGenTextures(1, &ctx->upsampleTexture);
    glBindTexture(GL_TEXTURE_2D, ctx->upsampleTexture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, ctx->upsampleWidth, ctx->upsampleHeight, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenFramebuffers(1, &ctx->upsampleFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, ctx->upsampleFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           ctx->upsampleTexture, 0);
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        LOGE("upsample framebuffer incomplete: 0x%x", status);
        return 0;
    }

    if (!linkProgram(&ctx->offsetProgram, OFFSET_FRAGMENT_SRC, "offset")) {
        return 0;
    }
    ctx->offsetDispUniform = glGetUniformLocation(ctx->offsetProgram, "u_dispTexels");
    ctx->offsetConvUniform = glGetUniformLocation(ctx->offsetProgram, "u_convergence");
    ctx->offsetCropUniform = glGetUniformLocation(ctx->offsetProgram, "u_crop");
    glUseProgram(ctx->offsetProgram);
    glUniform1i(glGetUniformLocation(ctx->offsetProgram, "u_depth"), 1);
    glUniform4f(ctx->offsetCropUniform, 0.0f, 0.0f, 1.0f, 1.0f);

    glGenTextures(1, &ctx->offsetTexture);
    glBindTexture(GL_TEXTURE_2D, ctx->offsetTexture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, ctx->upsampleWidth, ctx->upsampleHeight, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenFramebuffers(1, &ctx->offsetFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, ctx->offsetFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           ctx->offsetTexture, 0);
    status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        LOGE("offset framebuffer incomplete: 0x%x", status);
        return 0;
    }

    LOGI("depth upsample and offset search ready at %dx%d",
         ctx->upsampleWidth, ctx->upsampleHeight);
    return 1;
}

int initGl(XrCtx* ctx) {
    GLuint vs = compileShader(GL_VERTEX_SHADER, VERTEX_SRC);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, FRAGMENT_SRC);
    if (vs == 0 || fs == 0) {
        return 0;
    }

    ctx->program = glCreateProgram();
    glAttachShader(ctx->program, vs);
    glAttachShader(ctx->program, fs);
    glBindAttribLocation(ctx->program, 0, "a_position");
    glBindAttribLocation(ctx->program, 1, "a_texcoord");
    glLinkProgram(ctx->program);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = 0;
    glGetProgramiv(ctx->program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[512];
        glGetProgramInfoLog(ctx->program, sizeof(log), NULL, log);
        LOGE("program link failed: %s", log);
        return 0;
    }
    ctx->texMatrixUniform = glGetUniformLocation(ctx->program, "u_texmatrix");
    ctx->disparityUniform = glGetUniformLocation(ctx->program, "u_disparity");
    ctx->tintUniform = glGetUniformLocation(ctx->program, "u_tint");
    ctx->barTestUniform = glGetUniformLocation(ctx->program, "u_barTest");
    ctx->occlusionUniform = glGetUniformLocation(ctx->program, "u_occlusion");
    ctx->eyeIndexUniform = glGetUniformLocation(ctx->program, "u_eyeIndex");
    ctx->convergenceUniform = glGetUniformLocation(ctx->program, "u_convergence");
    ctx->dispTexelsUniform = glGetUniformLocation(ctx->program, "u_dispTexels");
    ctx->lowResWidthUniform = glGetUniformLocation(ctx->program, "u_lowResWidth");
    ctx->frameWidthUniform = glGetUniformLocation(ctx->program, "u_frameWidth");
    ctx->srcInsetUniform = glGetUniformLocation(ctx->program, "u_srcInset");
    ctx->edgeFadeUniform = glGetUniformLocation(ctx->program, "u_edgeFade");
    ctx->depthCubicUniform = glGetUniformLocation(ctx->program, "u_depthCubic");
    ctx->warpCubicUniform = glGetUniformLocation(ctx->program, "u_warpCubic");
    ctx->gradeOnUniform = glGetUniformLocation(ctx->program, "u_gradeOn");
    ctx->gradeUniform = glGetUniformLocation(ctx->program, "u_grade");
    ctx->sourceFormatUniform = glGetUniformLocation(ctx->program, "u_sourceFormat");
    ctx->cropUniform = glGetUniformLocation(ctx->program, "u_crop");
    ctx->depthCroppedUniform = glGetUniformLocation(ctx->program, "u_depthCropped");

    // Sampler units are fixed: color on 0, depth on 1
    glUseProgram(ctx->program);
    glUniform1i(glGetUniformLocation(ctx->program, "u_texture"), 0);
    glUniform1i(glGetUniformLocation(ctx->program, "u_depth"), 1);
    glUniform1i(glGetUniformLocation(ctx->program, "u_offsets"), 2);
    glUniform1f(glGetUniformLocation(ctx->program, "u_showDepth"),
                ctx->depthDebug ? 1.0f : 0.0f);
    glUniform4f(ctx->cropUniform, 0.0f, 0.0f, 1.0f, 1.0f);
    glUniform1f(ctx->depthCroppedUniform, 0.0f);

    glGenTextures(DEPTH_TEX_COUNT, ctx->depthTextures);
    if (!fillSyntheticDepth(ctx)) {
        return 0;
    }

    glGenTextures(1, &ctx->oesTexture);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, ctx->oesTexture);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenFramebuffers(1, &ctx->fbo);

    const char* glExts = (const char*)glGetString(GL_EXTENSIONS);
    ctx->srgbWriteControl = glExts != NULL && strstr(glExts, "GL_EXT_sRGB_write_control") != NULL;

    // What a room's compressed atlas needs, and what it can use. Both are
    // asked here once so a room picked mid session knows at once.
    ctx->astcSupported = glExts != NULL
            && strstr(glExts, "GL_KHR_texture_compression_astc_ldr") != NULL;
    ctx->roomAnisotropy = 1.0f;
    GLfloat anisoMost = 1.0f;
    if (glExts != NULL && strstr(glExts, "GL_EXT_texture_filter_anisotropic") != NULL) {
        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &anisoMost);
        if (anisoMost > 1.0f) {
            ctx->roomAnisotropy = anisoMost < ROOM_ANISOTROPY_MAX ? anisoMost
                                                                  : ROOM_ANISOTROPY_MAX;
        }
    }
    GLint maxTexSize = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTexSize);
    ctx->glMaxTextureSize = maxTexSize > 0 ? (int)maxTexSize : 4096;
    LOGEV("room atlas support: ASTC LDR %s, anisotropy %.0f of %.0f, maxTex %d",
          ctx->astcSupported ? "yes" : "no", ctx->roomAnisotropy, anisoMost,
          ctx->glMaxTextureSize);

    if (glExts != NULL && strstr(glExts, "GL_EXT_disjoint_timer_query") != NULL) {
        pfnGenQueries = (PFNGENQUERIESEXT)eglGetProcAddress("glGenQueriesEXT");
        pfnBeginQuery = (PFNBEGINQUERYEXT)eglGetProcAddress("glBeginQueryEXT");
        pfnEndQuery = (PFNENDQUERYEXT)eglGetProcAddress("glEndQueryEXT");
        pfnGetQueryObjectuiv = (PFNGETQUERYOBJECTUIVEXT)eglGetProcAddress("glGetQueryObjectuivEXT");
        pfnGetQueryObjectui64v =
                (PFNGETQUERYOBJECTUI64VEXT)eglGetProcAddress("glGetQueryObjectui64vEXT");
        pfnDeleteQueries = (PFNDELETEQUERIESEXT)eglGetProcAddress("glDeleteQueriesEXT");
        if (pfnGenQueries != NULL && pfnBeginQuery != NULL && pfnEndQuery != NULL &&
                pfnGetQueryObjectuiv != NULL && pfnGetQueryObjectui64v != NULL &&
                pfnDeleteQueries != NULL) {
            pfnGenQueries(2, ctx->timerQueries);
            pfnGenQueries(2, ctx->roomTimerQueries);
            for (int s = 0; s < GPU_STAGE_RING_COUNT; s++) {
                pfnGenQueries(GPU_TIMER_RING_SLOTS, ctx->gpuStageRings[s].queries);
            }
            ctx->timerSupported = 1;
        }
    }
    if (!ctx->timerSupported) {
        LOGW("GL_EXT_disjoint_timer_query missing, GPU times unavailable");
    }

    // The video frames are already gamma encoded. With an sRGB swapchain the
    // GPU would encode again on write, so turn that off. Without the
    // extension colors will look washed out and we would need a shader fix.
    if (ctx->swapchainFormat == GL_SRGB8_ALPHA8 && !ctx->srgbWriteControl) {
        LOGW("GL_EXT_sRGB_write_control not available, expect wrong gamma");
    }

    if (!initAmbilight(ctx)) {
        return 0;
    }

    if (sessionHasPalette(ctx)) {
        // Pre-warm depth GL shaders, FBOs, PBOs, and shared EGL contexts during
        // startup while the splash hides initialization (~4 MB, ZERO model file
        // I/O or inference threads). Eliminates the render-thread GL hitch when
        // 3D is first enabled mid-playback in both local playback and Dreama Host.
        // Failure degrades gracefully to 2D.
        if (!ensureDepthModelGl(ctx)) {
            LOGW("depth3d: depth GL pre-warm failed during startup; AI 3D unavailable");
            ctx->depthModelGlFailed = 1;
            atomic_store_explicit(&ctx->depthGaveUp, 1, memory_order_relaxed);
        }
        // Danmaku GPU resources (~56-72 MB: 2048x2048 RGBA8 atlas + 2 eye swapchains) are NOT
        // pre-warmed here so videos with danmaku OFF or no danmaku source allocate 0 VRAM.
        // Instead, danmakuRenderEyes() runs a 4-stage staggered lazy init (1 stage/frame)
        // ONLY once an active danmaku source is enabled (dm->enabled == 1).
    }
    else if (ctx->stereoMode == DEPTH_MODE_MODEL && ctx->stereoLive) {
        if (!ensureDepthModelGl(ctx)) {
            return 0;
        }
    }

    return 1;
}

// Initializes GL/EGL depth-model staging and upsample passes once on the render
// thread. Pre-warmed behind the startup splash for local media so enabling 3D
// mid-playback incurs zero shader-compile or context-creation hitch.
int ensureDepthModelGl(XrCtx* ctx) {
    if (ctx->depthModelGlReady) {
        return 1;
    }
    if (ctx->depthModelGlFailed
            || atomic_load_explicit(&ctx->depthGaveUp, memory_order_relaxed)) {
        return 0;
    }
    if (!initDepthModel(ctx) || !initUpsample(ctx)) {
        ctx->depthModelGlFailed = 1;
        return 0;
    }
    ctx->depthModelGlReady = 1;
    return 1;
}

// Runs every video frame rather than only when new depth lands, which also
// re-snaps a depth map that is a few frames old onto the colour edges of the
// frame it is actually warping.
static void runUpsample(XrCtx* ctx, const float* texMatrix, DepthCropRect crop, float frameConv) {
    glBindFramebuffer(GL_FRAMEBUFFER, ctx->upsampleFbo);
    glViewport(0, 0, ctx->upsampleWidth, ctx->upsampleHeight);
    if (ctx->srgbWriteControl) {
        glDisable(GL_FRAMEBUFFER_SRGB_EXT);
    }

    glUseProgram(ctx->upsampleProgram);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, ctx->oesTexture);
    glActiveTexture(GL_TEXTURE1);
    waitForDepthSlot(ctx);
    glBindTexture(GL_TEXTURE_2D, ctx->depthTextures[ctx->depthReadIndex]);
    glUniformMatrix4fv(ctx->upsampleTexMatrixUniform, 1, GL_FALSE, texMatrix);
    glUniform1f(ctx->upsampleSigmaUniform, ctx->upsampleSigmaR);
    glUniform1f(ctx->upsampleSharpUniform, ctx->depthSharp);
    glUniform4f(ctx->upsampleCropUniform, crop.x0, crop.y0, crop.w, crop.h);
    glUniform1f(ctx->upsampleConvUniform, frameConv);
    {
        float tx = 0.0f, ty = 0.0f, ox = 0.0f, oy = 0.0f;
        depthUpsampleSrcTexel(
                0, ctx->alignRingW, ctx->alignRingH,
                atomic_load_explicit(&ctx->sourceVideoWidth, memory_order_relaxed),
                atomic_load_explicit(&ctx->sourceVideoHeight, memory_order_relaxed),
                ctx->videoWidth, ctx->videoHeight, &tx, &ty);
        depthUpsampleBoxOffset(ctx->upsampleWidth, ctx->upsampleHeight, &ox, &oy);
        glUniform2f(ctx->upsampleSrcTexelUniform, tx, ty);
        glUniform2f(ctx->upsampleBoxOffsetUniform, ox, oy);
        glUniform1f(ctx->upsampleJbuBoxUniform, ctx->depthJbuBox ? 1.0f : 0.0f);
    }

    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, VERTEX_DATA);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, VERTEX_DATA + 2);
    glEnableVertexAttribArray(1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

// Both eyes in one pass, since they search the same depth reads
static void runOffsetSearch(XrCtx* ctx, float separation, DepthCropRect crop, float frameConv) {
    glBindFramebuffer(GL_FRAMEBUFFER, ctx->offsetFbo);
    glViewport(0, 0, ctx->upsampleWidth, ctx->upsampleHeight);
    if (ctx->srgbWriteControl) {
        glDisable(GL_FRAMEBUFFER_SRGB_EXT);
    }

    glUseProgram(ctx->offsetProgram);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, ctx->upsampleTexture);
    glUniform1f(ctx->offsetDispUniform, separation * ctx->upsampleWidth);
    glUniform1f(ctx->offsetConvUniform, frameConv);
    glUniform4f(ctx->offsetCropUniform, crop.x0, crop.y0, crop.w, crop.h);

    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, VERTEX_DATA);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, VERTEX_DATA + 2);
    glEnableVertexAttribArray(1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

static void runUpsample2D(XrCtx* ctx, GLuint colorTex, GLuint depthTex, DepthCropRect crop,
                          float frameConv) {
    static const float IDENTITY[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1,
    };
    glBindFramebuffer(GL_FRAMEBUFFER, ctx->upsampleFbo);
    glViewport(0, 0, ctx->upsampleWidth, ctx->upsampleHeight);
    if (ctx->srgbWriteControl) {
        glDisable(GL_FRAMEBUFFER_SRGB_EXT);
    }
    glUseProgram(ctx->upsampleProgram2d);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, colorTex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, depthTex);
    glUniformMatrix4fv(ctx->upsample2dTexMatrixUniform, 1, GL_FALSE, IDENTITY);
    glUniform1f(ctx->upsample2dSigmaUniform, ctx->upsampleSigmaR);
    glUniform1f(ctx->upsample2dSharpUniform, ctx->depthSharp);
    glUniform4f(ctx->upsample2dCropUniform, crop.x0, crop.y0, crop.w, crop.h);
    glUniform1f(ctx->upsample2dConvUniform, frameConv);
    {
        float tx = 0.0f, ty = 0.0f, ox = 0.0f, oy = 0.0f;
        depthUpsampleSrcTexel(
                1, ctx->alignRingW, ctx->alignRingH,
                atomic_load_explicit(&ctx->sourceVideoWidth, memory_order_relaxed),
                atomic_load_explicit(&ctx->sourceVideoHeight, memory_order_relaxed),
                ctx->videoWidth, ctx->videoHeight, &tx, &ty);
        depthUpsampleBoxOffset(ctx->upsampleWidth, ctx->upsampleHeight, &ox, &oy);
        glUniform2f(ctx->upsample2dSrcTexelUniform, tx, ty);
        glUniform2f(ctx->upsample2dBoxOffsetUniform, ox, oy);
        glUniform1f(ctx->upsample2dJbuBoxUniform, ctx->depthJbuBox ? 1.0f : 0.0f);
    }

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, VERTEX_DATA);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, VERTEX_DATA + 2);
    glEnableVertexAttribArray(1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

static void runDepthBlend(XrCtx* ctx, GLuint depthTexA, GLuint depthTexB, float mixFactor) {
    int gpuSlot = gpuTimerStageBegin(ctx, GPU_STAGE_DEPTH);
    glBindFramebuffer(GL_FRAMEBUFFER, ctx->alignBlendFbo);
    glViewport(0, 0, ctx->depthTexW, ctx->depthTexH);
    if (ctx->srgbWriteControl) {
        glDisable(GL_FRAMEBUFFER_SRGB_EXT);
    }
    glDisable(GL_BLEND);
    glUseProgram(ctx->depthBlendProgram);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, depthTexA);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, depthTexB);
    glUniform1f(ctx->depthBlendMixUniform, mixFactor);

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, VERTEX_DATA);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, VERTEX_DATA + 2);
    glEnableVertexAttribArray(1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    gpuTimerStageEnd(ctx, GPU_STAGE_DEPTH, gpuSlot);
}

// Returns 1 if idle or finished reading back; returns 0 if the GPU fence has
// not signaled yet (caller retries next frame without stalling the render thread).
static int finishDepthBarDetect(XrCtx* ctx, int64_t now) {
    if (!ctx->depthBarPending || ctx->depthBarPbo == 0) {
        return 1;
    }
    if (ctx->depthBarFence != NULL) {
        GLenum st = glClientWaitSync(ctx->depthBarFence, 0, 0);
        if (st == GL_TIMEOUT_EXPIRED) {
            return 0;
        }
        glDeleteSync(ctx->depthBarFence);
        ctx->depthBarFence = NULL;
    }
    ctx->depthBarPending = 0;
    const int w = ctx->depthTexW;
    const int h = ctx->depthTexH;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, ctx->depthBarPbo);
    const unsigned char* px = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0,
                                               (GLsizeiptr)w * h * 4, GL_MAP_READ_BIT);
    if (px != NULL) {
        DepthBarSample sample;
        depthBarMeasureFine(px, w, h, ctx->depthCrop.applied, &sample);
        glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        if (depthCropStepFine(&ctx->depthCrop, &sample, now)) {
            LOGEV("depth crop bars l=%d r=%d b=%d t=%d (%dx%d) target=(%.3f,%.3f,%.3f,%.3f)",
                  ctx->depthCrop.applied[DEPTH_CROP_EDGE_LEFT],
                  ctx->depthCrop.applied[DEPTH_CROP_EDGE_RIGHT],
                  ctx->depthCrop.applied[DEPTH_CROP_EDGE_BOTTOM],
                  ctx->depthCrop.applied[DEPTH_CROP_EDGE_TOP],
                  w, h,
                  ctx->depthCrop.targetRect.x0, ctx->depthCrop.targetRect.y0,
                  ctx->depthCrop.targetRect.w, ctx->depthCrop.targetRect.h);
        }
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    return 1;
}

static void runDepthBarDetect(XrCtx* ctx, const float* texMatrix) {
    const int w = ctx->depthTexW;
    const int h = ctx->depthTexH;
    int gpuSlot = gpuTimerStageBegin(ctx, GPU_STAGE_DEPTH);
    glBindFramebuffer(GL_FRAMEBUFFER, ctx->depthBarFbo);
    glViewport(0, 0, w, h);
    if (ctx->srgbWriteControl) {
        glDisable(GL_FRAMEBUFFER_SRGB_EXT);
    }
    glDisable(GL_BLEND);
    glUseProgram(ctx->downscaleProgram);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, ctx->oesTexture);
    glUniformMatrix4fv(ctx->downscaleTexMatrixUniform, 1, GL_FALSE, texMatrix);
    glUniform4f(ctx->downscaleCropUniform, 0.0f, 0.0f, 1.0f, 1.0f);

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, VERTEX_DATA);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, VERTEX_DATA + 2);
    glEnableVertexAttribArray(1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glBindBuffer(GL_PIXEL_PACK_BUFFER, ctx->depthBarPbo);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, 0);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (ctx->depthBarFence != NULL) {
        glDeleteSync(ctx->depthBarFence);
    }
    ctx->depthBarFence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    gpuTimerStageEnd(ctx, GPU_STAGE_DEPTH, gpuSlot);
    glFlush();
    ctx->depthBarPending = 1;
}

// Fine-resolution conservative black-bar detector strictly for depth cropping.
// Runs ZERO GL/PBO work whenever depthCropActive is 0 (3D off, PC stream, etc.).
void stepDepthBarDetect(XrCtx* ctx, const float* texMatrix, int depthCropActive) {
    uint32_t newVidSeq = atomic_load_explicit(&ctx->depthNewVideoSeq, memory_order_acquire);
    if (newVidSeq != ctx->depthCropNewVideoSeen) {
        ctx->depthCropNewVideoSeen = newVidSeq;
        depthCropReset(&ctx->depthCrop);
        if (ctx->depthBarFence != NULL) {
            glDeleteSync(ctx->depthBarFence);
            ctx->depthBarFence = NULL;
        }
        ctx->depthBarPending = 0;
        ctx->lastDepthBarDetectNs = 0;
    }
    int64_t now = nowNs();
    depthCropTickFade(&ctx->depthCrop, now);
    if (!depthCropActive || ctx->depthBarFbo == 0 || ctx->depthBarPbo == 0) {
        return;
    }
    if (!finishDepthBarDetect(ctx, now)) {
        return;
    }
    if (ctx->lastDepthBarDetectNs == 0
            || (now - ctx->lastDepthBarDetectNs >= DEPTH_BAR_DETECT_PERIOD_NS)) {
        ctx->lastDepthBarDetectNs = now;
        runDepthBarDetect(ctx, texMatrix);
    }
}

// Computes and publishes the single per-frame effective convergence value on
// the render thread so upsample (bar fill), offset search, warp, show-depth,
// and overlay foreground depth (via activeConvergenceBits) stay consistent.
static float stepFrameConvergence(XrCtx* ctx, int haveDepth, int nativeStereoSrc,
                                  float slotConvBase, uint64_t slotConvSnapSeq,
                                  uint64_t slotMapSeq, int* outAutoActive) {
    int64_t now = nowNs();
    int autoKnob = atomic_load_explicit(&ctx->depthAutoConvEnabled, memory_order_relaxed) != 0;
    float convOverride = ctx->convergenceOverride;
    int autoActive = autoKnob && convOverride < 0.0f
            && haveDepth && !nativeStereoSrc
            && ctx->stereoMode == DEPTH_MODE_MODEL
            && slotMapSeq > 0;
    if (outAutoActive != NULL) {
        *outAutoActive = autoActive;
    }

    float frameConv;
    if (!autoActive) {
        frameConv = (convOverride >= 0.0f) ? convOverride : ctx->convergence;
        depthAutoConvReset(&ctx->autoConv);
        ctx->autoConvLastNs = now;
    }
    else {
        uint32_t newVidSeq = atomic_load_explicit(&ctx->depthNewVideoSeq, memory_order_acquire);
        if (newVidSeq != ctx->autoConvNewVideoSeen) {
            ctx->autoConvNewVideoSeen = newVidSeq;
            depthAutoConvReset(&ctx->autoConv);
        }
        int snap = depthAutoConvShouldSnap(&ctx->autoConv, slotConvSnapSeq,
                                           &ctx->autoConvLastSnapSeq);
        float target = depthAutoConvApplyBias(slotConvBase, ctx->convergence);
        float dtSec = ctx->autoConvLastNs > 0 ? (float)(now - ctx->autoConvLastNs) / 1e9f : 0.0f;
        ctx->autoConvLastNs = now;
        frameConv = depthAutoConvStep(&ctx->autoConv, target, dtSec, snap);
        if (atomic_load_explicit(&ctx->depthPlaybackPaused, memory_order_relaxed) != 0
                && (fabsf(frameConv - target) > 0.002f || fabsf(ctx->autoConv.vel) > 0.005f)) {
            ctx->warpRedraw = 1;
        }

        float cMin = 0.0f, cMean = 0.0f, cMax = 0.0f;
        int cSnaps = 0, cSamples = 0;
        if (depthAutoConvRecordTelemetry(&ctx->autoConv, frameConv, snap, now,
                                         &cMin, &cMean, &cMax, &cSnaps, &cSamples)) {
            LOGI("Auto convergence (5s, %d frames, %d snaps): min %.3f mean %.3f max %.3f",
                 cSamples, cSnaps, cMin, cMean, cMax);
        }
    }

    ctx->activeConvergence = frameConv;
    storeAtomicFloat(&ctx->activeConvergenceBits, frameConv, memory_order_release);
    atomic_store_explicit(&ctx->activeConvergencePublished, 1, memory_order_release);
    return frameConv;
}

// Shared implementation for both live OES frames (use2D == 0) and delayed
// ring frames (use2D == 1), so upsample, offset search, warp, bar/eye tests,
// GPU timer queries, ambilight/room lighting, and debug capture stay identical.
static void renderVideoFrameCommon(XrCtx* ctx, int use2D, GLuint colorTex2D,
                                   const float* texMatrix, GLuint depthTex, int haveDepth,
                                   DepthCropRect slotCrop, float slotConvBase,
                                   uint64_t slotConvSnapSeq, uint64_t slotMapSeq,
                                   int nativeStereoSrc, float separation) {
    int depthGaveUp = atomic_load_explicit(&ctx->depthGaveUp, memory_order_relaxed);
    // Round the viewer the picture goes up as it is, mono, for the
    // compositor's sphere to read its eyes out of
    int warping = !immersiveActive(ctx) && ctx->swapchainStereo && (nativeStereoSrc
            ? 1
            : (ctx->stereoMode != DEPTH_MODE_OFF && ctx->stereoLive
               && !ctx->stereoWaiting && haveDepth));
    int upsampling = !nativeStereoSrc && warping
            && ctx->stereoMode == DEPTH_MODE_MODEL && ctx->depthModelGlReady
            && ctx->upsampleEnabled;
    int occluding = upsampling && ctx->occlusionEnabled && separation > 0.0f;
    int autoConvActive = 0;
    float frameConv = stepFrameConvergence(ctx, haveDepth, nativeStereoSrc,
                                           slotConvBase, slotConvSnapSeq, slotMapSeq,
                                           &autoConvActive);

    // Capture frames do readbacks and file writes inside what would be the
    // query window, which both ruins the number and, on this driver, leaves a
    // query that never becomes available. Skip timing them.
    int timing = ctx->timerSupported && !ctx->captureRequested;

    // Before the query opens, since creating the room's swapchain and buffers
    // inside the window wedges every sample after it. Only the CPU and buffer
    // work: the room's own draw is at the end of this function.
    int roomOn = roomEffective(ctx) > 0 && !immersiveActive(ctx);
    if (roomOn) {
        prepareRoom(ctx);
    }

    int warpTimingOpened = 0;
    if (timing && !ctx->gpuTimerActive && !ctx->timerPending[ctx->timerSlot]) {
        pfnBeginQuery(GL_TIME_ELAPSED_EXT, ctx->timerQueries[ctx->timerSlot]);
        ctx->gpuTimerActive = 1;
        ctx->timerFrameSeq[ctx->timerSlot] = ctx->renderFrameSeq;
        warpTimingOpened = 1;
    }

    if (upsampling) {
        if (use2D) {
            runUpsample2D(ctx, colorTex2D, depthTex, slotCrop, frameConv);
        }
        else {
            runUpsample(ctx, texMatrix, slotCrop, frameConv);
        }
    }
    if (occluding) {
        runOffsetSearch(ctx, separation, slotCrop, frameConv);
    }

    // Inside the query window with the rest of them, so what the glow costs
    // shows up in the same GPU number
    int glowOn;
    float glowLevel;
    ambiEffective(ctx, &glowOn, &glowLevel);
    // The room is lit from the same colours the glow is made of, so the sample
    // is taken for either of them. It happens here rather than with the room's
    // draw, which now follows the video, so the room is lit from this frame's
    // colour rather than the last one's.
    int sampled = glowOn || roomOn;
    if (!sampled) {
        // Kept from whatever picture was up when it last ran, so the next
        // sample lands whole rather than easing in from that one
        ctx->ambiSeeded = 0;
    }
    if (sampled) {
        if (use2D) {
            runFrameColorSample2D(ctx, colorTex2D);
        }
        else {
            runFrameColorSample(ctx, texMatrix);
        }
    }
    if (glowOn) {
        runGlowRender(ctx);
    }
    else {
        ctx->glowDrawnOn = 0;
    }

    uint32_t imageIndex = 0;
    XrSwapchainImageAcquireInfo acquireInfo = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
    XrResult acqRes = xrAcquireSwapchainImage(ctx->swapchain, &acquireInfo, &imageIndex);
    if (XR_FAILED(acqRes)) {
        // Rate-limit acquire error logs (first failure, then at most once per 2 s) so a
        // persistent failure while warpRedraw retries does not flood logcat every frame.
        int64_t tNow = nowNs();
        if (ctx->acquireFailStreak == 0
                || tNow - ctx->lastAcquireFailLogNs >= 2000000000LL) {
            LOGE("acquire image failed: %d (consecutive=%d)",
                 (int)acqRes, ctx->acquireFailStreak + 1);
            ctx->lastAcquireFailLogNs = tNow;
        }
        ctx->acquireFailStreak++;
        // S3: warpRedraw was cleared at the top of renderVideoFrame; re-arm it so a paused
        // video (especially right after a stereo swapchain upgrade with swapchainHasFrame == 0)
        // retries rendering on the next frame instead of remaining black.
        ctx->warpRedraw = 1;
        // The query opened above must not be left standing on this early out,
        // or the next frame's begin would nest inside it
        if (warpTimingOpened) {
            pfnEndQuery(GL_TIME_ELAPSED_EXT);
            ctx->gpuTimerActive = 0;
            ctx->timerPending[ctx->timerSlot] = 1;
            ctx->timerJbuBox[ctx->timerSlot] = -1;
            ctx->timerDepthCubic[ctx->timerSlot] = -1;
            ctx->timerPendingFrames[ctx->timerSlot] = 0;
            ctx->timerSlot = 1 - ctx->timerSlot;
        }
        return;
    }
    ctx->acquireFailStreak = 0;
    XrSwapchainImageWaitInfo waitInfo = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
    waitInfo.timeout = XR_INFINITE_DURATION;
    xrWaitSwapchainImage(ctx->swapchain, &waitInfo);

    glBindFramebuffer(GL_FRAMEBUFFER, ctx->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           ctx->swapchainImages[imageIndex].image, 0);

    if (ctx->srgbWriteControl) {
        glDisable(GL_FRAMEBUFFER_SRGB_EXT);
    }

    GLuint prog = use2D ? ctx->program2d : ctx->program;
    GLint uTexMatrix = use2D ? ctx->texMatrix2dUniform : ctx->texMatrixUniform;
    GLint uDisparity = use2D ? ctx->disparity2dUniform : ctx->disparityUniform;
    GLint uTint = use2D ? ctx->tint2dUniform : ctx->tintUniform;
    GLint uBarTest = use2D ? ctx->barTest2dUniform : ctx->barTestUniform;
    GLint uOcclusion = use2D ? ctx->occlusion2dUniform : ctx->occlusionUniform;
    GLint uEyeIndex = use2D ? ctx->eyeIndex2dUniform : ctx->eyeIndexUniform;
    GLint uConvergence = use2D ? ctx->convergence2dUniform : ctx->convergenceUniform;
    GLint uDispTexels = use2D ? ctx->dispTexels2dUniform : ctx->dispTexelsUniform;
    GLint uLowResWidth = use2D ? ctx->lowResWidth2dUniform : ctx->lowResWidthUniform;
    GLint uFrameWidth = use2D ? ctx->frameWidth2dUniform : ctx->frameWidthUniform;
    GLint uSrcInset = use2D ? ctx->srcInset2dUniform : ctx->srcInsetUniform;
    GLint uEdgeFade = use2D ? ctx->edgeFade2dUniform : ctx->edgeFadeUniform;
    GLint uDepthCubic = use2D ? ctx->depthCubic2dUniform : ctx->depthCubicUniform;
    GLint uWarpCubic = use2D ? ctx->warpCubic2dUniform : ctx->warpCubicUniform;
    GLint uGradeOn = use2D ? ctx->gradeOn2dUniform : ctx->gradeOnUniform;
    GLint uGrade = use2D ? ctx->grade2dUniform : ctx->gradeUniform;
    GLint uSourceFormat = use2D ? ctx->sourceFormat2dUniform : ctx->sourceFormatUniform;
    GLint uCrop = use2D ? ctx->crop2dUniform : ctx->cropUniform;
    GLint uDepthCropped = use2D ? ctx->depthCropped2dUniform : ctx->depthCroppedUniform;

    glUseProgram(prog);

    glActiveTexture(GL_TEXTURE0);
    if (use2D) {
        glBindTexture(GL_TEXTURE_2D, colorTex2D);
    }
    else {
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, ctx->oesTexture);
    }
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, upsampling ? ctx->upsampleTexture : depthTex);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, ctx->offsetTexture);
    glUniformMatrix4fv(uTexMatrix, 1, GL_FALSE, texMatrix);
    glUniform1f(uOcclusion, occluding ? 1.0f : 0.0f);
    glUniform1f(uConvergence, frameConv);
    glUniform1f(uDispTexels, separation * ctx->upsampleWidth);
    glUniform1f(uLowResWidth, (float)ctx->upsampleWidth);
    int srcTexW = depthWarpSourceWidth(
            use2D, ctx->alignRingW,
            atomic_load_explicit(&ctx->sourceVideoWidth, memory_order_relaxed),
            ctx->videoWidth);
    int edgeFadePx = depthEffectiveEdgeFadePx(autoConvActive, ctx->edgeFadeOverride);
    glUniform1f(uFrameWidth, (float)srcTexW);

    // Mono is a single full width draw with zero disparity, which with the 3D
    // switched off lands in the left half of the double wide chain. Stereo
    // draws the left eye into the left half and the right eye into the right
    // half, with opposite disparity signs
    int eyes = warping ? 2 : 1;

    // Half a texel of the sampled source texture, which the shifted sample is
    // held inside, or with the clamp off a whole frame outside either edge.
    glUniform1f(uSrcInset, ctx->srcInsetOn ? 0.5f / (float)srcTexW : -1.0f);
    glUniform1f(uEdgeFade, (float)edgeFadePx / (float)ctx->videoWidth);
    // Mono never uses the depth it reads, so it keeps the single fetch
    int warpCubicOn = ctx->warpCubic && eyes == 2 && !nativeStereoSrc
            && ctx->stereoMode != DEPTH_MODE_EYETEST;
    int depthWarpActive = eyes == 2 && !nativeStereoSrc
            && ctx->stereoMode != DEPTH_MODE_EYETEST;
    int depthCubicMode = depthWarpActive
            ? depthWarpDepthCubicEffective(ctx->depthCubicOverride, ctx->videoWidth)
            : DEPTH_CUBIC_OFF;
    // Skip frames where JBU/depth-warp did not run (e.g. mono 2D) from split timers
    int jbuBoxTimerBucket = upsampling ? (ctx->depthJbuBox ? 1 : 0) : -1;
    int depthCubicTimerBucket = depthWarpActive ? depthCubicMode : -1;
    glUniform1f(uDepthCubic, (float)depthCubicMode);
    glUniform1f(uWarpCubic, warpCubicOn ? 1.0f : 0.0f);
    glUniform1f(uSourceFormat, immersiveActive(ctx) ? 0.0f : (float)ctx->stereoSourceFormat);
    glUniform4f(uCrop, slotCrop.x0, slotCrop.y0, slotCrop.w, slotCrop.h);
    glUniform1f(uDepthCropped,
                (!upsampling && !nativeStereoSrc && ctx->localMedia
                 && ctx->stereoMode == DEPTH_MODE_MODEL) ? 1.0f : 0.0f);
    setGradeUniforms(ctx, uGradeOn, uGrade, ctx->gradeOn);

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, VERTEX_DATA);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, VERTEX_DATA + 2);
    glEnableVertexAttribArray(1);

    // The unwarped frame, drawn first so the real eye passes overwrite it and
    // the submitted frame is unaffected. Readback and file writes stall the
    // frame loop for a while, which is fine for a one off debug capture.
    // One eye's picture in the chain: the session's video size, or round the
    // viewer the decoded frame's own (syncVideoSwapchainShape)
    int eyeW = ctx->chainEyeW > 0 ? ctx->chainEyeW : ctx->videoWidth;
    int eyeH = ctx->chainEyeH > 0 ? ctx->chainEyeH : ctx->videoHeight;
    unsigned char* captureBuf = NULL;
    size_t captureBytes = (size_t)eyeW * eyeH * 4;
    if (ctx->captureRequested) {
        captureBuf = malloc(captureBytes);
        if (captureBuf != NULL) {
            glViewport(0, 0, eyeW, eyeH);
            glUniform1f(uDisparity, 0.0f);
            glUniform1f(uBarTest, 0.0f);
            glUniform3f(uTint, 1.0f, 1.0f, 1.0f);
            // The frame as it arrived, which is what the depth passes saw
            glUniform1f(uGradeOn, 0.0f);
            glUniform1f(uWarpCubic, 0.0f);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            glUniform1f(uGradeOn, ctx->gradeOn ? 1.0f : 0.0f);
            glUniform1f(uWarpCubic, warpCubicOn ? 1.0f : 0.0f);
            glReadPixels(0, 0, eyeW, eyeH, GL_RGBA, GL_UNSIGNED_BYTE, captureBuf);
            writeCapture(ctx, "source", captureBuf, captureBytes);
        }
    }

    for (int eye = 0; eye < eyes; eye++) {
        glViewport(eye * eyeW, 0, eyeW, eyeH);
        float disparity = 0.0f;
        if (eyes == 2 && ctx->stereoMode != DEPTH_MODE_EYETEST) {
            disparity = (eye == 0) ? separation : -separation;
        }
        glUniform1f(uDisparity, disparity);
        glUniform1f(uEyeIndex, (float)eye);
        glUniform1f(uBarTest, ctx->stereoMode == DEPTH_MODE_SHIFTTEST ? 1.0f : 0.0f);

        if (ctx->stereoMode == DEPTH_MODE_EYETEST) {
            // Half 0 red, half 1 blue
            if (eye == 0) {
                glUniform3f(uTint, 1.0f, 0.2f, 0.2f);
            }
            else {
                glUniform3f(uTint, 0.2f, 0.2f, 1.0f);
            }
        }
        else {
            glUniform3f(uTint, 1.0f, 1.0f, 1.0f);
        }

        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }

    // Measure where the bar actually landed in each half drawn. Positive
    // shift means content moved right in that eye. Flat, only the left half
    // is drawn, and both eyes are shown it.
    if (ctx->stereoMode == DEPTH_MODE_SHIFTTEST && ctx->barTestFramesLogged < 3) {
        int rowWidth = eyeW * eyes;
        unsigned char* row = malloc((size_t)rowWidth * 4);
        if (row != NULL) {
            glReadPixels(0, eyeH / 2, rowWidth, 1, GL_RGBA, GL_UNSIGNED_BYTE, row);
            for (int half = 0; half < eyes; half++) {
                long sum = 0, count = 0;
                for (int x = 0; x < eyeW; x++) {
                    if (row[(size_t)((half * eyeW) + x) * 4] > 128) {
                        sum += x;
                        count++;
                    }
                }
                if (count > 0) {
                    double center = (double)sum / (double)count / (double)eyeW;
                    LOGI("bar test: half %d (%s) bar center %.4f, shift %+.4f",
                         half, eyes == 1 ? "flat, both eyes" : (half == 0 ? "left eye" : "right eye"),
                         center, center - 0.5);
                }
                else {
                    LOGI("bar test: half %d no bar found", half);
                }
            }
            free(row);
        }
        ctx->barTestFramesLogged++;
    }

    if (ctx->captureRequested) {
        if (captureBuf != NULL) {
            for (int eye = 0; eye < eyes; eye++) {
                glReadPixels(eye * eyeW, 0, eyeW, eyeH, GL_RGBA, GL_UNSIGNED_BYTE, captureBuf);
                writeCapture(ctx, eye == 0 ? "left" : "right", captureBuf, captureBytes);
            }
            free(captureBuf);
        }
        writeCaptureDepthTexture(ctx, depthTex, slotCrop);
        if (upsampling) {
            size_t count = (size_t)ctx->upsampleWidth * ctx->upsampleHeight;
            unsigned char* rgba = malloc(count * 4);
            unsigned char* alpha = malloc(count);
            if (rgba != NULL && alpha != NULL) {
                glBindFramebuffer(GL_FRAMEBUFFER, ctx->upsampleFbo);
                glReadPixels(0, 0, ctx->upsampleWidth, ctx->upsampleHeight, GL_RGBA,
                             GL_UNSIGNED_BYTE, rgba);
                for (size_t i = 0; i < count; i++) {
                    alpha[i] = rgba[i * 4 + 3];
                }
                writeCapture(ctx, "upsampled", alpha, count);
            }
            free(rgba);
            free(alpha);
        }
        // Best effort, from the pair the live map was made from, which the
        // depth threads may be part way through refilling. The depth texture
        // above is the exact one this frame sampled.
        int pair = atomic_load_explicit(&ctx->depthLastPair, memory_order_relaxed);
        writeCapture(ctx, "modelinput", ctx->modelInput[pair],
                     (size_t)ctx->depthTexW * ctx->depthTexH * 3 * sizeof(float));
        writeCapture(ctx, "depthraw", ctx->modelOutput[pair],
                     (size_t)ctx->depthTexW * ctx->depthTexH * sizeof(float));
        ctx->captureRequested = 0;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    XrSwapchainImageReleaseInfo releaseInfo = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
    xrReleaseSwapchainImage(ctx->swapchain, &releaseInfo);
    // What the layers show from here on (guarantees swapchain has at least one released image)
    ctx->swapchainHasFrame = 1;
    ctx->drawnEyes = eyes;

    // Close this frame's query and collect whichever earlier one has landed.
    // Never blocks: an unfinished query is simply left for a later frame.
    if (warpTimingOpened) {
        pfnEndQuery(GL_TIME_ELAPSED_EXT);
        ctx->gpuTimerActive = 0;
        ctx->timerPending[ctx->timerSlot] = 1;
        ctx->timerWarpCubic[ctx->timerSlot] = warpCubicOn;
        ctx->timerJbuBox[ctx->timerSlot] = jbuBoxTimerBucket;
        ctx->timerDepthCubic[ctx->timerSlot] = depthCubicTimerBucket;
        ctx->timerPendingFrames[ctx->timerSlot] = 0;
        ctx->timerSlot = 1 - ctx->timerSlot;
    }

    // Letterbox detection on live OES frames: ambilight runs strictly on its
    // original 30-frame cadence when ambilight/room is active (identical to main),
    // and depth bar detection runs independently only when depth crop needs it.
    // Down here outside the warp and room GPU timer queries so PBO readback
    // cannot starve timer query availability.
    if (!use2D) {
        if (sampled && ctx->ambiBarDetect) {
            finishAmbiBarDetect(ctx);
            if (++ctx->ambiBarCounter >= AMBI_BAR_PERIOD) {
                ctx->ambiBarCounter = 0;
                int ambiSlot = gpuTimerStageBegin(ctx, GPU_STAGE_OTHER);
                runAmbiBarDetect(ctx, texMatrix);
                gpuTimerStageEnd(ctx, GPU_STAGE_OTHER, ambiSlot);
            }
        }
        int depthCropActive = ctx->localMedia && ctx->stereoMode == DEPTH_MODE_MODEL
                && ctx->stereoLive && !nativeStereoSrc
                && ctx->depthModelGlReady && !depthGaveUp && ctx->depthCropEnabled;
        stepDepthBarDetect(ctx, texMatrix, depthCropActive);
    }

    // Last of all, after the video has been queued and the main query closed.
    // GL runs one queue in order, and under head motion the compositor preempts
    // this full resolution pass often enough to stretch it past 20 ms: anything
    // queued behind it waits, which is what the video was doing while this ran
    // first. Behind the warp a preempted room only holds up its own layer, and
    // the compositor covers that by reprojecting the image it already has.
    // The two timer pairs stay disjoint: the main one is ended just above, and
    // renderRoom opens its own once it has its swapchain image.
    if (roomOn) {
        int64_t roomStartNs = nowNs();
        renderRoom(ctx);
        ctx->frameProf.curRoomWallNs += (nowNs() - roomStartNs);
    }

    ctx->everRendered = 1;
}

void renderVideoFrame(XrCtx* ctx, const float* texMatrix, float separation) {
    // Picks up whatever the stage thread most recently finished, once per
    // frame and before anything below samples a depth slot. The acquire is
    // what makes the fence stored alongside the index visible here.
    ctx->depthReadIndex = atomic_load_explicit(&ctx->depthStagedIndex, memory_order_acquire);
    ctx->warpRedraw = 0;

    int depthGaveUp = atomic_load_explicit(&ctx->depthGaveUp, memory_order_relaxed);
    int nativeStereoSrc = ctx->stereoSourceFormat == STEREO_SRC_SBS
            || ctx->stereoSourceFormat == STEREO_SRC_OU;
    int depthMapReady = ctx->stereoMode == DEPTH_MODE_MODEL
            ? (ctx->depthModelGlReady && !depthGaveUp
               && atomic_load_explicit(&ctx->depthMapsStaged, memory_order_acquire) > 0)
            : (ctx->stereoMode != DEPTH_MODE_OFF);
    DepthCropRect slotCrop = (!nativeStereoSrc && ctx->localMedia
            && ctx->stereoMode == DEPTH_MODE_MODEL && depthMapReady)
            ? ctx->depthSlotCrop[ctx->depthReadIndex] : depthCropFull();
    if (slotCrop.w <= 1e-4f || slotCrop.h <= 1e-4f) {
        slotCrop = depthCropFull();
    }
    waitForDepthSlot(ctx);
    GLuint depthTex = ctx->depthTextures[ctx->depthReadIndex];
    float slotConvBase = ctx->depthSlotConv[ctx->depthReadIndex];
    uint64_t slotConvSnapSeq = ctx->depthSlotConvSnapSeq[ctx->depthReadIndex];
    uint64_t slotMapSeq = ctx->depthSlotMapSeq[ctx->depthReadIndex];
    renderVideoFrameCommon(ctx, 0, 0, texMatrix, depthTex, depthMapReady,
                           slotCrop, slotConvBase, slotConvSnapSeq, slotMapSeq,
                           nativeStereoSrc, separation);
}

static void cleanupPartialAlignRingGl(XrCtx* ctx) {
    for (int i = 0; i < DEPTH_ALIGN_RING_SLOTS; i++) {
        if (ctx->alignCopyFbo[i] != 0) {
            glDeleteFramebuffers(1, &ctx->alignCopyFbo[i]);
            ctx->alignCopyFbo[i] = 0;
        }
        if (ctx->alignColorTex[i] != 0) {
            glDeleteTextures(1, &ctx->alignColorTex[i]);
            ctx->alignColorTex[i] = 0;
        }
    }
    if (ctx->alignBlendFbo != 0) {
        glDeleteFramebuffers(1, &ctx->alignBlendFbo);
        ctx->alignBlendFbo = 0;
    }
    if (ctx->alignBlendDepthTex != 0) {
        glDeleteTextures(1, &ctx->alignBlendDepthTex);
        ctx->alignBlendDepthTex = 0;
    }
    if (ctx->copyOesProgram != 0) { glDeleteProgram(ctx->copyOesProgram); ctx->copyOesProgram = 0; }
    if (ctx->depthBlendProgram != 0) { glDeleteProgram(ctx->depthBlendProgram); ctx->depthBlendProgram = 0; }
    if (ctx->program2d != 0) { glDeleteProgram(ctx->program2d); ctx->program2d = 0; }
    if (ctx->upsampleProgram2d != 0) { glDeleteProgram(ctx->upsampleProgram2d); ctx->upsampleProgram2d = 0; }
    if (ctx->ambiProgram2d != 0) { glDeleteProgram(ctx->ambiProgram2d); ctx->ambiProgram2d = 0; }
    ctx->alignRingInitStage = 0;
}

// Staggered lazy initialization of the delayed-presentation GL_TEXTURE_2D ring
// (1 shader group or 1 native-resolution color slot per frame) so enabling
// aligned mode never causes a one-time render-thread hitch. Logs total ring MiB once.
int ensureAlignRingGl(XrCtx* ctx) {
    if (ctx->alignRingGlReady) {
        return 1;
    }
    if (ctx->alignRingGlFailed || ctx->alignRingSlots <= 0 || ctx->alignDepthTex[0] == 0) {
        return 0;
    }

    int stage = ctx->alignRingInitStage;
    if (stage == 0) {
        if (!linkProgram(&ctx->copyOesProgram, COPY_OES_FRAGMENT_SRC, "copy oes")
                || !linkProgram(&ctx->depthBlendProgram, DEPTH_BLEND_FRAGMENT_SRC, "depth blend")) {
            cleanupPartialAlignRingGl(ctx);
            ctx->alignRingGlFailed = 1;
            return 0;
        }
        ctx->copyOesTexMatrixUniform = glGetUniformLocation(ctx->copyOesProgram, "u_texmatrix");
        glUseProgram(ctx->copyOesProgram);
        glUniform1i(glGetUniformLocation(ctx->copyOesProgram, "u_texture"), 0);

        ctx->depthBlendMixUniform = glGetUniformLocation(ctx->depthBlendProgram, "u_mix");
        glUseProgram(ctx->depthBlendProgram);
        glUniform1i(glGetUniformLocation(ctx->depthBlendProgram, "u_depthA"), 0);
        glUniform1i(glGetUniformLocation(ctx->depthBlendProgram, "u_depthB"), 1);

        glGenTextures(1, &ctx->alignBlendDepthTex);
        glBindTexture(GL_TEXTURE_2D, ctx->alignBlendDepthTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, ctx->depthTexW, ctx->depthTexH, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &ctx->alignBlendFbo);
        glBindFramebuffer(GL_FRAMEBUFFER, ctx->alignBlendFbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               ctx->alignBlendDepthTex, 0);
        GLenum blendSt = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (blendSt != GL_FRAMEBUFFER_COMPLETE) {
            LOGW("depth align: blend FBO incomplete (0x%x)", blendSt);
            cleanupPartialAlignRingGl(ctx);
            ctx->alignRingGlFailed = 1;
            return 0;
        }
        ctx->alignRingInitStage = 1;
        return 0;
    }

    if (stage == 1) {
        if (!linkProgram2D(&ctx->program2d, FRAGMENT_SRC, "warp 2d")) {
            cleanupPartialAlignRingGl(ctx);
            ctx->alignRingGlFailed = 1;
            return 0;
        }
        ctx->texMatrix2dUniform = glGetUniformLocation(ctx->program2d, "u_texmatrix");
        ctx->disparity2dUniform = glGetUniformLocation(ctx->program2d, "u_disparity");
        ctx->tint2dUniform = glGetUniformLocation(ctx->program2d, "u_tint");
        ctx->barTest2dUniform = glGetUniformLocation(ctx->program2d, "u_barTest");
        ctx->occlusion2dUniform = glGetUniformLocation(ctx->program2d, "u_occlusion");
        ctx->eyeIndex2dUniform = glGetUniformLocation(ctx->program2d, "u_eyeIndex");
        ctx->convergence2dUniform = glGetUniformLocation(ctx->program2d, "u_convergence");
        ctx->dispTexels2dUniform = glGetUniformLocation(ctx->program2d, "u_dispTexels");
        ctx->lowResWidth2dUniform = glGetUniformLocation(ctx->program2d, "u_lowResWidth");
        ctx->frameWidth2dUniform = glGetUniformLocation(ctx->program2d, "u_frameWidth");
        ctx->srcInset2dUniform = glGetUniformLocation(ctx->program2d, "u_srcInset");
        ctx->edgeFade2dUniform = glGetUniformLocation(ctx->program2d, "u_edgeFade");
        ctx->depthCubic2dUniform = glGetUniformLocation(ctx->program2d, "u_depthCubic");
        ctx->warpCubic2dUniform = glGetUniformLocation(ctx->program2d, "u_warpCubic");
        ctx->gradeOn2dUniform = glGetUniformLocation(ctx->program2d, "u_gradeOn");
        ctx->grade2dUniform = glGetUniformLocation(ctx->program2d, "u_grade");
        ctx->sourceFormat2dUniform = glGetUniformLocation(ctx->program2d, "u_sourceFormat");
        ctx->crop2dUniform = glGetUniformLocation(ctx->program2d, "u_crop");
        ctx->depthCropped2dUniform = glGetUniformLocation(ctx->program2d, "u_depthCropped");
        glUseProgram(ctx->program2d);
        glUniform1i(glGetUniformLocation(ctx->program2d, "u_texture"), 0);
        glUniform1i(glGetUniformLocation(ctx->program2d, "u_depth"), 1);
        glUniform1i(glGetUniformLocation(ctx->program2d, "u_offsets"), 2);
        glUniform1f(glGetUniformLocation(ctx->program2d, "u_showDepth"),
                    ctx->depthDebug ? 1.0f : 0.0f);
        glUniform4f(ctx->crop2dUniform, 0.0f, 0.0f, 1.0f, 1.0f);
        glUniform1f(ctx->depthCropped2dUniform, 0.0f);
        ctx->alignRingInitStage = 2;
        return 0;
    }

    if (stage == 2) {
        if (!linkProgram2D(&ctx->upsampleProgram2d, UPSAMPLE_FRAGMENT_SRC, "upsample 2d")
                || !linkProgram2D(&ctx->ambiProgram2d, AMBI_FRAGMENT_SRC, "ambi 2d")) {
            cleanupPartialAlignRingGl(ctx);
            ctx->alignRingGlFailed = 1;
            return 0;
        }
        ctx->upsample2dTexMatrixUniform = glGetUniformLocation(ctx->upsampleProgram2d, "u_texmatrix");
        ctx->upsample2dSigmaUniform = glGetUniformLocation(ctx->upsampleProgram2d, "u_sigmaR");
        ctx->upsample2dSharpUniform = glGetUniformLocation(ctx->upsampleProgram2d, "u_sharp");
        ctx->upsample2dCropUniform = glGetUniformLocation(ctx->upsampleProgram2d, "u_crop");
        ctx->upsample2dConvUniform = glGetUniformLocation(ctx->upsampleProgram2d, "u_convergence");
        ctx->upsample2dSrcTexelUniform = glGetUniformLocation(ctx->upsampleProgram2d, "u_srcTexel");
        ctx->upsample2dBoxOffsetUniform = glGetUniformLocation(ctx->upsampleProgram2d, "u_jbuBoxOffset");
        ctx->upsample2dJbuBoxUniform = glGetUniformLocation(ctx->upsampleProgram2d, "u_jbuBox");
        glUseProgram(ctx->upsampleProgram2d);
        glUniform1i(glGetUniformLocation(ctx->upsampleProgram2d, "u_texture"), 0);
        glUniform1i(glGetUniformLocation(ctx->upsampleProgram2d, "u_depth"), 1);
        glUniform2f(glGetUniformLocation(ctx->upsampleProgram2d, "u_depthSize"),
                    (float)ctx->depthTexW, (float)ctx->depthTexH);
        glUniform4f(ctx->upsample2dCropUniform, 0.0f, 0.0f, 1.0f, 1.0f);
        glUniform1f(ctx->upsample2dConvUniform, ctx->convergence);
        {
            float tx = 0.0f, ty = 0.0f, ox = 0.0f, oy = 0.0f;
            depthUpsampleSrcTexel(
                    1, ctx->alignRingW, ctx->alignRingH,
                    atomic_load_explicit(&ctx->sourceVideoWidth, memory_order_relaxed),
                    atomic_load_explicit(&ctx->sourceVideoHeight, memory_order_relaxed),
                    ctx->videoWidth, ctx->videoHeight, &tx, &ty);
            depthUpsampleBoxOffset(ctx->upsampleWidth, ctx->upsampleHeight, &ox, &oy);
            glUniform2f(ctx->upsample2dSrcTexelUniform, tx, ty);
            glUniform2f(ctx->upsample2dBoxOffsetUniform, ox, oy);
            glUniform1f(ctx->upsample2dJbuBoxUniform, ctx->depthJbuBox ? 1.0f : 0.0f);
        }

        ctx->ambi2dTexMatrixUniform = glGetUniformLocation(ctx->ambiProgram2d, "u_texmatrix");
        ctx->ambi2dCropUniform = glGetUniformLocation(ctx->ambiProgram2d, "u_crop");
        ctx->ambi2dGradeOnUniform = glGetUniformLocation(ctx->ambiProgram2d, "u_gradeOn");
        ctx->ambi2dGradeUniform = glGetUniformLocation(ctx->ambiProgram2d, "u_grade");
        glUseProgram(ctx->ambiProgram2d);
        glUniform1i(glGetUniformLocation(ctx->ambiProgram2d, "u_texture"), 0);
        ctx->alignRingInitStage = 3;
        return 0;
    }

    // Stages 3 .. 3 + alignRingSlots - 1: allocate exactly ONE color ring slot per frame.
    int slot = stage - 3;
    if (slot >= 0 && slot < ctx->alignRingSlots) {
        glGenTextures(1, &ctx->alignColorTex[slot]);
        glBindTexture(GL_TEXTURE_2D, ctx->alignColorTex[slot]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, ctx->alignRingW, ctx->alignRingH, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &ctx->alignCopyFbo[slot]);
        glBindFramebuffer(GL_FRAMEBUFFER, ctx->alignCopyFbo[slot]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               ctx->alignColorTex[slot], 0);
        GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (st != GL_FRAMEBUFFER_COMPLETE) {
            LOGW("depth align: color ring FBO %d incomplete (0x%x)", slot, st);
            cleanupPartialAlignRingGl(ctx);
            ctx->alignRingGlFailed = 1;
            return 0;
        }
        ctx->alignRingInitStage = stage + 1;
        if (slot + 1 < ctx->alignRingSlots) {
            return 0;
        }
    }

    ctx->alignRingGlReady = 1;
    if (!ctx->alignRingMemLogged) {
        ctx->alignRingMemLogged = 1;
        size_t vram = depthAlignRingVramBytes(ctx->alignRingW, ctx->alignRingH,
                                              ctx->depthTexW, ctx->depthTexH,
                                              ctx->alignRingSlots);
        LOGEV("depth align ring ready: %d slots at native %dx%d, depth %dx%d, %.1f MiB VRAM",
              ctx->alignRingSlots, ctx->alignRingW, ctx->alignRingH,
              ctx->depthTexW, ctx->depthTexH, (double)vram / (1024.0 * 1024.0));
    }
    return 1;
}

// Reconciles cross-thread playback state, stage-thread depth uploads, smooth
// lead ramp, recovery probes and 5-second telemetry strictly on the render thread.
void syncDepthAlignState(XrCtx* ctx, int stereoActive, int64_t now) {
    uint32_t resetSeq = atomic_load_explicit(&ctx->depthAlignResetSeq, memory_order_acquire);
    if (resetSeq != ctx->depthAlignResetSeen) {
        ctx->depthAlignResetSeen = resetSeq;
        depthAlignReset(&ctx->alignRing);
    }

    int eligible = atomic_load_explicit(&ctx->depthAlignedEligible, memory_order_relaxed);
    int setting = atomic_load_explicit(&ctx->depthAlignedSetting, memory_order_relaxed);
    int override = atomic_load_explicit(&ctx->depthAlignedOverride, memory_order_relaxed);
    int paused = atomic_load_explicit(&ctx->depthAlignedPaused, memory_order_relaxed);
    int isLive = atomic_load_explicit(&ctx->depthAlignedLive, memory_order_relaxed);
    uint32_t fpsBits = atomic_load_explicit(&ctx->depthAlignedFpsBits, memory_order_relaxed);
    uint32_t spdBits = atomic_load_explicit(&ctx->depthAlignedSpeedBits, memory_order_relaxed);
    float fps = 30.0f, spd = 1.0f;
    memcpy(&fps, &fpsBits, sizeof(fps));
    memcpy(&spd, &spdBits, sizeof(spd));

    int minSlotsNow = (fps * spd > 35.0f) ? DEPTH_ALIGN_MIN_SLOTS_HIGH_FPS : DEPTH_ALIGN_MIN_SLOTS;
    int budgetOk = ctx->alignRingSlots >= minSlotsNow && !ctx->alignRingGlFailed;
    if (eligible && ctx->alignRingSlots > 0 && !budgetOk && !ctx->alignBudgetBypassLogged) {
        ctx->alignBudgetBypassLogged = 1;
        LOGEV("depth align bypassed: %dx%d @ %.1f fps x%.2f needs >=%d slots, only %d fit 300 MiB cap",
              ctx->videoWidth, ctx->videoHeight, fps, spd, minSlotsNow, ctx->alignRingSlots);
    }

    int wasDegraded = ctx->alignRing.degraded;
    // Dreama Host: hold each frame for its own Mac depth (xr_depthalign.h)
    int liveGated = atomic_load_explicit(&ctx->depthAlignedLiveGated, memory_order_relaxed);
    if (liveGated) {
        depthAlignSetLiveGated(&ctx->alignRing, 1);
        depthAlignSetGating(&ctx->alignRing,
                            atomic_load_explicit(&ctx->depthAlignedGatingOn, memory_order_relaxed));
        depthAlignSetHoldBoundNs(&ctx->alignRing, (int64_t)atomic_load_explicit(
                &ctx->depthAlignedHoldBoundNs, memory_order_relaxed));
        isLive = 1;
    }
    depthAlignConfigure(&ctx->alignRing, eligible && budgetOk, setting, override,
                        stereoActive, isLive, fps, spd);
    depthAlignSetPaused(&ctx->alignRing, paused, now);

    if (depthAlignWanted(&ctx->alignRing) && !ctx->alignRingGlReady && !ctx->alignRingGlFailed) {
        ensureAlignRingGl(ctx);
    }

    if (ctx->alignRingGlReady) {
        depthAlignStepRamp(&ctx->alignRing, now);
    }

    for (int i = 0; i < ctx->alignRingSlots; i++) {
        uint64_t raw = atomic_load_explicit(&ctx->alignDepthSeq[i], memory_order_acquire);
        if (raw == 0) {
            continue;
        }
        uint64_t seq = raw & ~(1ULL << 63);
        if (liveGated) {
            // Timed, for the exact/held split and the hold bound's lag samples
            if ((raw & (1ULL << 63)) != 0) {
                // The map failed here: says nothing about how late the depths are
                depthAlignMarkDepthSkippedAt(&ctx->alignRing, i, seq, now, 0);
            }
            else {
                depthAlignMarkDepthReadyAt(&ctx->alignRing, i, seq, ctx->alignDepthIsCut[i], now);
            }
        }
        else if ((raw & (1ULL << 63)) != 0) {
            depthAlignMarkDepthSkipped(&ctx->alignRing, i, seq);
        }
        else {
            depthAlignMarkDepthReady(&ctx->alignRing, i, seq, ctx->alignDepthIsCut[i]);
        }
    }

    uint32_t inferSeq = atomic_load_explicit(&ctx->depthInferSeq, memory_order_acquire);
    if (inferSeq != ctx->depthInferSeen) {
        ctx->depthInferSeen = inferSeq;
        int64_t inferNs = (int64_t)atomic_load_explicit(&ctx->depthLastInferNs,
                                                        memory_order_relaxed);
        depthAlignNoteInferenceNs(&ctx->alignRing, inferNs, now);
    }
    if (wasDegraded && !ctx->alignRing.degraded && depthAlignActive(&ctx->alignRing)) {
        LOGEV("depth align recovered after throttle (avg infer %.1f ms <= 65%% of %.1f ms)",
              ctx->alignRing.lastInferDurationNs / 1e6, ctx->alignRing.targetDelayNs / 1e6);
    }

    int useRing = depthAlignUseRing(&ctx->alignRing) && ctx->alignRingGlReady;
    if (liveGated && depthAlignGatedNoteInUse(&ctx->alignRing, useRing)) {
        // Out of use (3D off, on-device depth, drained): the next use starts
        // from the frame latched then, never a picture from before
        LOGI("depth align: live depth-gated ring idle, cleared");
    }
    atomic_store_explicit(&ctx->depthAlignedActiveFlag, useRing, memory_order_release);
    int64_t appliedNs = (useRing && !ctx->alignRing.paused) ? ctx->alignRing.appliedDelayNs : 0;
    if (liveGated) {
        // No fixed delay here: what the picture is held by is the smoothed hold
        appliedNs = useRing ? ctx->alignRing.holdEwmaNs : 0;
    }
    atomic_store_explicit(&ctx->depthAlignedAppliedDelayNs, appliedNs, memory_order_release);

    if (liveGated) {
        int gstate = depthAlignGatedState(1, ctx->depthModelGlReady, ctx->alignRingSlots,
                                          minSlotsNow, ctx->alignRingOverCap,
                                          ctx->alignRingGlFailed, useRing);
        atomic_store_explicit(&ctx->gatedRingState, gstate, memory_order_release);
        atomic_store_explicit(&ctx->gatedRingPresented,
                              (long long)ctx->alignRing.gatedPresentedTotal, memory_order_relaxed);
        if (gstate != ctx->gatedRingLoggedState
                && (gstate == DEPTH_ALIGN_GATED_STATE_ACTIVE
                    || gstate == DEPTH_ALIGN_GATED_STATE_MISSING
                    || gstate == DEPTH_ALIGN_GATED_STATE_OVER_CAP
                    || gstate == DEPTH_ALIGN_GATED_STATE_GL_FAILED)) {
            // Once per change into a state that matters: on, or asked for and not there
            int bad = gstate != DEPTH_ALIGN_GATED_STATE_ACTIVE;
            ctx->gatedRingLoggedState = gstate;
            xrLog(bad ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO,
                  "depth align: live depth-gated ring %s (%d slots of %d needed, %dx%d @ %.0f fps)",
                  depthAlignGatedStateName(gstate), ctx->alignRingSlots, minSlotsNow,
                  ctx->videoWidth, ctx->videoHeight, fps);
        }
        else if (gstate == DEPTH_ALIGN_GATED_STATE_READY
                && ctx->gatedRingLoggedState == DEPTH_ALIGN_GATED_STATE_ACTIVE) {
            ctx->gatedRingLoggedState = gstate;
        }
    }

    // Never waits for a Java thread: when it has the lock, the samples stay in
    // the ring and the window stays open until the next loop
    if (liveGated && gatedShareTryAcquire(ctx)) {
        int64_t lags[DEPTH_ALIGN_GATED_LAG_SAMPLES];
        int n = depthAlignTakeLagSamples(&ctx->alignRing, lags, DEPTH_ALIGN_GATED_LAG_SAMPLES);
        DepthAlignStats gst;
        int haveWindow = depthAlignTakeLogWindow(&ctx->alignRing, now, &gst);
        {
            for (int k = 0; k < n; k++) {
                if (ctx->gatedLagShareCount >= DEPTH_ALIGN_GATED_LAG_SAMPLES) {
                    memmove(&ctx->gatedLagShare[0], &ctx->gatedLagShare[1],
                            sizeof(ctx->gatedLagShare[0]) * (DEPTH_ALIGN_GATED_LAG_SAMPLES - 1));
                    ctx->gatedLagShareCount = DEPTH_ALIGN_GATED_LAG_SAMPLES - 1;
                }
                ctx->gatedLagShare[ctx->gatedLagShareCount++] = lags[k];
            }
            if (haveWindow) {
                ctx->gatedStatsShare = gst;
                ctx->gatedStatsShareHoldEwmaNs = ctx->alignRing.holdEwmaNs;
                ctx->gatedStatsShareBoundNs = ctx->alignRing.holdBoundNs;
                ctx->gatedStatsShareReady = 1;
            }
        }
        gatedShareRelease(ctx);
        // Java logs the window (one depth3d: line) and shows it on the overlay
    }

    if (ctx->stereoWaiting && depthAlignActive(&ctx->alignRing) && ctx->alignRingGlReady
            && ctx->alignRing.lastReadyDepthSlot >= 0) {
        ctx->stereoWaiting = 0;
        ctx->warpRedraw = 1;
        LOGI("3d warping again (aligned) after %.0f ms", (now - ctx->stereoWaitNs) / 1e6);
    }

    DepthAlignStats st;
    if (!liveGated && depthAlignTakeLogWindow(&ctx->alignRing, now, &st)) {
        double n = st.windowPresented > 0 ? (double)st.windowPresented : 1.0;
        LOGI("Depth align (%s, %.1f fps x%.2f, every %d, tau %d ms): "
             "delay %.1f ms (target %.1f ms), "
             "age[exact=%d 1f=%d 2f+=%d avg=%.1f ms worst=%.1f ms], "
             "blends=%d, fallbacks=%d (total=%d), cuts=%d",
             ctx->alignRing.degraded ? "degraded" : "active",
             ctx->alignRing.contentFps, ctx->alignRing.playbackSpeed,
             ctx->alignRing.inferEvery, ctx->depthTauAlignedMs,
             ctx->alignRing.appliedDelayNs / 1e6,
             ctx->alignRing.targetDelayNs / 1e6,
             st.windowExact, st.windowAge1, st.windowAge2Plus,
             st.windowAgeNsSum / n / 1e6, st.windowAgeNsWorst / 1e6,
             st.windowBlends, st.windowFallbacks, st.totalFallbacks, st.windowCuts);
    }
}

// Presents one delayed frame from the ring paired with its exact (or linearly
// interpolated 50/60 fps) depth map via the shared renderVideoFrameCommon path.
void renderVideoFrameAligned(XrCtx* ctx, const DepthAlignDecision* dec, float separation) {
    static const float IDENTITY[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1,
    };
    if (dec == NULL || dec->colorSlot < 0 || dec->colorSlot >= ctx->alignRingSlots) {
        return;
    }
    ctx->warpRedraw = 0;
    ctx->depthReadIndex = atomic_load_explicit(&ctx->depthStagedIndex, memory_order_acquire);

    GLuint colorTex = ctx->alignColorTex[dec->colorSlot];
    GLuint depthTex = 0;
    DepthCropRect slotCrop = depthCropFull();
    float slotConvBase = 0.5f;
    uint64_t slotConvSnapSeq = 0;
    uint64_t slotMapSeq = 0;
    int haveAlignDepth = 0;
    if (dec->depthSlotA >= 0 && dec->depthSlotA < ctx->alignRingSlots) {
        waitForAlignDepthSlot(ctx, dec->depthSlotA);
        slotCrop = ctx->alignDepthCrop[dec->depthSlotA];
        slotConvBase = ctx->alignDepthConv[dec->depthSlotA];
        slotConvSnapSeq = ctx->alignDepthConvSnapSeq[dec->depthSlotA];
        slotMapSeq = ctx->alignDepthMapSeq[dec->depthSlotA];
        haveAlignDepth = 1;
        if (dec->depthSlotB >= 0 && dec->depthSlotB < ctx->alignRingSlots
                && dec->depthMix > 0.0f) {
            waitForAlignDepthSlot(ctx, dec->depthSlotB);
            runDepthBlend(ctx, ctx->alignDepthTex[dec->depthSlotA],
                          ctx->alignDepthTex[dec->depthSlotB], dec->depthMix);
            depthTex = ctx->alignBlendDepthTex;
            slotConvBase = slotConvBase * (1.0f - dec->depthMix)
                    + ctx->alignDepthConv[dec->depthSlotB] * dec->depthMix;
        }
        else {
            depthTex = ctx->alignDepthTex[dec->depthSlotA];
        }
    }
    else {
        waitForDepthSlot(ctx);
        depthTex = ctx->depthTextures[ctx->depthReadIndex];
        slotCrop = ctx->depthSlotCrop[ctx->depthReadIndex];
        slotConvBase = ctx->depthSlotConv[ctx->depthReadIndex];
        slotConvSnapSeq = ctx->depthSlotConvSnapSeq[ctx->depthReadIndex];
        slotMapSeq = ctx->depthSlotMapSeq[ctx->depthReadIndex];
        haveAlignDepth = atomic_load_explicit(&ctx->depthMapsStaged, memory_order_acquire) > 0;
    }
    if (slotCrop.w <= 1e-4f || slotCrop.h <= 1e-4f) {
        slotCrop = depthCropFull();
    }

    int nativeStereoSrc = ctx->stereoSourceFormat == STEREO_SRC_SBS
            || ctx->stereoSourceFormat == STEREO_SRC_OU;
    renderVideoFrameCommon(ctx, 1, colorTex, IDENTITY, depthTex, haveAlignDepth,
                           slotCrop, slotConvBase, slotConvSnapSeq, slotMapSeq,
                           nativeStereoSrc, separation);
}

// Average GPU time of the warp since this was last called, which is what the
// overlay wants. Returns 0 when the timer is unavailable.
JNIEXPORT jfloat JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeGetWarpGpuMs(JNIEnv* env, jobject thiz,
                                                                jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || ctx->overlayGpuSamples == 0) {
        return 0.0f;
    }
    float ms = (float)(ctx->overlayGpuTotalNs / (double)ctx->overlayGpuSamples / 1e6);
    ctx->overlayGpuTotalNs = 0;
    ctx->overlayGpuSamples = 0;
    return ms;
}

void updateEyeSeparationFromViews(XrCtx* ctx, const XrView views[ROOM_EYES]) {
    if (ctx == NULL || views == NULL) {
        return;
    }
    Vec3 p0 = { views[0].pose.position.x, views[0].pose.position.y, views[0].pose.position.z };
    Vec3 p1 = { views[1].pose.position.x, views[1].pose.position.y, views[1].pose.position.z };
    Vec3 d = vecSub(p1, p0);
    float ipd = sqrtf(vecDot(d, d));
    if (isfinite(ipd) && ipd >= DEPTH_IPD_MIN_M && ipd <= DEPTH_IPD_MAX_M) {
        ctx->eyeSeparationM = ipd;
        ctx->eyeSeparationValid = 1;
    }
}

// Tracks a bounded set of recently counted frame sequence numbers so
// per-refresh dedup stays exact across ring wrap and out-of-order completion.
int gpuSeqMarkIfNew(uint64_t seqs[GPU_TIMER_RING_SLOTS], int* pos, uint64_t seq) {
    if (seq == 0) {
        return 1;
    }
    for (int i = 0; i < GPU_TIMER_RING_SLOTS; i++) {
        if (seqs[i] == seq) {
            return 0;
        }
    }
    seqs[*pos] = seq;
    *pos = (*pos + 1) % GPU_TIMER_RING_SLOTS;
    return 1;
}

void frameProfRecordGpu(XrCtx* ctx, int stage, int64_t elapsedNs, uint64_t seq) {
    if (ctx == NULL || elapsedNs <= 0) {
        return;
    }
    FrameStageProf* p = &ctx->frameProf;
    switch (stage) {
        case GPU_STAGE_WARP:
            p->gpuWarpNs += elapsedNs;
            p->gpuWarpFrames++;
            break;
        case GPU_STAGE_DEPTH:
            p->gpuDepthNs += elapsedNs;
            p->gpuDepthFrames++;
            break;
        case GPU_STAGE_DANMAKU:
            p->gpuDanmakuNs += elapsedNs;
            p->gpuDanmakuFrames++;
            break;
        case GPU_STAGE_OTHER:
            p->gpuOtherNs += elapsedNs;
            if (gpuSeqMarkIfNew(p->otherProfSeqs, &p->otherProfSeqPos, seq)
                    || p->gpuOtherFrames == 0) {
                p->gpuOtherFrames++;
            }
            break;
        default:
            break;
    }
}

int gpuTimerStageBegin(XrCtx* ctx, int stage) {
    if (ctx == NULL || !ctx->timerSupported || ctx->captureRequested || ctx->gpuTimerActive
            || stage < 0 || stage >= GPU_STAGE_RING_COUNT) {
        return -1;
    }
    GpuStageTimerRing* ring = &ctx->gpuStageRings[stage];
    int slot = -1;
    for (int i = 0; i < GPU_TIMER_RING_SLOTS; i++) {
        int cand = (ring->nextSlot + i) % GPU_TIMER_RING_SLOTS;
        if (!ring->pending[cand] && ring->queries[cand] != 0) {
            slot = cand;
            break;
        }
    }
    if (slot < 0) {
        return -1;
    }
    pfnBeginQuery(GL_TIME_ELAPSED_EXT, ring->queries[slot]);
    ctx->gpuTimerActive = 1;
    ring->frameSeq[slot] = ctx->renderFrameSeq;
    ring->nextSlot = (slot + 1) % GPU_TIMER_RING_SLOTS;
    return slot;
}

void gpuTimerStageEnd(XrCtx* ctx, int stage, int slot) {
    if (ctx == NULL || slot < 0 || slot >= GPU_TIMER_RING_SLOTS
            || stage < 0 || stage >= GPU_STAGE_RING_COUNT) {
        return;
    }
    GpuStageTimerRing* ring = &ctx->gpuStageRings[stage];
    pfnEndQuery(GL_TIME_ELAPSED_EXT);
    ctx->gpuTimerActive = 0;
    ring->pending[slot] = 1;
    ring->pendingFrames[slot] = 0;
}

// Non-blocking drain of every render-context GPU timer query (warp, room,
// depth post, danmaku, other). Called once per display refresh so queries from
// previous refreshes land promptly even when a stage skipped the current refresh.
void gpuTimerDrainAll(XrCtx* ctx) {
    if (ctx == NULL || !ctx->timerSupported) {
        return;
    }
    // 1. Warp timer pair (checks both slots, non-blocking)
    for (int i = 0; i < 2; i++) {
        int s = (ctx->timerSlot + i) & 1;
        if (!ctx->timerPending[s]) {
            continue;
        }
        GLuint ready = 0;
        pfnGetQueryObjectuiv(ctx->timerQueries[s], GL_QUERY_RESULT_AVAILABLE_EXT, &ready);
        if (ready) {
            GLuint64 elapsed = 0;
            pfnGetQueryObjectui64v(ctx->timerQueries[s], GL_QUERY_RESULT_EXT, &elapsed);
            ctx->timerPending[s] = 0;
            ctx->timerPendingFrames[s] = 0;
            if (elapsed > 0 && elapsed < 50000000ull) {
                ctx->gpuTotalNs += (int64_t)elapsed;
                ctx->gpuSamples++;
                if (ctx->timerWarpCubic[s]) {
                    ctx->gpuCubicOnTotalNs += (int64_t)elapsed;
                    ctx->gpuCubicOnSamples++;
                }
                else {
                    ctx->gpuCubicOffTotalNs += (int64_t)elapsed;
                    ctx->gpuCubicOffSamples++;
                }
                int jb = ctx->timerJbuBox[s];
                if (jb == 0 || jb == 1) {
                    ctx->gpuJbuBoxNs[jb] += (int64_t)elapsed;
                    ctx->gpuJbuBoxSamples[jb]++;
                }
                int dc = ctx->timerDepthCubic[s];
                if (dc >= DEPTH_CUBIC_OFF && dc <= DEPTH_CUBIC_ALL) {
                    ctx->gpuDepthCubicNs[dc] += (int64_t)elapsed;
                    ctx->gpuDepthCubicSamples[dc]++;
                }
                ctx->overlayGpuTotalNs += (int64_t)elapsed;
                ctx->overlayGpuSamples++;
                uint64_t warpSeq = ctx->timerFrameSeq[s];
                rateBudgetGpuStage(&ctx->rateBudget, warpSeq, (int64_t)elapsed, 1);
                frameProfRecordGpu(ctx, GPU_STAGE_WARP, (int64_t)elapsed, warpSeq);
                if ((int64_t)elapsed > ctx->gpuMaxNs) {
                    ctx->gpuMaxNs = (int64_t)elapsed;
                }
            }
            else {
                ctx->gpuDropped++;
                ctx->gpuLastDroppedNs = elapsed;
            }
        }
        else if (++ctx->timerPendingFrames[s] > 90) {
            ctx->timerPending[s] = 0;
            ctx->timerPendingFrames[s] = 0;
            LOGW("XR warp: gave up on a GPU timer query that never landed");
        }
    }

    // 2. Room timer pair
    for (int i = 0; i < 2; i++) {
        int s = (ctx->roomTimerSlot + i) & 1;
        if (!ctx->roomTimerPending[s]) {
            continue;
        }
        GLuint ready = 0;
        pfnGetQueryObjectuiv(ctx->roomTimerQueries[s], GL_QUERY_RESULT_AVAILABLE_EXT, &ready);
        if (ready) {
            GLuint64 elapsed = 0;
            pfnGetQueryObjectui64v(ctx->roomTimerQueries[s], GL_QUERY_RESULT_EXT, &elapsed);
            ctx->roomTimerPending[s] = 0;
            ctx->roomTimerPendingFrames[s] = 0;
            if (elapsed > 0 && elapsed < 50000000ull) {
                ctx->roomGpuTotalNs += (int64_t)elapsed;
                ctx->roomGpuSamples++;
                uint64_t roomSeq = ctx->roomTimerFrameSeq[s];
                rateBudgetGpuStage(&ctx->rateBudget, roomSeq, (int64_t)elapsed, 0);
                frameProfRecordGpu(ctx, GPU_STAGE_OTHER, (int64_t)elapsed, roomSeq);
            }
            else {
                ctx->roomGpuDropped++;
            }
        }
        else if (++ctx->roomTimerPendingFrames[s] > 90) {
            ctx->roomTimerPending[s] = 0;
            ctx->roomTimerPendingFrames[s] = 0;
            LOGW("room: gave up on a GPU timer query that never landed");
        }
    }

    // 3. Stage rings: depth render passes, danmaku, other.
    // Drain in FIFO submission order starting at ring->nextSlot (oldest slot)
    // and deduplicate per-refresh counts via a ring set of recent frameSeqs so
    // ring wrap and out-of-order completion never miscount refreshes.
    for (int stage = 0; stage < GPU_STAGE_RING_COUNT; stage++) {
        GpuStageTimerRing* ring = &ctx->gpuStageRings[stage];
        int start = ring->nextSlot;
        for (int k = 0; k < GPU_TIMER_RING_SLOTS; k++) {
            int i = (start + k) % GPU_TIMER_RING_SLOTS;
            if (!ring->pending[i]) {
                continue;
            }
            GLuint ready = 0;
            pfnGetQueryObjectuiv(ring->queries[i], GL_QUERY_RESULT_AVAILABLE_EXT, &ready);
            if (ready) {
                GLuint64 elapsed = 0;
                pfnGetQueryObjectui64v(ring->queries[i], GL_QUERY_RESULT_EXT, &elapsed);
                ring->pending[i] = 0;
                ring->pendingFrames[i] = 0;
                if (elapsed > 0 && elapsed < 50000000ull) {
                    uint64_t seq = ring->frameSeq[i];
                    int newRefresh = gpuSeqMarkIfNew(ring->countedSeqs, &ring->countedPos, seq);
                    rateBudgetGpuStage(&ctx->rateBudget, seq, (int64_t)elapsed, 0);
                    if (stage == GPU_STAGE_DEPTH) {
                        ctx->frameProf.gpuDepthNs += (int64_t)elapsed;
                        if (newRefresh || ctx->frameProf.gpuDepthFrames == 0) {
                            ctx->frameProf.gpuDepthFrames++;
                        }
                    }
                    else if (stage == GPU_STAGE_DANMAKU) {
                        ctx->frameProf.gpuDanmakuNs += (int64_t)elapsed;
                        if (newRefresh || ctx->frameProf.gpuDanmakuFrames == 0) {
                            ctx->frameProf.gpuDanmakuFrames++;
                        }
                    }
                    else {
                        frameProfRecordGpu(ctx, GPU_STAGE_OTHER, (int64_t)elapsed, seq);
                    }
                }
            }
            else if (++ring->pendingFrames[i] > 90) {
                ring->pending[i] = 0;
                ring->pendingFrames[i] = 0;
            }
        }
    }
}

// Blits a decoded secondary virtual screen's OES frame into its 2D mono OpenXR
// swapchain using ctx->program in flat mono mode (honoring Dreama Host picture grade).
// Render thread only; zero work when the secondary screen is idle/static.
void blitExtraScreenFrame(XrCtx* ctx, int slot, const float* texMatrix) {
    if (ctx == NULL || texMatrix == NULL || slot < 0 || slot >= XR_MAX_EXTRA_SCREENS) {
        return;
    }
    if (ctx->sessionKind != SESSION_KIND_DREAMA_HOST || ctx->program == 0 || ctx->fbo == 0) {
        return;
    }
    if (!ctx->extraScreens[slot].active
            || ctx->extraScreens[slot].swapchain == XR_NULL_HANDLE
            || ctx->extraScreens[slot].images == NULL
            || ctx->extraScreens[slot].oesTexture == 0
            || ctx->extraScreens[slot].width <= 0
            || ctx->extraScreens[slot].height <= 0) {
        return;
    }

    uint32_t imageIndex = 0;
    XrSwapchainImageAcquireInfo acquireInfo = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
    if (XR_FAILED(xrAcquireSwapchainImage(ctx->extraScreens[slot].swapchain,
                                          &acquireInfo, &imageIndex))) {
        return;
    }
    XrSwapchainImageWaitInfo waitInfo = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
    waitInfo.timeout = XR_INFINITE_DURATION;
    if (XR_FAILED(xrWaitSwapchainImage(ctx->extraScreens[slot].swapchain, &waitInfo))) {
        XrSwapchainImageReleaseInfo relInfo = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
        xrReleaseSwapchainImage(ctx->extraScreens[slot].swapchain, &relInfo);
        return;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, ctx->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           ctx->extraScreens[slot].images[imageIndex].image, 0);
    glViewport(0, 0, ctx->extraScreens[slot].width, ctx->extraScreens[slot].height);
    if (ctx->srgbWriteControl) {
        glDisable(GL_FRAMEBUFFER_SRGB_EXT);
    }
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);

    glUseProgram(ctx->program);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, ctx->extraScreens[slot].oesTexture);
    glUniformMatrix4fv(ctx->texMatrixUniform, 1, GL_FALSE, texMatrix);
    glUniform1f(ctx->disparityUniform, 0.0f);
    glUniform1f(ctx->occlusionUniform, 0.0f);
    glUniform1f(ctx->eyeIndexUniform, 0.0f);
    glUniform1f(ctx->barTestUniform, 0.0f);
    glUniform3f(ctx->tintUniform, 1.0f, 1.0f, 1.0f);
    glUniform1f(ctx->sourceFormatUniform, 0.0f);
    glUniform1f(ctx->srcInsetUniform, -1.0f);
    glUniform1f(ctx->edgeFadeUniform, 0.0f);
    glUniform1f(ctx->depthCubicUniform, 0.0f);
    glUniform1f(ctx->warpCubicUniform, 0.0f);
    glUniform4f(ctx->cropUniform, 0.0f, 0.0f, 1.0f, 1.0f);
    glUniform1f(ctx->depthCroppedUniform, 0.0f);
    setGradeUniforms(ctx, ctx->gradeOnUniform, ctx->gradeUniform, ctx->gradeOn);

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, VERTEX_DATA);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, VERTEX_DATA + 2);
    glEnableVertexAttribArray(1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    XrSwapchainImageReleaseInfo releaseInfo = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
    xrReleaseSwapchainImage(ctx->extraScreens[slot].swapchain, &releaseInfo);
    ctx->extraScreens[slot].hasFrame = 1;
}
