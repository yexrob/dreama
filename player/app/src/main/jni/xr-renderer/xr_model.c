// The bundled controller model: one generic controller, baked like the rooms
// and drawn at each hand's grip, lit by a fixed light. Its own pass and its
// own projection layer, cleared to nothing round the models and put up over
// the picture and the panels, so a controller held up in front of the screen
// is never lost behind it. The ray and its dot are drawn into it too, after
// the hands and against their depth, and before anything the depth of the
// palette and the dock, the panels held near enough to have a hand behind
// them (xr_pointer_geom.h): with no depth between the compositor's layers,
// that is the only way a finger hides the beam and the palette hides a hand.
// Only the stick's badge, the splash, the toast on a flat screen, and the
// ray's quads where the pass could not draw it go over it.
//
// What it draws at each grip is a hand by default (xr_hand.h), posed from
// the controller's trigger, grip and thumb, or the bundled controller where
// the settings ask for it or the hands could not be made.
#include "xr_renderer.h"
#include "xr_shaders.h"

static int ensureModelSwapchain(XrCtx* ctx) {
    if (ctx->modelSwapchain != XR_NULL_HANDLE && ctx->modelFbo != 0) {
        return 1;
    }
    if (ctx->session == XR_NULL_HANDLE) {
        return 0;
    }
    int eyeW;
    int eyeH;
    worldEyeSize(ctx, &eyeW, &eyeH);
    if (!createArtSwapchain(ctx, eyeW * ROOM_EYES, eyeH, "create controller model swapchain",
                            &ctx->modelSwapchain, &ctx->modelImages, &ctx->modelImageCount)) {
        return 0;
    }
    LOGEV("swapchains alive %d with the controller models'", ctx->swapchainsAlive);
    glGenRenderbuffers(1, &ctx->modelDepthBuffer);
    glBindRenderbuffer(GL_RENDERBUFFER, ctx->modelDepthBuffer);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, eyeW * ROOM_EYES, eyeH);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    glGenFramebuffers(1, &ctx->modelFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, ctx->modelFbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER,
                              ctx->modelDepthBuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    ctx->modelEyeWidth = eyeW;
    ctx->modelEyeHeight = eyeH;
    return 1;
}

void releaseModelSwapchain(XrCtx* ctx) {
    if (ctx == NULL) {
        return;
    }
    destroyArtSwapchain(ctx, &ctx->modelSwapchain, &ctx->modelImages);
    ctx->modelImageCount = 0;
    if (ctx->modelFbo != 0) {
        glDeleteFramebuffers(1, &ctx->modelFbo);
        ctx->modelFbo = 0;
    }
    if (ctx->modelDepthBuffer != 0) {
        glDeleteRenderbuffers(1, &ctx->modelDepthBuffer);
        ctx->modelDepthBuffer = 0;
    }
    ctx->modelEyeWidth = 0;
    ctx->modelEyeHeight = 0;
    ctx->modelRendered = 0;
}

// Everything the pass draws with, the first frame a model shows, so a session
// that never shows one never makes any of it. The image is the room's size,
// a half per eye, made mid session the way the room's is. One failure is
// enough to stop asking.
static int initModelPass(XrCtx* ctx) {
    if (ctx->modelPassReady) {
        return ensureModelSwapchain(ctx);
    }
    if (ctx->modelPassFailed || ctx->session == XR_NULL_HANDLE) {
        return 0;
    }
    ctx->modelPassFailed = 1;

    GLuint vs = compileShader(GL_VERTEX_SHADER, MODEL_VERTEX_SRC);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, MODEL_FRAGMENT_SRC);
    if (vs == 0 || fs == 0) {
        return 0;
    }
    GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "a_position");
    glBindAttribLocation(program, 1, "a_normal");
    glBindAttribLocation(program, 2, "a_color");
    glLinkProgram(program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[512];
        glGetProgramInfoLog(program, sizeof(log), NULL, log);
        LOGE("controller model program link failed: %s", log);
        glDeleteProgram(program);
        return 0;
    }
    ctx->modelProgram = program;
    ctx->modelViewProjUniform = glGetUniformLocation(program, "u_viewproj");
    ctx->modelMatrixUniform = glGetUniformLocation(program, "u_model");
    ctx->modelAlphaUniform = glGetUniformLocation(program, "u_alpha");

    if (!ensureModelSwapchain(ctx)) {
        return 0;
    }
    if (ctx->timerSupported) {
        pfnGenQueries(2, ctx->modelTimerQueries);
    }

    ctx->modelPassReady = 1;
    ctx->modelPassFailed = 0;
    LOGEV("controller model pass ready at %dx%d per eye", ctx->modelEyeWidth, ctx->modelEyeHeight);
    return 1;
}

static void uploadHandBuffers(XrCtx* ctx, const float* vertices, int vertexCount,
                              const uint16_t* indices, int indexCount) {
    if (ctx->handVertexBuffer == 0) {
        glGenBuffers(1, &ctx->handVertexBuffer);
    }
    glBindBuffer(GL_ARRAY_BUFFER, ctx->handVertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)vertexCount * HAND_VERTEX_FLOATS * sizeof(float),
                 vertices, GL_STATIC_DRAW);
    if (ctx->handIndexBuffer == 0) {
        glGenBuffers(1, &ctx->handIndexBuffer);
    }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ctx->handIndexBuffer);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)indexCount * sizeof(uint16_t), indices,
                 GL_STATIC_DRAW);
    // The other passes draw from client arrays with nothing bound
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    ctx->handIndexCount = indexCount;
}

// The hands' program and mesh buffers, made the first time a hand shows (if
// hand.mesh was already uploaded on startup, those buffers are kept; otherwise
// the built-in procedural mesh is uploaded as fallback). One failure is enough
// to stop asking, and the bundled controller is drawn from then on.
static int initHands(XrCtx* ctx) {
    if (ctx->handsReady) {
        return 1;
    }
    if (ctx->handsFailed) {
        return 0;
    }
    ctx->handsFailed = 1;

    GLuint vs = compileShader(GL_VERTEX_SHADER, HAND_VERTEX_SRC);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, HAND_FRAGMENT_SRC);
    if (vs == 0 || fs == 0) {
        if (vs != 0) {
            glDeleteShader(vs);
        }
        if (fs != 0) {
            glDeleteShader(fs);
        }
        LOGE("hands: shaders did not compile, the controller is drawn instead");
        return 0;
    }
    GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "a_position");
    glBindAttribLocation(program, 1, "a_normal");
    glBindAttribLocation(program, 2, "a_bones");
    glBindAttribLocation(program, 3, "a_weightAlpha");
    glLinkProgram(program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[512];
        glGetProgramInfoLog(program, sizeof(log), NULL, log);
        LOGE("hands: program link failed, the controller is drawn instead: %s", log);
        glDeleteProgram(program);
        return 0;
    }

    if (!ctx->handAssetLoaded) {
        float* vertices = malloc(sizeof(float) * HAND_MESH_VERTS_MAX * HAND_VERTEX_FLOATS);
        uint16_t* indices = malloc(sizeof(uint16_t) * HAND_MESH_INDICES_MAX);
        int vertexCount = 0;
        int indexCount = 0;
        int built = vertices != NULL && indices != NULL
                && handMeshBuild(vertices, HAND_MESH_VERTS_MAX, indices, HAND_MESH_INDICES_MAX,
                                 &vertexCount, &indexCount)
                && vertexCount > 0 && indexCount > 0;
        if (!built) {
            free(vertices);
            free(indices);
            glDeleteProgram(program);
            LOGE("hands: the mesh could not be made, the controller is drawn instead");
            return 0;
        }
        uploadHandBuffers(ctx, vertices, vertexCount, indices, indexCount);
        free(vertices);
        free(indices);
    }

    ctx->handProgram = program;
    ctx->handViewProjUniform = glGetUniformLocation(program, "u_viewproj");
    ctx->handMatrixUniform = glGetUniformLocation(program, "u_model");
    ctx->handBonesUniform = glGetUniformLocation(program, "u_bones");
    ctx->handEyeUniform = glGetUniformLocation(program, "u_eye");
    ctx->handAlphaUniform = glGetUniformLocation(program, "u_alpha");
    ctx->handAlphaCutUniform = glGetUniformLocation(program, "u_alphaCut");
    ctx->handsReady = 1;
    ctx->handsFailed = 0;
    LOGEV("hands ready: %d triangles, %d bones a hand (%s)",
          ctx->handIndexCount / 3, HAND_BONE_COUNT,
          ctx->handAssetLoaded ? "asset"
                               : (ctx->handAssetDone ? "built-in" : "built-in, asset pending"));
    return 1;
}

// Where both eyes are this frame, for the models' own layer. A frame they
// cannot be placed on keeps the image it has.
static int locateModelViews(XrCtx* ctx) {
    XrViewLocateInfo locateInfo = { XR_TYPE_VIEW_LOCATE_INFO };
    locateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    locateInfo.displayTime = ctx->predictedDisplayTime;
    locateInfo.space = ctx->localSpace;
    XrViewState state = { XR_TYPE_VIEW_STATE };
    XrView views[ROOM_EYES];
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        views[eye].type = XR_TYPE_VIEW;
        views[eye].next = NULL;
    }
    uint32_t count = 0;
    if (XR_FAILED(xrLocateViews(ctx->session, &locateInfo, &state, ROOM_EYES, &count, views))
            || count < ROOM_EYES) {
        return 0;
    }
    XrViewStateFlags needed = XR_VIEW_STATE_ORIENTATION_VALID_BIT
            | XR_VIEW_STATE_POSITION_VALID_BIT;
    if ((state.viewStateFlags & needed) != needed) {
        return 0;
    }
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        ctx->modelViews[eye] = views[eye];
    }
    updateEyeSeparationFromViews(ctx, views);
    return 1;
}

// Picks up whichever of the pass's queries has landed, every frame whether it
// drew or not, with the same plausibility filter as the warp's and the room's
static void collectModelTimer(XrCtx* ctx) {
    int other = ctx->modelTimerSlot;
    if (!ctx->modelTimerPending[other]) {
        return;
    }
    GLuint ready = 0;
    pfnGetQueryObjectuiv(ctx->modelTimerQueries[other], GL_QUERY_RESULT_AVAILABLE_EXT, &ready);
    if (ready) {
        GLuint64 elapsed = 0;
        pfnGetQueryObjectui64v(ctx->modelTimerQueries[other], GL_QUERY_RESULT_EXT, &elapsed);
        ctx->modelTimerPending[other] = 0;
        ctx->modelTimerPendingFrames[other] = 0;
        if (elapsed > 0 && elapsed < 50000000ull) {
            ctx->modelGpuTotalNs += (int64_t)elapsed;
            ctx->modelGpuSamples++;
            uint64_t modelSeq = ctx->modelTimerFrameSeq[other];
            rateBudgetGpuStage(&ctx->rateBudget, modelSeq, (int64_t)elapsed, 0);
            frameProfRecordGpu(ctx, GPU_STAGE_OTHER, (int64_t)elapsed, modelSeq);
        }
        else {
            ctx->modelGpuDropped++;
        }
    }
    else if (++ctx->modelTimerPendingFrames[other] > 90) {
        ctx->modelTimerPending[other] = 0;
        ctx->modelTimerPendingFrames[other] = 0;
        LOGW("controller models: gave up on a GPU timer query that never landed");
    }
}


// The controller's inputs as a hand reads them. The input pass has its own
// readers; these are the hands' and ask no more of it.
static int handActionState(XrCtx* ctx, XrAction action, int hand, XrActionType type,
                           float* outValue) {
    *outValue = 0.0f;
    if (action == XR_NULL_HANDLE) {
        return 0;
    }
    XrActionStateGetInfo get = { XR_TYPE_ACTION_STATE_GET_INFO };
    get.action = action;
    get.subactionPath = ctx->handPaths[hand];
    if (type == XR_ACTION_TYPE_FLOAT_INPUT) {
        XrActionStateFloat state = { XR_TYPE_ACTION_STATE_FLOAT };
        if (XR_FAILED(xrGetActionStateFloat(ctx->session, &get, &state)) || !state.isActive) {
            return 0;
        }
        *outValue = state.currentState;
        return 1;
    }
    XrActionStateBoolean state = { XR_TYPE_ACTION_STATE_BOOLEAN };
    if (XR_FAILED(xrGetActionStateBoolean(ctx->session, &get, &state)) || !state.isActive) {
        return 0;
    }
    *outValue = state.currentState ? 1.0f : 0.0f;
    return 1;
}

static float handFloat(XrCtx* ctx, XrAction action, int hand) {
    float value;
    handActionState(ctx, action, hand, XR_ACTION_TYPE_FLOAT_INPUT, &value);
    return value;
}

static int handPressed(XrCtx* ctx, XrAction action, int hand) {
    float value;
    return handActionState(ctx, action, hand, XR_ACTION_TYPE_BOOLEAN_INPUT, &value)
            && value > 0.5f;
}

// A capacitive sensor: 1 or 0 where this controller's profile took the
// binding, HAND_TOUCH_UNKNOWN where nothing says
static int handTouch(XrCtx* ctx, XrAction action, int hand) {
    float value;
    if (!ctx->touchBound
            || !handActionState(ctx, action, hand, XR_ACTION_TYPE_BOOLEAN_INPUT, &value)) {
        return HAND_TOUCH_UNKNOWN;
    }
    return value > 0.5f ? 1 : 0;
}

// The stick pushed over this far puts the thumb down on it whatever the
// sensors say
#define HAND_STICK_PRESS 0.15f

static void readHandInput(XrCtx* ctx, int hand, HandInput* in) {
    memset(in, 0, sizeof(*in));
    in->trigger = handFloat(ctx, ctx->triggerAction, hand);
    in->grip = handFloat(ctx, ctx->grabAction, hand);
    in->triggerTouch = handTouch(ctx, ctx->triggerTouchAction, hand);
    in->thumbTouch[HAND_SPOT_STICK] = handTouch(ctx, ctx->stickTouchAction, hand);
    in->thumbTouch[HAND_SPOT_LOWER] = handTouch(ctx, ctx->lowerTouchAction, hand);
    in->thumbTouch[HAND_SPOT_UPPER] = handTouch(ctx, ctx->upperTouchAction, hand);
    // Unknown on a controller without a thumb rest, where nothing binds it
    in->thumbrestTouch = handTouch(ctx, ctx->thumbrestTouchAction, hand);
    int stick = 0;
    if (ctx->scrollAction != XR_NULL_HANDLE) {
        XrActionStateGetInfo get = { XR_TYPE_ACTION_STATE_GET_INFO };
        get.action = ctx->scrollAction;
        get.subactionPath = ctx->handPaths[hand];
        XrActionStateVector2f state = { XR_TYPE_ACTION_STATE_VECTOR2F };
        if (XR_SUCCEEDED(xrGetActionStateVector2f(ctx->session, &get, &state))
                && state.isActive) {
            stick = fabsf(state.currentState.x) > HAND_STICK_PRESS
                    || fabsf(state.currentState.y) > HAND_STICK_PRESS;
        }
    }
    // The stick pushed over or clicked; A or X, the right click, is the
    // lower button and B or Y, the middle click, the upper. The left menu
    // button puts the thumb on the stick, not on X (handThumbPresses).
    handThumbPresses(stick || handPressed(ctx, ctx->toggleAction, hand),
                     handPressed(ctx, ctx->rightClickAction, hand),
                     handPressed(ctx, ctx->middleClickAction, hand),
                     ctx->menuBound && handPressed(ctx, ctx->menuAction, hand),
                     in->thumbPress);
    in->paletteHold = sessionHasPalette(ctx)
            && paletteShouldHoldHandPose(&ctx->palette, &ctx->palettePose, hand);
}

// One hand's pose this frame: the controller read, the weights smoothed,
// the joints turned, a straight index laid along the ray, and the bones'
// skinning matrices the pass draws with
static void poseHand(XrCtx* ctx, int hand, float dt) {
    HandInput in;
    readHandInput(ctx, hand, &in);
    HandPose target;
    handPoseTarget(&in, &target);
    handPoseFilterStep(&ctx->handFilter[hand], &target, dt);
    const HandPose* pose = &ctx->handFilter[hand].pose;

    HandAngles angles;
    handPoseAngles(pose, &angles);
    // The aim against the grip is fixed for a controller, but read with the
    // grip each frame so a runtime that changes it is followed
    XrSpaceLocation aim = { XR_TYPE_SPACE_LOCATION };
    if (ctx->aimSpaces[hand] != XR_NULL_HANDLE
            && XR_SUCCEEDED(xrLocateSpace(ctx->aimSpaces[hand], ctx->gripSpaces[hand],
                                          ctx->predictedDisplayTime, &aim))
            && (aim.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
        Vec3 along = handAimDirection(aim.pose.orientation, hand == HAND_LEFT);
        // Only a pointing index, off the trigger with the hand closed, and
        // never while holding the hand-mounted palette edge
        handSteerIndex(&angles, pose->index, along,
                       handPointing(pose) * (1.0f - pose->hold));
    }
    float world[HAND_BONE_COUNT][16];
    handPoseBones(&angles, world);
    handSkinMatrices(world, ctx->handSkin[hand]);

    if (ctx->handShownSince[hand] == 0) {
        ctx->handShownSince[hand] = ctx->predictedDisplayTime;
    }
    double since = (double)(ctx->predictedDisplayTime - ctx->handShownSince[hand]) * 1e-9;
    ctx->handAlpha[hand] = handFadeIn((float)since);
}

// Where each hand's grip is this frame, and whether its model shows, read once
// a frame at the time the frame is shown, the time the eyes are drawn from.
// The input pass syncs the actions; where it returned before doing so, they
// are synced here.
void updateControllerModels(XrCtx* ctx) {
    int shown[HAND_COUNT] = { 0, 0 };
    int wantModels = ctx->modelOn
            || (sessionHasPalette(ctx) && paletteShouldShowControllers(&ctx->palette, &ctx->palettePose));
    // Hands unless the setting asks for the controller or they could not be
    // made, where the controller stands in for them
    int useHands = !ctx->modelLookController && !ctx->handsFailed;
    int live = wantModels && (useHands || ctx->modelReady) && !ctx->modelPassFailed
            && ctx->inputReady
            && ctx->gripAction != XR_NULL_HANDLE && !ctx->passthrough && ctx->shouldRender
            && ctx->sessionState == XR_SESSION_STATE_FOCUSED
            && ctx->splash.phase == SPLASH_GONE;
    if (live && !ctx->actionsSynced) {
        XrActiveActionSet active;
        active.actionSet = ctx->actionSet;
        active.subactionPath = XR_NULL_PATH;
        XrActionsSyncInfo sync = { XR_TYPE_ACTIONS_SYNC_INFO };
        sync.countActiveActionSets = 1;
        sync.activeActionSets = &active;
        live = XR_SUCCEEDED(xrSyncActions(ctx->session, &sync));
    }
    ctx->actionsSynced = 0;

    for (int h = 0; live && h < HAND_COUNT; h++) {
        if (ctx->gripSpaces[h] == XR_NULL_HANDLE) {
            continue;
        }
        XrActionStateGetInfo get = { XR_TYPE_ACTION_STATE_GET_INFO };
        get.action = ctx->gripAction;
        get.subactionPath = ctx->handPaths[h];
        XrActionStatePose state = { XR_TYPE_ACTION_STATE_POSE };
        int active = XR_SUCCEEDED(xrGetActionStatePose(ctx->session, &get, &state))
                && state.isActive;
        // In the space the models' layer is drawn in, whatever the picture is
        // locked to: a controller is in the room, not on the head
        XrSpaceLocation loc = { XR_TYPE_SPACE_LOCATION };
        if (!active || XR_FAILED(xrLocateSpace(ctx->gripSpaces[h], ctx->localSpace,
                                               ctx->predictedDisplayTime, &loc))) {
            continue;
        }
        shown[h] = controllerModelShown(ctx->modelOn, ctx->passthrough, ctx->profileKind[h],
                                        active, (unsigned)loc.locationFlags);
        if (shown[h]) {
            ctx->modelGrip[h] = loc.pose;
        }
    }

    // The hands' poses and per-model passthrough-volume fade (~150 ms), smoothed
    // over the time between display frames. Only fades while the cutout is active
    // and NOT in edit mode (where the ray & hand are needed for placement).
    float dt = 0.0f;
    if (live && ctx->handLastTime != 0 && ctx->predictedDisplayTime > ctx->handLastTime) {
        dt = (float)((double)(ctx->predictedDisplayTime - ctx->handLastTime) * 1e-9);
    }
    ctx->handLastTime = live ? ctx->predictedDisplayTime : 0;
    int ptCutoutActive = ptWinShowsCutout(ctx) ? 1 : 0;
    int ptEditing = (ctx->ptWinEdit.mode != PT_EDIT_OFF) ? 1 : 0;
    for (int h = 0; h < HAND_COUNT; h++) {
        if (shown[h]) {
            Vec3 modelPos = {
                ctx->modelGrip[h].position.x,
                ctx->modelGrip[h].position.y,
                ctx->modelGrip[h].position.z
            };
            int hideInBox = ptCutoutActive
                    && ptWinModelShouldFade(&ctx->ptWin, ptEditing, modelPos);
            float hideFade = ptWinStepFade(&ctx->modelPtFadeProg[h], hideInBox, dt,
                                           PT_WIN_MODEL_FADE_S);
            ctx->modelPtAlpha[h] = 1.0f - hideFade;
        }
        else {
            ctx->modelPtFadeProg[h] = 0.0f;
            ctx->modelPtAlpha[h] = 1.0f;
        }
        if (useHands && shown[h]) {
            poseHand(ctx, h, dt);
            ctx->handAlpha[h] *= ctx->modelPtAlpha[h];
        }
        else {
            ctx->handFilter[h].valid = 0;
            ctx->handShownSince[h] = 0;
        }
    }

    for (int h = 0; h < HAND_COUNT; h++) {
        ctx->modelShown[h] = shown[h];
    }
    ctx->modelsShowing = shown[HAND_LEFT] || shown[HAND_RIGHT];
    ctx->handsDrawn = useHands && ctx->modelsShowing;
    // An image left from before the models went is not shown when they come
    // back: the pass draws a fresh one first
    if (!ctx->modelsShowing) {
        ctx->modelRendered = 0;
    }
    int said = shown[HAND_LEFT] | (shown[HAND_RIGHT] << 1);
    if (said != 0 && useHands) {
        said |= 4;
    }
    if (said != ctx->modelsSaid) {
        ctx->modelsSaid = said;
        LOGI("controller models: left %s, right %s, as %s",
             shown[HAND_LEFT] ? "drawn" : "not drawn",
             shown[HAND_RIGHT] ? "drawn" : "not drawn", useHands ? "hands" : "controllers");
    }
}

// Both hands into the pass's image for one eye: their depth first and then
// their colour over it, so each pixel shows only the nearest skin and a hand
// reads as one translucent surface rather than its fingers through each
// other. The depth pass leaves out the faded wrist, which would otherwise
// cut a hole in the other hand behind it. Premultiplied, as the layer is
// composed.
static void drawHandsForEye(XrCtx* ctx, const float* models) {
    for (int pass = 0; pass < 2; pass++) {
        GLboolean colour = pass == 1 ? GL_TRUE : GL_FALSE;
        glColorMask(colour, colour, colour, colour);
        glDepthMask(pass == 0 ? GL_TRUE : GL_FALSE);
        glDepthFunc(pass == 0 ? GL_LESS : GL_LEQUAL);
        glUniform1f(ctx->handAlphaCutUniform, pass == 0 ? HAND_DEPTH_ALPHA_CUT : 0.0f);
        for (int h = 0; h < HAND_COUNT; h++) {
            if (!ctx->modelShown[h] || ctx->handAlpha[h] <= 0.005f) {
                continue;
            }
            // The left hand is the right one mirrored, which turns its
            // triangles the other way round
            glFrontFace(h == HAND_LEFT ? GL_CW : GL_CCW);
            glUniformMatrix4fv(ctx->handMatrixUniform, 1, GL_FALSE, models + h * 16);
            glUniformMatrix4fv(ctx->handBonesUniform, HAND_BONE_COUNT, GL_FALSE,
                               &ctx->handSkin[h][0][0]);
            glUniform1f(ctx->handAlphaUniform, ctx->handAlpha[h]);
            glDrawElements(GL_TRIANGLES, (GLsizei)ctx->handIndexCount, GL_UNSIGNED_SHORT,
                           (const void*)0);
        }
    }
}

static void drawHands(XrCtx* ctx) {
    float models[HAND_COUNT * 16];
    for (int h = 0; h < HAND_COUNT; h++) {
        if (ctx->modelShown[h]) {
            handModelMatrix(ctx->modelGrip[h], h == HAND_LEFT, models + h * 16);
        }
    }
    glUseProgram(ctx->handProgram);
    glBindBuffer(GL_ARRAY_BUFFER, ctx->handVertexBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ctx->handIndexBuffer);
    // Position, normal, the two bones, the first one's weight and the alpha
    GLsizei stride = HAND_VERTEX_FLOATS * sizeof(float);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (const void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, (const void*)(3 * sizeof(float)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, (const void*)(6 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, stride, (const void*)(8 * sizeof(float)));
    glEnableVertexAttribArray(3);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        glViewport(eye * ctx->modelEyeWidth, 0, ctx->modelEyeWidth, ctx->modelEyeHeight);
        float proj[16];
        float view[16];
        float viewProj[16];
        projectionFromFov(proj, ctx->modelViews[eye].fov, ROOM_NEAR_M, ROOM_FAR_MIN_M);
        viewFromPose(view, ctx->modelViews[eye].pose);
        matMul(viewProj, proj, view);
        glUniformMatrix4fv(ctx->handViewProjUniform, 1, GL_FALSE, viewProj);
        XrVector3f eyeAt = ctx->modelViews[eye].pose.position;
        glUniform3f(ctx->handEyeUniform, eyeAt.x, eyeAt.y, eyeAt.z);
        drawHandsForEye(ctx, models);
    }
    // Back as the controller's draw leaves things, but for the attribute
    // arrays past the first two, which the caller turns off
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
    glFrontFace(GL_CCW);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDisableVertexAttribArray(3);
}

// The bundled controller at each grip, both eyes
static void drawControllers(XrCtx* ctx) {
    float models[HAND_COUNT][16];
    for (int h = 0; h < HAND_COUNT; h++) {
        if (ctx->modelShown[h]) {
            controllerModelMatrix(ctx->modelGrip[h], h == HAND_LEFT, models[h]);
        }
    }
    glUseProgram(ctx->modelProgram);
    glBindBuffer(GL_ARRAY_BUFFER, ctx->modelVertexBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ctx->modelIndexBuffer);
    // The vertices as the file has them: position, normal, an unused texture
    // coordinate and the colour
    GLsizei stride = ROOM_MESH_VERTEX_FLOATS * sizeof(float);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (const void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, (const void*)(3 * sizeof(float)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, stride, (const void*)(8 * sizeof(float)));
    glEnableVertexAttribArray(2);
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        glViewport(eye * ctx->modelEyeWidth, 0, ctx->modelEyeWidth, ctx->modelEyeHeight);
        float proj[16];
        float view[16];
        float viewProj[16];
        // Near enough for a controller held up to the face, and nothing it
        // draws is ever far off
        projectionFromFov(proj, ctx->modelViews[eye].fov, ROOM_NEAR_M, ROOM_FAR_MIN_M);
        viewFromPose(view, ctx->modelViews[eye].pose);
        matMul(viewProj, proj, view);
        glUniformMatrix4fv(ctx->modelViewProjUniform, 1, GL_FALSE, viewProj);
        // Draw fully opaque controllers first in a single pass.
        glDisable(GL_BLEND);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LESS);
        glUniform1f(ctx->modelAlphaUniform, 1.0f);
        int anyFading = 0;
        for (int h = 0; h < HAND_COUNT; h++) {
            if (!ctx->modelShown[h] || ctx->modelPtAlpha[h] <= 0.005f) {
                continue;
            }
            if (ctx->modelPtAlpha[h] < 0.999f) {
                anyFading = 1;
                continue;
            }
            glUniformMatrix4fv(ctx->modelMatrixUniform, 1, GL_FALSE, models[h]);
            glDrawElements(GL_TRIANGLES, (GLsizei)ctx->modelIndexCount, GL_UNSIGNED_INT,
                           (const void*)0);
        }
        // Any controller mid-fade (150 ms in/out of passthrough volume) draws
        // depth-prepass then premultiplied color so back faces never bleed through.
        if (anyFading) {
            for (int h = 0; h < HAND_COUNT; h++) {
                if (!ctx->modelShown[h] || ctx->modelPtAlpha[h] <= 0.005f
                        || ctx->modelPtAlpha[h] >= 0.999f) {
                    continue;
                }
                glUniformMatrix4fv(ctx->modelMatrixUniform, 1, GL_FALSE, models[h]);
                glDisable(GL_BLEND);
                glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
                glDepthMask(GL_TRUE);
                glDepthFunc(GL_LESS);
                glDrawElements(GL_TRIANGLES, (GLsizei)ctx->modelIndexCount, GL_UNSIGNED_INT,
                               (const void*)0);
                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                glDepthMask(GL_FALSE);
                glDepthFunc(GL_LEQUAL);
                glEnable(GL_BLEND);
                glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
                glUniform1f(ctx->modelAlphaUniform, ctx->modelPtAlpha[h]);
                glDrawElements(GL_TRIANGLES, (GLsizei)ctx->modelIndexCount, GL_UNSIGNED_INT,
                               (const void*)0);
            }
            glDisable(GL_BLEND);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glDepthMask(GL_TRUE);
            glDepthFunc(GL_LESS);
        }
    }
}

// The program the ray, its dot and the near panels' depth are drawn with in
// the models' layer (xr_pointer_geom.h), the first time it draws them. One
// failure is enough: they are the quads they always were from then on.
static int initPointerProgram(XrCtx* ctx) {
    if (ctx->pointerProgram != 0) {
        return 1;
    }
    if (ctx->pointerProgramFailed) {
        return 0;
    }
    ctx->pointerProgramFailed = 1;
    GLuint vs = compileShader(GL_VERTEX_SHADER, POINTER_VERTEX_SRC);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, POINTER_FRAGMENT_SRC);
    if (vs == 0 || fs == 0) {
        if (vs != 0) {
            glDeleteShader(vs);
        }
        if (fs != 0) {
            glDeleteShader(fs);
        }
        LOGE("pointer: shaders did not compile, the ray stays a quad over the models");
        return 0;
    }
    GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "a_position");
    glBindAttribLocation(program, 1, "a_coord");
    glLinkProgram(program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[512];
        glGetProgramInfoLog(program, sizeof(log), NULL, log);
        LOGE("pointer: program link failed, the ray stays a quad over the models: %s", log);
        glDeleteProgram(program);
        return 0;
    }
    ctx->pointerProgram = program;
    ctx->pointerViewProjUniform = glGetUniformLocation(program, "u_viewproj");
    ctx->pointerShapeUniform = glGetUniformLocation(program, "u_shape");
    ctx->pointerRectUniform = glGetUniformLocation(program, "u_rect");
    ctx->pointerProgramFailed = 0;
    LOGEV("pointer drawn in the models' layer, the near panels' depth with it");
    return 1;
}

// One eye's view and projection for the models' image, as the models have it
static void modelEyeViewProj(const XrCtx* ctx, int eye, float* out) {
    float proj[16];
    float view[16];
    projectionFromFov(proj, ctx->modelViews[eye].fov, ROOM_NEAR_M, ROOM_FAR_MIN_M);
    viewFromPose(view, ctx->modelViews[eye].pose);
    matMul(out, proj, view);
}

// The pointer program's two inputs from vertices of PTR_VERTEX_FLOATS, client
// side with no buffer bound, as the other passes draw
static void pointerArrays(const float* verts) {
    GLsizei stride = PTR_VERTEX_FLOATS * sizeof(float);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, verts);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, verts + 3);
}

// The vertices pointerArrays pointed the two inputs at are on the stack of
// the draw that built them, so the arrays are turned off before it returns:
// nothing drawn after it can read through a pointer to them. Every pass
// points the two at its own vertices and turns them on before it draws.
static void pointerArraysOff(void) {
    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
}

// The near panels' depth before the models, so a hand behind the palette is
// hidden by it as it would be, and a beam going behind it. Depth alone, the
// colour masked off, and pushed a hair back so the beam's end and the dot on
// a panel are never lost in it.
static void drawPointerProxies(XrCtx* ctx, const PointerScene* sc) {
    if (sc->proxyCount <= 0) {
        return;
    }
    float quads[POINTER_PROXY_MAX][PTR_QUAD_VERTS * PTR_VERTEX_FLOATS];
    int count = sc->proxyCount < POINTER_PROXY_MAX ? sc->proxyCount : POINTER_PROXY_MAX;
    for (int i = 0; i < count; i++) {
        const PointerProxy* p = &sc->proxy[i];
        pointerBuildQuad(pointerPoseToLocal(sc, p->pose), p->halfW, p->halfH, p->halfW,
                         p->halfH, 1.0f, quads[i]);
    }
    glUseProgram(ctx->pointerProgram);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glUniform1i(ctx->pointerShapeUniform, 2);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(1.0f, 4.0f);
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        glViewport(eye * ctx->modelEyeWidth, 0, ctx->modelEyeWidth, ctx->modelEyeHeight);
        float viewProj[16];
        modelEyeViewProj(ctx, eye, viewProj);
        glUniformMatrix4fv(ctx->pointerViewProjUniform, 1, GL_FALSE, viewProj);
        for (int i = 0; i < count; i++) {
            const PointerProxy* p = &sc->proxy[i];
            glUniform3f(ctx->pointerRectUniform, p->halfW, p->halfH, p->radius);
            pointerArrays(quads[i]);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, PTR_QUAD_VERTS);
        }
    }
    glPolygonOffset(0.0f, 0.0f);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    pointerArraysOff();
}

// The beam and then the dot over the models, where the depth the models and
// the panels left says they are seen: a finger in front of the beam hides it,
// the dot behind a hand is behind it. Neither writes depth, so the dot lies
// over the beam's end. Premultiplied, as the layer is composed.
static void drawPointer(XrCtx* ctx, const PointerScene* sc) {
    if (!sc->beam && !sc->dot) {
        return;
    }
    // Between the eyes, which the ribbon faces and its width is held from
    Vec3 head = { 0.0f, 0.0f, 0.0f };
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        head.x += ctx->modelViews[eye].pose.position.x / (float)ROOM_EYES;
        head.y += ctx->modelViews[eye].pose.position.y / (float)ROOM_EYES;
        head.z += ctx->modelViews[eye].pose.position.z / (float)ROOM_EYES;
    }
    // Pixels a radian across the middle of the left eye's image, near enough
    // for both
    float span = tanf(ctx->modelViews[0].fov.angleRight) - tanf(ctx->modelViews[0].fov.angleLeft);
    float pxPerRad = span > 1e-3f ? (float)ctx->modelEyeWidth / span : 0.0f;

    float beam[PTR_BEAM_VERTS * PTR_VERTEX_FLOATS];
    float dot[PTR_QUAD_VERTS * PTR_VERTEX_FLOATS];
    int beamVerts = 0;
    int dotVerts = 0;
    if (sc->beam) {
        beamVerts = pointerBuildBeam(pointerToLocal(sc, sc->start), pointerToLocal(sc, sc->end),
                                     head, sc->beamWidthM, pxPerRad, PTR_BEAM_MIN_PX,
                                     &sc->profile, beam, PTR_BEAM_VERTS);
    }
    if (sc->dot && sc->dotSizeM > 0.0f) {
        float half = sc->dotSizeM * 0.5f;
        dotVerts = pointerBuildQuad(pointerPoseToLocal(sc, sc->dotPose), half, half, 1.0f, 1.0f,
                                    1.0f, dot);
    }
    if (beamVerts == 0 && dotVerts == 0) {
        return;
    }
    glUseProgram(ctx->pointerProgram);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glDepthMask(GL_FALSE);
    glDepthFunc(GL_LESS);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        glViewport(eye * ctx->modelEyeWidth, 0, ctx->modelEyeWidth, ctx->modelEyeHeight);
        float viewProj[16];
        modelEyeViewProj(ctx, eye, viewProj);
        glUniformMatrix4fv(ctx->pointerViewProjUniform, 1, GL_FALSE, viewProj);
        if (beamVerts > 0) {
            glUniform1i(ctx->pointerShapeUniform, 0);
            pointerArrays(beam);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, beamVerts);
        }
        if (dotVerts > 0) {
            glUniform1i(ctx->pointerShapeUniform, 1);
            pointerArrays(dot);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, dotVerts);
        }
    }
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    pointerArraysOff();
}

// The models' own pass, every display frame one shows, picture or not: a
// controller moves on its own, and the compositor only moves an image with
// the head. Queued after the warp, so the picture never waits on it. Both
// eyes, each model at its grip, over a clear to nothing, with a depth buffer
// of its own so a hand crossed in front of the other hides it.
void renderControllerModels(XrCtx* ctx) {
    if (ctx->modelPassReady && ctx->timerSupported) {
        collectModelTimer(ctx);
    }
    if (!ctx->modelsShowing || !initModelPass(ctx) || !locateModelViews(ctx)) {
        return;
    }
    // Hands where they are wanted and could be made, else the controller
    int hands = ctx->handsDrawn && initHands(ctx);
    if (!hands && !ctx->modelReady) {
        return;
    }
    uint32_t index = 0;
    XrSwapchainImageAcquireInfo acquire = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
    if (!checkXr(xrAcquireSwapchainImage(ctx->modelSwapchain, &acquire, &index),
                 "acquire controller model image")) {
        return;
    }
    XrSwapchainImageWaitInfo wait = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
    wait.timeout = XR_INFINITE_DURATION;
    xrWaitSwapchainImage(ctx->modelSwapchain, &wait);

    // Opened with the image in hand, as the room's is
    int timing = ctx->timerSupported && !ctx->captureRequested && !ctx->gpuTimerActive
            && !ctx->modelTimerPending[ctx->modelTimerSlot];
    if (timing) {
        pfnBeginQuery(GL_TIME_ELAPSED_EXT, ctx->modelTimerQueries[ctx->modelTimerSlot]);
        ctx->gpuTimerActive = 1;
        ctx->modelTimerFrameSeq[ctx->modelTimerSlot] = ctx->renderFrameSeq;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, ctx->modelFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           ctx->modelImages[index].image, 0);
    if (!ctx->modelRendered) {
        GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            LOGE("controller model framebuffer incomplete: 0x%x", status);
        }
    }
    // Colours as authored, already gamma encoded, like the room's
    if (ctx->srgbWriteControl) {
        glDisable(GL_FRAMEBUFFER_SRGB_EXT);
    }
    // Nothing but the models, so the layer shows through everywhere else.
    // The controller writes an alpha of one, which is premultiplied as it
    // stands, and the hands write theirs premultiplied.
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    // The ray and the near panels go into this image too where they can, so
    // the one depth buffer sorts them with the hands: the panels' depth
    // first, then the models, then the ray and its dot over what is in front
    // of them (xr_pointer_geom.h). Where they cannot, the quads draw the ray.
    const PointerScene* scene = &ctx->pointerScene;
    int pointer = scene->placed && initPointerProgram(ctx);
    if (pointer) {
        drawPointerProxies(ctx, scene);
    }
    if (hands) {
        drawHands(ctx);
    }
    else {
        drawControllers(ctx);
    }
    if (pointer) {
        // The models' attributes past the first two are no use to it
        glDisableVertexAttribArray(2);
        glDisableVertexAttribArray(3);
        drawPointer(ctx, scene);
    }

    if (timing) {
        pfnEndQuery(GL_TIME_ELAPSED_EXT);
        ctx->gpuTimerActive = 0;
        ctx->modelTimerPending[ctx->modelTimerSlot] = 1;
        ctx->modelTimerPendingFrames[ctx->modelTimerSlot] = 0;
        ctx->modelTimerSlot = 1 - ctx->modelTimerSlot;
    }

    // Handed back as the other passes expect to find it: no buffers bound and
    // none of the attribute arrays past the first two on. The first two are
    // on where the models drew last and off where the ray did, its vertices
    // gone with its draw (pointerArraysOff); every pass turns them on itself.
    glDisable(GL_DEPTH_TEST);
    glDisableVertexAttribArray(2);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    XrSwapchainImageReleaseInfo release = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
    xrReleaseSwapchainImage(ctx->modelSwapchain, &release);
    ctx->modelRendered = 1;
    if (pointer != ctx->modelImagePointer) {
        LOGI("ray and cursor %s", pointer ? "drawn in the models' layer"
                                          : "drawn as quads over the models' layer");
    }
    ctx->modelImagePointer = pointer;
}

// The model, a .room file painted from its vertex colours, read off the assets
// in Java and handed over on the frame loop, where the GL context is. Into
// buffers of its own at once, since it is small and never changes.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadControllerModel(JNIEnv* env, jobject thiz,
                                                                         jlong handle,
                                                                         jobject buffer,
                                                                         jint length) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || buffer == NULL || length <= 0 || ctx->modelReady) {
        return;
    }
    const unsigned char* data = (const unsigned char*)(*env)->GetDirectBufferAddress(env, buffer);
    if (data == NULL || (*env)->GetDirectBufferCapacity(env, buffer) < (jlong)length) {
        return;
    }
    RoomMeshInfo info;
    if (!roomMeshParse(data, (size_t)length, &info)) {
        LOGW("controller model is not a mesh the renderer reads (%d bytes)", length);
        return;
    }
    // Drawn in one go from its colours, so a part asking for an atlas would
    // come out wrong rather than missing
    if (info.atlasCount != 0 || roomMeshPaintedParts(&info) != (int)info.partCount) {
        LOGW("controller model asks for %u atlases, it is drawn from its colours alone",
             info.atlasCount);
        return;
    }
    glGenBuffers(1, &ctx->modelVertexBuffer);
    glBindBuffer(GL_ARRAY_BUFFER, ctx->modelVertexBuffer);
    glBufferData(GL_ARRAY_BUFFER,
                 (GLsizeiptr)info.vertexCount * ROOM_MESH_VERTEX_FLOATS * sizeof(float),
                 data + info.vertexOffset, GL_STATIC_DRAW);
    glGenBuffers(1, &ctx->modelIndexBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ctx->modelIndexBuffer);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)info.indexCount * sizeof(uint32_t),
                 data + info.indexOffset, GL_STATIC_DRAW);
    // The other passes draw from client arrays with nothing bound
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    ctx->modelIndexCount = (int)info.indexCount;
    ctx->modelReady = 1;
    if (controllerMeshBoundsFromVertices((const float*)(data + info.vertexOffset),
                                         (int)info.vertexCount, ROOM_MESH_VERTEX_FLOATS,
                                         &ctx->controllerBounds)) {
        LOGEV("controller bounds: R y=[%.4f,%.4f] L y=[%.4f,%.4f] (%d/%d support verts)",
              ctx->controllerBounds.hand[0].minBound.y, ctx->controllerBounds.hand[0].maxBound.y,
              ctx->controllerBounds.hand[1].minBound.y, ctx->controllerBounds.hand[1].maxBound.y,
              ctx->controllerBounds.hand[0].extremeCount,
              ctx->controllerBounds.hand[1].extremeCount);
    }
    LOGEV("controller model ready: %u vertices, %u triangles, %d bytes, %s", info.vertexCount,
          info.indexCount / 3, length, ctx->modelOn ? "shown" : "off for now");
}

// The Blender-modelled hand mesh (models/hand.mesh), read off the assets in
// Java and handed over on the frame loop where the GL context is. Strictly
// validated before uploading once; if missing or rejected, the built-in
// procedural mesh from handMeshBuild() is used instead.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadHandModel(JNIEnv* env, jobject thiz,
                                                                   jlong handle,
                                                                   jobject buffer,
                                                                   jint length) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || ctx->handAssetDone) {
        return;
    }
    ctx->handAssetDone = 1;
    if (buffer == NULL || length <= 0) {
        LOGW("hand: model asset rejected (%s), using the built-in mesh", "missing");
        return;
    }
    const unsigned char* data = (const unsigned char*)(*env)->GetDirectBufferAddress(env, buffer);
    if (data == NULL || (*env)->GetDirectBufferCapacity(env, buffer) < (jlong)length) {
        LOGW("hand: model asset rejected (%s), using the built-in mesh", "invalid buffer");
        return;
    }
    float* vertices = malloc(sizeof(float) * HAND_MESH_VERTS_MAX * HAND_VERTEX_FLOATS);
    uint16_t* indices = malloc(sizeof(uint16_t) * HAND_MESH_INDICES_MAX);
    if (vertices == NULL || indices == NULL) {
        free(vertices);
        free(indices);
        LOGW("hand: model asset rejected (%s), using the built-in mesh", "out of memory");
        return;
    }
    int vertexCount = 0;
    int indexCount = 0;
    const char* reason = NULL;
    if (!handMeshParse(data, (size_t)length, vertices, HAND_MESH_VERTS_MAX,
                       indices, HAND_MESH_INDICES_MAX,
                       &vertexCount, &indexCount, &reason)) {
        free(vertices);
        free(indices);
        LOGW("hand: model asset rejected (%s), using the built-in mesh",
             reason != NULL ? reason : "invalid");
        return;
    }
    int replacedBuiltIn = ctx->handsReady && !ctx->handAssetLoaded;
    uploadHandBuffers(ctx, vertices, vertexCount, indices, indexCount);
    free(vertices);
    free(indices);
    ctx->handAssetLoaded = 1;
    LOGEV("hand: model asset loaded (%d verts, %d tris)", vertexCount, indexCount / 3);
    if (replacedBuiltIn) {
        LOGEV("hands ready: %d triangles, %d bones a hand (asset, replaced built-in)",
              ctx->handIndexCount / 3, HAND_BONE_COUNT);
    }
}

// Whether the model is drawn, the setting each session starts from, which the
// Display tab's row can change. Handed down before the first frame, and again
// mid-session where the palette's hand mode row turns it on; it is read each
// frame, so the change shows on the next.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetControllerModel(JNIEnv* env, jobject thiz,
                                                                      jlong handle, jboolean on) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    ctx->modelOn = on ? 1 : 0;
    LOGEV("controller model %s", on ? "on" : "off");
}

// What the model is drawn as, a hand at each grip or the bundled controller,
// from the settings. Handed down before the first frame, and again mid-session
// from the palette's hand mode row. Either can be drawn at any time: the
// controller's mesh goes up with every session and the hands are made the
// first time they are drawn. updateControllerModels reads this each frame and
// clears the hands' pose when they go, so the switch shows on the next frame
// and hands coming back fade in.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetControllerLook(JNIEnv* env, jobject thiz,
                                                                     jlong handle,
                                                                     jboolean hands) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    ctx->modelLookController = hands ? 0 : 1;
    LOGEV("controller model drawn as %s", hands ? "hands" : "the controller");
}
