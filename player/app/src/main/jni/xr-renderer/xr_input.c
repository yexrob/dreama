// Controllers, hands and gaze: the actions they are read through, the ray
// they aim, and the per frame pass that turns it into hover, grab, panel
// presses and host mouse events.
#include "xr_renderer.h"

// A pinch is how these headsets click. The runtime's own pinch is used
// wherever it gives one, and where it does not the joints always are there,
// so it is measured instead: thumb tip to index tip, see xr_pinch.h.

static void initJointTracking(XrCtx* ctx) {
    if (!ctx->handTracking) {
        return;
    }
    if (XR_FAILED(xrGetInstanceProcAddr(ctx->instance, "xrCreateHandTrackerEXT",
                                        (PFN_xrVoidFunction*)&ctx->pfnCreateHandTracker))
            || XR_FAILED(xrGetInstanceProcAddr(ctx->instance, "xrDestroyHandTrackerEXT",
                                               (PFN_xrVoidFunction*)&ctx->pfnDestroyHandTracker))
            || XR_FAILED(xrGetInstanceProcAddr(ctx->instance, "xrLocateHandJointsEXT",
                                               (PFN_xrVoidFunction*)&ctx->pfnLocateHandJoints))
            || ctx->pfnCreateHandTracker == NULL || ctx->pfnLocateHandJoints == NULL) {
        LOGW("hand joint entry points missing");
        ctx->jointTracking = 0;
        return;
    }

    for (int h = 0; h < HAND_COUNT; h++) {
        XrHandTrackerCreateInfoEXT info = { XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT };
        info.hand = h == HAND_LEFT ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT;
        info.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
        if (!checkXr(ctx->pfnCreateHandTracker(ctx->session, &info, &ctx->handTrackers[h]),
                     "create hand tracker")) {
            ctx->handTrackers[h] = XR_NULL_HANDLE;
            return;
        }
    }
    ctx->jointTracking = 1;
    ctx->handAim = ctx->handAimOffered;
    LOGI("reading hand joints for pinch%s",
         ctx->handAim ? ", with the runtime's pinch flags beside them" : "");
}

// Which kind of thing is driving each hand. Hands are never still enough for
// the movement gate to mean anything, so they wake the pointer a different way
// and need to be told apart from controllers.
void refreshInputSource(XrCtx* ctx) {
    if (ctx->session == XR_NULL_HANDLE || !ctx->inputReady) {
        return;
    }
    for (int h = 0; h < HAND_COUNT; h++) {
        XrInteractionProfileState state = { XR_TYPE_INTERACTION_PROFILE_STATE };
        if (XR_FAILED(xrGetCurrentInteractionProfile(ctx->session, ctx->handPaths[h], &state))) {
            continue;
        }
        XrPath profile = state.interactionProfile;
        int kind = profileKind(profile != XR_NULL_PATH,
                               profile == ctx->handProfile || profile == ctx->msftHandProfile);
        // Without a pinch bound there is nothing to wake the pointer with, so
        // those hands stay on the movement gate rather than becoming unusable
        ctx->usingHands[h] = ctx->handClickOk && kind == PROFILE_HANDS;
        ctx->onExtHands[h] = kind == PROFILE_HANDS && profile == ctx->handProfile;
        ctx->onMsftHands[h] = kind == PROFILE_HANDS && profile == ctx->msftHandProfile;
        if (kind != ctx->profileKind[h]) {
            ctx->profileKind[h] = kind;
            // The rest clock belongs to whatever was on that hand, so a
            // controller's last movement must not go on counting for a hand
            controllerClockReset(&ctx->aimClock[h]);
            LOGI("hand %d profile: %s", h, kind == PROFILE_CONTROLLER ? "controller"
                                           : (kind == PROFILE_HANDS ? "hands" : "none"));
        }
    }
}

static XrPath toPath(XrCtx* ctx, const char* str) {
    XrPath path = XR_NULL_PATH;
    xrStringToPath(ctx->instance, str, &path);
    return path;
}

static XrAction makeAction(XrCtx* ctx, XrActionType type, const char* name, const char* label) {
    XrActionCreateInfo info = { XR_TYPE_ACTION_CREATE_INFO };
    info.actionType = type;
    strncpy(info.actionName, name, XR_MAX_ACTION_NAME_SIZE - 1);
    strncpy(info.localizedActionName, label, XR_MAX_LOCALIZED_ACTION_NAME_SIZE - 1);
    info.countSubactionPaths = HAND_COUNT;
    info.subactionPaths = ctx->handPaths;

    XrAction action = XR_NULL_HANDLE;
    if (!checkXr(xrCreateAction(ctx->actionSet, &info, &action), name)) {
        return XR_NULL_HANDLE;
    }
    return action;
}

// How much of a controller profile is offered: aim and trigger, which every
// profile has, then everything the pointer uses, then that and the left menu
// button gamepad mode reads
#define BIND_REDUCED 0
#define BIND_FULL 1
#define BIND_MENU 2

// The most bindings one profile is offered: the two hands' full set with the
// menu button, the vibration and touch comes to 29
#define BINDINGS_MAX 32

// One binding onto the list, or none and a warning where the list is full, so
// a set grown past it is cut short rather than written past the end
static void addBinding(XrCtx* ctx, XrActionSuggestedBinding* b, uint32_t* n, XrAction action,
                       const char* path) {
    if (*n >= BINDINGS_MAX) {
        LOGW("binding %s dropped, the list of %d is full", path, BINDINGS_MAX);
        return;
    }
    b[*n].action = action;
    b[*n].binding = toPath(ctx, path);
    (*n)++;
}

// One unsupported path rejects a whole profile, so the full set is offered
// first and a runtime that does not recognise this controller falls back to
// aim and trigger, which every profile has. The touch sensors go first of
// all, then the vibration, then the menu button, so a runtime that refused
// any would cost the drawn hands their touch, gamepad mode its rumble, or its
// Start and switch, rather than the pointer anything.
static void suggestBindings(XrCtx* ctx, const char* profile, int level, int haptic, int touch) {
    XrActionSuggestedBinding b[BINDINGS_MAX];
    uint32_t n = 0;
    int full = level >= BIND_FULL;
    int menu = 0;
    static const char* hands[HAND_COUNT] = { "/user/hand/left", "/user/hand/right" };
    // x and y on the left controller, a and b on the right
    static const char* rightClick[HAND_COUNT] = { "input/x/click", "input/a/click" };
    static const char* middleClick[HAND_COUNT] = { "input/y/click", "input/b/click" };
    static const char* lowerTouch[HAND_COUNT] = { "input/x/touch", "input/a/touch" };
    static const char* upperTouch[HAND_COUNT] = { "input/y/touch", "input/b/touch" };
    int simple = strstr(profile, "/khr/") != NULL;
    // Only Touch has a rest for the thumb beside the buttons
    int thumbrest = strstr(profile, "/oculus/") != NULL;
    touch = touch && full && !simple && ctx->triggerTouchAction != XR_NULL_HANDLE
            && ctx->stickTouchAction != XR_NULL_HANDLE && ctx->lowerTouchAction != XR_NULL_HANDLE
            && ctx->upperTouchAction != XR_NULL_HANDLE;

    for (int h = 0; h < HAND_COUNT; h++) {
        char path[XR_MAX_PATH_LENGTH];

        snprintf(path, sizeof(path), "%s/input/aim/pose", hands[h]);
        addBinding(ctx, b, &n, ctx->aimAction, path);

        snprintf(path, sizeof(path), "%s/%s", hands[h],
                 simple ? "input/select/click" : "input/trigger/value");
        addBinding(ctx, b, &n, ctx->triggerAction, path);

        // Where the controller model is drawn. Every controller profile has
        // a grip, but it is left out of the fallback all the same, so a
        // runtime that refused it would still point.
        if (full && ctx->gripAction != XR_NULL_HANDLE) {
            snprintf(path, sizeof(path), "%s/input/grip/pose", hands[h]);
            addBinding(ctx, b, &n, ctx->gripAction, path);
        }

        // Every controller profile has an output for it
        if (haptic && ctx->hapticAction != XR_NULL_HANDLE) {
            snprintf(path, sizeof(path), "%s/output/haptic", hands[h]);
            addBinding(ctx, b, &n, ctx->hapticAction, path);
        }

        if (!full || simple) {
            continue;
        }

        snprintf(path, sizeof(path), "%s/%s", hands[h], rightClick[h]);
        addBinding(ctx, b, &n, ctx->rightClickAction, path);

        snprintf(path, sizeof(path), "%s/%s", hands[h], middleClick[h]);
        addBinding(ctx, b, &n, ctx->middleClickAction, path);

        snprintf(path, sizeof(path), "%s/input/thumbstick", hands[h]);
        addBinding(ctx, b, &n, ctx->scrollAction, path);

        snprintf(path, sizeof(path), "%s/input/thumbstick/click", hands[h]);
        addBinding(ctx, b, &n, ctx->toggleAction, path);

        snprintf(path, sizeof(path), "%s/input/squeeze/value", hands[h]);
        addBinding(ctx, b, &n, ctx->grabAction, path);

        // Only the left: the right controller's is the system's
        if (level >= BIND_MENU && h == HAND_LEFT && ctx->menuAction != XR_NULL_HANDLE) {
            snprintf(path, sizeof(path), "%s/input/menu/click", hands[h]);
            addBinding(ctx, b, &n, ctx->menuAction, path);
            menu = 1;
        }

        // Only for posing the hands drawn in place of the controller model:
        // the index on the trigger, the thumb on the stick, the lower button
        // or the upper one, each its own so the thumb is drawn on the one it
        // is on, and apart from those the thumb on a rest, where a pull
        // still pinches
        if (touch) {
            snprintf(path, sizeof(path), "%s/input/trigger/touch", hands[h]);
            addBinding(ctx, b, &n, ctx->triggerTouchAction, path);

            const char* thumb[3] = { "input/thumbstick/touch", lowerTouch[h], upperTouch[h] };
            XrAction spot[3] = { ctx->stickTouchAction, ctx->lowerTouchAction,
                                 ctx->upperTouchAction };
            for (int t = 0; t < 3; t++) {
                snprintf(path, sizeof(path), "%s/%s", hands[h], thumb[t]);
                addBinding(ctx, b, &n, spot[t], path);
            }
            if (thumbrest && ctx->thumbrestTouchAction != XR_NULL_HANDLE) {
                snprintf(path, sizeof(path), "%s/input/thumbrest/touch", hands[h]);
                addBinding(ctx, b, &n, ctx->thumbrestTouchAction, path);
            }
        }
    }

    XrInteractionProfileSuggestedBinding suggest = { XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
    suggest.interactionProfile = toPath(ctx, profile);
    suggest.countSuggestedBindings = n;
    suggest.suggestedBindings = b;

    int vibration = haptic && ctx->hapticAction != XR_NULL_HANDLE;
    XrResult res = xrSuggestInteractionProfileBindings(ctx->instance, &suggest);
    if (XR_SUCCEEDED(res)) {
        LOGI("bindings accepted for %s (%s%s%s)", profile,
             menu ? "full, with the menu button" : (full ? "full" : "reduced"),
             vibration ? ", with the vibration" : "", touch ? ", with touch" : "");
        ctx->menuBound |= menu;
        ctx->hapticBound |= vibration;
        ctx->touchBound |= touch;
    }
    else if (touch) {
        LOGW("bindings with touch rejected for %s (%d), trying without it", profile, res);
        suggestBindings(ctx, profile, level, haptic, 0);
    }
    else if (vibration) {
        LOGW("bindings with the vibration rejected for %s (%d), trying without it", profile, res);
        suggestBindings(ctx, profile, level, 0, 0);
    }
    else if (menu) {
        LOGW("full bindings with the menu button rejected for %s (%d), trying without it",
             profile, res);
        suggestBindings(ctx, profile, BIND_FULL, 0, 0);
    }
    else if (full) {
        LOGW("full bindings rejected for %s (%d), trying aim and trigger only", profile, res);
        suggestBindings(ctx, profile, BIND_REDUCED, 0, 0);
    }
    else {
        LOGW("bindings rejected for %s (%d)", profile, res);
    }
}

// Hands have actions of their own, since some runtimes cannot serve one action
// from both a controller profile and a hand profile: bind the hands to the
// controllers' actions and a held controller reads as nothing. Each hand is
// read through the set its current profile calls for, so everything
// downstream still treats them identically: same ray, same handles, same
// picker.
static XrResult trySuggestHands(XrCtx* ctx, const char* profile, const char* aim,
                                const char* click, const char* grasp) {
    XrActionSuggestedBinding b[6];
    uint32_t n = 0;
    static const char* hands[HAND_COUNT] = { "/user/hand/left", "/user/hand/right" };

    // An action that was never made refuses the set like a wrong path would
    if (ctx->handAimAction == XR_NULL_HANDLE
            || (click != NULL && ctx->handPinchAction == XR_NULL_HANDLE)
            || (grasp != NULL && ctx->handGraspAction == XR_NULL_HANDLE)) {
        return XR_ERROR_HANDLE_INVALID;
    }

    for (int h = 0; h < HAND_COUNT; h++) {
        char path[XR_MAX_PATH_LENGTH];

        snprintf(path, sizeof(path), "%s/%s", hands[h], aim);
        b[n].action = ctx->handAimAction;
        b[n++].binding = toPath(ctx, path);

        if (click != NULL) {
            snprintf(path, sizeof(path), "%s/%s", hands[h], click);
            b[n].action = ctx->handPinchAction;
            b[n++].binding = toPath(ctx, path);
        }

        if (grasp != NULL) {
            snprintf(path, sizeof(path), "%s/%s", hands[h], grasp);
            b[n].action = ctx->handGraspAction;
            b[n++].binding = toPath(ctx, path);
        }
    }

    XrInteractionProfileSuggestedBinding suggest = { XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
    suggest.interactionProfile = toPath(ctx, profile);
    suggest.countSuggestedBindings = n;
    suggest.suggestedBindings = b;

    return xrSuggestInteractionProfileBindings(ctx->instance, &suggest);
}

// Runtimes that offer the hand profile do not all implement every input in it,
// and one unsupported path throws out the whole suggestion. So the inputs are
// offered up in falling order of usefulness until a set is accepted. Returns
// whether a pinch ended up bound, since without one the hands cannot wake the
// pointer and are better left to the movement gate.
static int suggestHandBindings(XrCtx* ctx, const char* profile, const char* aim,
                               const char* const* clicks, int clickCount,
                               const char* grasp) {
    XrResult res = XR_SUCCESS;
    for (int c = 0; c < clickCount; c++) {
        if (grasp != NULL) {
            res = trySuggestHands(ctx, profile, aim, clicks[c], grasp);
            if (XR_SUCCEEDED(res)) {
                LOGEV("hand bindings accepted for %s (%s and grasp)", profile, clicks[c]);
                return 1;
            }
        }
        res = trySuggestHands(ctx, profile, aim, clicks[c], NULL);
        if (XR_SUCCEEDED(res)) {
            LOGEV("hand bindings accepted for %s (%s)", profile, clicks[c]);
            return 1;
        }
    }
    res = trySuggestHands(ctx, profile, aim, NULL, NULL);
    if (XR_SUCCEEDED(res)) {
        LOGW("only the aim pose bound for %s, so hands cannot click", profile);
        return 0;
    }
    LOGW("hand bindings rejected for %s, even the aim pose alone (%d)", profile, res);
    return 0;
}

int initXrInput(XrCtx* ctx) {
    XrActionSetCreateInfo setInfo = { XR_TYPE_ACTION_SET_CREATE_INFO };
    strncpy(setInfo.actionSetName, "depth3d", XR_MAX_ACTION_SET_NAME_SIZE - 1);
    strncpy(setInfo.localizedActionSetName, "Dreama", XR_MAX_LOCALIZED_ACTION_SET_NAME_SIZE - 1);
    if (!checkXr(xrCreateActionSet(ctx->instance, &setInfo, &ctx->actionSet), "create action set")) {
        return 0;
    }

    ctx->handPaths[HAND_LEFT] = toPath(ctx, "/user/hand/left");
    ctx->handPaths[HAND_RIGHT] = toPath(ctx, "/user/hand/right");

    ctx->aimAction = makeAction(ctx, XR_ACTION_TYPE_POSE_INPUT, "aim", "Pointer");
    ctx->triggerAction = makeAction(ctx, XR_ACTION_TYPE_FLOAT_INPUT, "trigger", "Left click");
    ctx->rightClickAction = makeAction(ctx, XR_ACTION_TYPE_BOOLEAN_INPUT, "rightclick", "Right click");
    ctx->middleClickAction = makeAction(ctx, XR_ACTION_TYPE_BOOLEAN_INPUT, "middleclick", "Middle click");
    ctx->scrollAction = makeAction(ctx, XR_ACTION_TYPE_VECTOR2F_INPUT, "scroll", "Scroll");
    ctx->grabAction = makeAction(ctx, XR_ACTION_TYPE_FLOAT_INPUT, "grab", "Move the screen");
    ctx->toggleAction = makeAction(ctx, XR_ACTION_TYPE_BOOLEAN_INPUT, "pointertoggle", "Pointer on or off");
    // The hands' own, see trySuggestHands
    ctx->handAimAction = makeAction(ctx, XR_ACTION_TYPE_POSE_INPUT, "handaim", "Hand pointer");
    ctx->handPinchAction = makeAction(ctx, XR_ACTION_TYPE_FLOAT_INPUT, "handpinch", "Pinch to click");
    ctx->handGraspAction = makeAction(ctx, XR_ACTION_TYPE_FLOAT_INPUT, "handgrasp",
                                      "Grasp to move the screen");
    // Only for drawing the controller model, which the hands never bind
    ctx->gripAction = makeAction(ctx, XR_ACTION_TYPE_POSE_INPUT, "grip", "Controller");
    ctx->menuAction = makeAction(ctx, XR_ACTION_TYPE_BOOLEAN_INPUT, "menu",
                                 "Start, or with the grip the gamepad switch");
    // Only the host's rumble in gamepad mode drives it
    ctx->hapticAction = makeAction(ctx, XR_ACTION_TYPE_VIBRATION_OUTPUT, "rumble",
                                   "Rumble from the game");
    // Only for posing the hands drawn in place of the controller model
    ctx->triggerTouchAction = makeAction(ctx, XR_ACTION_TYPE_BOOLEAN_INPUT, "triggertouch",
                                         "Finger on the trigger");
    ctx->stickTouchAction = makeAction(ctx, XR_ACTION_TYPE_BOOLEAN_INPUT, "sticktouch",
                                       "Thumb on the stick");
    ctx->lowerTouchAction = makeAction(ctx, XR_ACTION_TYPE_BOOLEAN_INPUT, "lowertouch",
                                       "Thumb on A or X");
    ctx->upperTouchAction = makeAction(ctx, XR_ACTION_TYPE_BOOLEAN_INPUT, "uppertouch",
                                       "Thumb on B or Y");
    ctx->thumbrestTouchAction = makeAction(ctx, XR_ACTION_TYPE_BOOLEAN_INPUT, "thumbresttouch",
                                           "Thumb on the thumb rest");

    if (ctx->aimAction == XR_NULL_HANDLE || ctx->triggerAction == XR_NULL_HANDLE) {
        return 0;
    }

    // The simple controller has no thumbstick or face buttons for the
    // pointer or the pad, so it is offered aim, trigger, grip and the
    // vibration alone
    suggestBindings(ctx, "/interaction_profiles/khr/simple_controller", BIND_FULL, 1, 0);
    suggestBindings(ctx, "/interaction_profiles/oculus/touch_controller", BIND_MENU, 1, 1);
    if (ctx->picoInteraction) {
        // The one extension covers both. Without its own suggestion a Pico Neo 3
        // drops to the simple controller and loses the stick and buttons.
        suggestBindings(ctx, "/interaction_profiles/bytedance/pico4_controller", BIND_MENU, 1, 1);
        suggestBindings(ctx, "/interaction_profiles/bytedance/pico_neo3_controller", BIND_MENU, 1,
                        1);
    }

    // Hands. aim_activate is the spec's own name for pointing at something out
    // of reach and pinching to act on it, which is exactly what the ray does.
    // Gaze is its own top level path rather than a hand, so it needs an action
    // of its own. There is no click on it: whatever the runtime reports as a
    // trigger, usually a pinch, does the clicking.
    if (ctx->eyeGaze) {
        XrActionCreateInfo info = { XR_TYPE_ACTION_CREATE_INFO };
        info.actionType = XR_ACTION_TYPE_POSE_INPUT;
        strncpy(info.actionName, "gaze", XR_MAX_ACTION_NAME_SIZE - 1);
        strncpy(info.localizedActionName, "Gaze pointer",
                XR_MAX_LOCALIZED_ACTION_NAME_SIZE - 1);
        if (checkXr(xrCreateAction(ctx->actionSet, &info, &ctx->gazeAction), "gaze action")) {
            XrActionSuggestedBinding b;
            b.action = ctx->gazeAction;
            b.binding = toPath(ctx, "/user/eyes_ext/input/gaze_ext/pose");

            XrInteractionProfileSuggestedBinding suggest = {
                XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING
            };
            suggest.interactionProfile = toPath(ctx,
                    "/interaction_profiles/ext/eye_gaze_interaction");
            suggest.countSuggestedBindings = 1;
            suggest.suggestedBindings = &b;
            if (XR_FAILED(xrSuggestInteractionProfileBindings(ctx->instance, &suggest))) {
                LOGW("gaze bindings rejected");
                ctx->gazeAction = XR_NULL_HANDLE;
                ctx->eyeGaze = 0;
            }
        }
        else {
            ctx->gazeAction = XR_NULL_HANDLE;
            ctx->eyeGaze = 0;
        }
    }

    // The EXT profile only where the Microsoft one is not offered. The Quest
    // offers both and its pinch was tuned on the Microsoft one, which a
    // runtime is free to drop for the EXT one once both are suggested. The
    // Pico 4 Ultra offers only the EXT one.
    if (ctx->handInteraction && !ctx->msftHandInteraction) {
        // The plain pinch first, the one proven on the Pico 4 Ultra, then
        // aim_activate, the spec's own name for the far pointer pinch.
        // Runtimes vary in which they implement. The aim pose is the one
        // input here without the _ext, and one wrong path refuses the lot.
        static const char* const clicks[] = {
            "input/pinch_ext/value", "input/aim_activate_ext/value"
        };
        const char* profile = "/interaction_profiles/ext/hand_interaction_ext";
        ctx->extHandClick = suggestHandBindings(ctx, profile, "input/aim/pose",
                                                clicks, 2, "input/grasp_ext/value");
        ctx->handClickOk |= ctx->extHandClick;
        ctx->handProfile = toPath(ctx, profile);
        LOGEV("hands on the EXT hand interaction profile, the Microsoft one not offered");
    }
    else if (ctx->handInteraction) {
        LOGEV("hands on the Microsoft hand interaction profile, the EXT one offered too "
              "and left unsuggested");
    }
    else if (ctx->msftHandInteraction) {
        LOGEV("hands on the Microsoft hand interaction profile, the only one offered");
    }
    else if (ctx->handsEnabled) {
        LOGEV("no hand interaction profile offered, hands pinch off the joints if at all");
    }
    // Older runtimes that predate the EXT profile. Same idea, fewer inputs.
    if (ctx->msftHandInteraction) {
        static const char* const clicks[] = { "input/select/value" };
        const char* profile = "/interaction_profiles/microsoft/hand_interaction";
        ctx->msftHandClick = suggestHandBindings(ctx, profile, "input/aim/pose",
                                                 clicks, 1, "input/squeeze/value");
        ctx->handClickOk |= ctx->msftHandClick;
        ctx->msftHandProfile = toPath(ctx, profile);
    }

    XrSessionActionSetsAttachInfo attach = { XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO };
    attach.countActionSets = 1;
    attach.actionSets = &ctx->actionSet;
    if (!checkXr(xrAttachSessionActionSets(ctx->session, &attach), "attach action sets")) {
        return 0;
    }

    for (int h = 0; h < HAND_COUNT; h++) {
        XrActionSpaceCreateInfo spaceInfo = { XR_TYPE_ACTION_SPACE_CREATE_INFO };
        spaceInfo.action = ctx->aimAction;
        spaceInfo.subactionPath = ctx->handPaths[h];
        spaceInfo.poseInActionSpace.orientation.w = 1.0f;
        if (!checkXr(xrCreateActionSpace(ctx->session, &spaceInfo, &ctx->aimSpaces[h]),
                     "create aim space")) {
            return 0;
        }
    }

    // A hand aim that will not make a space only loses the hand profile's ray,
    // and the joints' stands in
    for (int h = 0; h < HAND_COUNT && ctx->handAimAction != XR_NULL_HANDLE; h++) {
        XrActionSpaceCreateInfo spaceInfo = { XR_TYPE_ACTION_SPACE_CREATE_INFO };
        spaceInfo.action = ctx->handAimAction;
        spaceInfo.subactionPath = ctx->handPaths[h];
        spaceInfo.poseInActionSpace.orientation.w = 1.0f;
        if (!checkXr(xrCreateActionSpace(ctx->session, &spaceInfo, &ctx->handAimSpaces[h]),
                     "create hand aim space")) {
            ctx->handAimSpaces[h] = XR_NULL_HANDLE;
        }
    }

    // A grip that will not make a space only loses its model
    for (int h = 0; h < HAND_COUNT && ctx->gripAction != XR_NULL_HANDLE; h++) {
        XrActionSpaceCreateInfo spaceInfo = { XR_TYPE_ACTION_SPACE_CREATE_INFO };
        spaceInfo.action = ctx->gripAction;
        spaceInfo.subactionPath = ctx->handPaths[h];
        spaceInfo.poseInActionSpace.orientation.w = 1.0f;
        if (!checkXr(xrCreateActionSpace(ctx->session, &spaceInfo, &ctx->gripSpaces[h]),
                     "create grip space")) {
            ctx->gripSpaces[h] = XR_NULL_HANDLE;
        }
    }

    if (ctx->gazeAction != XR_NULL_HANDLE) {
        XrActionSpaceCreateInfo spaceInfo = { XR_TYPE_ACTION_SPACE_CREATE_INFO };
        spaceInfo.action = ctx->gazeAction;
        spaceInfo.subactionPath = XR_NULL_PATH;
        spaceInfo.poseInActionSpace.orientation.w = 1.0f;
        if (!checkXr(xrCreateActionSpace(ctx->session, &spaceInfo, &ctx->aimSpaces[SRC_GAZE]),
                     "create gaze space")) {
            ctx->aimSpaces[SRC_GAZE] = XR_NULL_HANDLE;
        }
    }

    ctx->inputReady = 1;
    ctx->pointerOn = 1;
    initJointTracking(ctx);
    refreshInputSource(ctx);
    padRumbleReset(&ctx->rumble);
    LOGI("controller input ready (pico bindings %s, hand pinch %s, menu button %s, "
         "vibration %s)",
         ctx->picoInteraction ? "offered" : "not offered by this runtime",
         ctx->handClickOk ? "bound" : (ctx->jointTracking ? "from joints" : "unavailable"),
         ctx->menuBound ? "bound" : "not bound, so gamepad mode has no Start or switch",
         ctx->hapticBound ? "bound" : "not bound, so gamepad mode has no rumble");
    LOGEV("hand lock: three pinches on one hand, the third within %ld ms of the first, the "
          "third held back from the host", TRIPLE_PINCH_WINDOW_NS / 1000000L);
    return 1;
}

static float actionFloat(XrCtx* ctx, XrAction action, int hand) {
    if (action == XR_NULL_HANDLE) {
        return 0.0f;
    }
    XrActionStateGetInfo get = { XR_TYPE_ACTION_STATE_GET_INFO };
    get.action = action;
    get.subactionPath = hand < 0 ? XR_NULL_PATH : ctx->handPaths[hand];

    XrActionStateFloat state = { XR_TYPE_ACTION_STATE_FLOAT };
    if (XR_FAILED(xrGetActionStateFloat(ctx->session, &get, &state)) || !state.isActive) {
        return 0.0f;
    }
    return state.currentState;
}

static int actionBool(XrCtx* ctx, XrAction action, int hand) {
    if (action == XR_NULL_HANDLE) {
        return 0;
    }
    XrActionStateGetInfo get = { XR_TYPE_ACTION_STATE_GET_INFO };
    get.action = action;
    get.subactionPath = hand < 0 ? XR_NULL_PATH : ctx->handPaths[hand];

    XrActionStateBoolean state = { XR_TYPE_ACTION_STATE_BOOLEAN };
    if (XR_FAILED(xrGetActionStateBoolean(ctx->session, &get, &state)) || !state.isActive) {
        return 0;
    }
    return state.currentState != 0;
}

static XrVector2f actionVec2(XrCtx* ctx, XrAction action, int hand) {
    XrVector2f zero = { 0.0f, 0.0f };
    if (action == XR_NULL_HANDLE) {
        return zero;
    }
    XrActionStateGetInfo get = { XR_TYPE_ACTION_STATE_GET_INFO };
    get.action = action;
    get.subactionPath = hand < 0 ? XR_NULL_PATH : ctx->handPaths[hand];

    XrActionStateVector2f state = { XR_TYPE_ACTION_STATE_VECTOR2F };
    if (XR_FAILED(xrGetActionStateVector2f(ctx->session, &get, &state)) || !state.isActive) {
        return zero;
    }
    return state.currentState;
}

// Whether the runtime is actually driving a pose action on this hand. A
// controller that is off, asleep or gone leaves it inactive.
static int actionPoseActive(XrCtx* ctx, XrAction action, int hand) {
    if (action == XR_NULL_HANDLE) {
        return 0;
    }
    XrActionStateGetInfo get = { XR_TYPE_ACTION_STATE_GET_INFO };
    get.action = action;
    get.subactionPath = ctx->handPaths[hand];

    XrActionStatePose state = { XR_TYPE_ACTION_STATE_POSE };
    return XR_SUCCEEDED(xrGetActionStatePose(ctx->session, &get, &state)) && state.isActive;
}

static int stickPushed(XrVector2f stick) {
    return fabsf(stick.x) > SCROLL_DEADZONE || fabsf(stick.y) > SCROLL_DEADZONE;
}

// Whether a hand is read through the hands' own actions rather than the
// controllers', see trySuggestHands. A hand with nothing on it reads the
// controllers', as it always did.
static int onHandActions(XrCtx* ctx, int h) {
    return h < HAND_COUNT && ctx->profileKind[h] == PROFILE_HANDS;
}

// A controller's trigger, grip, stick click and stick as the pointer reads
// them: as they are, unless the gamepad shortcut chosen is a chord and is
// holding one back or replaying it as a tap. A stick reads centred while its
// click is held back, so pressing it in for the chord cannot scroll. A hand
// gives its pinch and grasp in place of the trigger and grip.
static float seenTrigger(XrCtx* ctx, int h) {
    XrAction action = onHandActions(ctx, h) ? ctx->handPinchAction : ctx->triggerAction;
    return padChordSeen(&ctx->padChord, h == HAND_LEFT ? PAD_PART_LT : PAD_PART_RT,
                        actionFloat(ctx, action, h));
}

static float seenGrip(XrCtx* ctx, int h) {
    XrAction action = onHandActions(ctx, h) ? ctx->handGraspAction : ctx->grabAction;
    return padChordSeen(&ctx->padChord, h == HAND_LEFT ? PAD_PART_LG : PAD_PART_RG,
                        actionFloat(ctx, action, h));
}

static int seenStickClick(XrCtx* ctx, int h) {
    int raw = actionBool(ctx, ctx->toggleAction, h);
    return padChordSeen(&ctx->padChord, h == HAND_LEFT ? PAD_PART_LS : PAD_PART_RS,
                        raw ? 1.0f : 0.0f) > 0.5f;
}

static XrVector2f seenStick(XrCtx* ctx, int h) {
    XrVector2f stick = actionVec2(ctx, ctx->scrollAction, h);
    if (ctx->padChord.held & (h == HAND_LEFT ? PAD_PART_LS : PAD_PART_RS)) {
        stick.x = 0.0f;
        stick.y = 0.0f;
    }
    return stick;
}

// Whether the chord has a stick click of either hand, held back or replayed
static int chordHasStickClick(XrCtx* ctx) {
    return ((ctx->padChord.held | ctx->padChord.replay) & (PAD_PART_LS | PAD_PART_RS)) != 0;
}

// A pointer ray from the joints, for runtimes that track hands but never offer
// a pointer pose. Cast from a shoulder rather than from the hand itself: a ray
// along the finger swings wildly with small movements of the wrist, while one
// through the hand from the shoulder is what the arm is actually aiming and is
// steady enough to hold on a target.
static void buildHandRay(XrCtx* ctx, int hand, const XrPosef* head,
                         const XrHandJointLocationEXT* joints) {
    const XrHandJointLocationEXT* knuckle = &joints[XR_HAND_JOINT_INDEX_PROXIMAL_EXT];
    if (!(knuckle->locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
        ctx->handRayValid[hand] = 0;
        return;
    }

    Vec3 offset = { hand == HAND_RIGHT ? 0.17f : -0.17f, -0.20f, 0.05f };
    Vec3 shoulder = quatRotate(head->orientation, offset);
    shoulder.x += head->position.x;
    shoulder.y += head->position.y;
    shoulder.z += head->position.z;

    Vec3 origin = { knuckle->pose.position.x, knuckle->pose.position.y,
                    knuckle->pose.position.z };
    Vec3 dir = vecSub(origin, shoulder);
    float len = sqrtf(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
    if (len < 0.05f) {
        ctx->handRayValid[hand] = 0;
        return;
    }
    dir = vecNorm(dir);

    // A pose points down its own -Z, so the basis is built around that
    Vec3 worldUp = { 0.0f, 1.0f, 0.0f };
    Vec3 rayZ = { -dir.x, -dir.y, -dir.z };
    Vec3 rayX = vecCross(worldUp, rayZ);
    float side = sqrtf(rayX.x * rayX.x + rayX.y * rayX.y + rayX.z * rayX.z);
    if (side < 0.01f) {
        Vec3 fallback = { 1.0f, 0.0f, 0.0f };
        rayX = vecCross(fallback, rayZ);
    }
    rayX = vecNorm(rayX);
    Vec3 rayY = vecCross(rayZ, rayX);

    ctx->handRay[hand].orientation = quatFromBasis(rayX, rayY, rayZ);
    ctx->handRay[hand].position = knuckle->pose.position;
    ctx->handRayValid[hand] = 1;
}

// How a pose located in the local space is moved into the frame the screen is
// in. Head locked, the screen hangs in the head's frame. Every locate is still
// made against the local space, as it is with the screen in the room, and the
// pose is moved into the head's frame here by undoing the head's own pose,
// rather than asking the runtime for poses relative to the view space: the two
// paths then make exactly the same runtime calls. The pointer went missing
// head locked on the Pico 4 Ultra (#20), and locates relative to the view
// space were the only calls that path made differently. With the head not
// located nothing can be moved into its frame.
typedef struct {
    int toHead;
    int ok;
    XrPosef head;
} FrameXform;

static int intoFrame(const FrameXform* x, XrPosef* p) {
    if (!x->toHead) {
        return 1;
    }
    if (!x->ok) {
        return 0;
    }
    *p = poseInFrame(x->head, *p);
    return 1;
}

// One hand's joints: the ray built out of them, the gap between the thumb and
// index tips and where the pinch is, and the runtime's pinch flag where it
// gives one beside them
static void readJoints(XrCtx* ctx, int hand, const FrameXform* xform, const XrPosef* head,
                       int headValid) {
    ctx->tipsValid[hand] = 0;
    ctx->aimPinch[hand] = 0;
    if (!ctx->jointTracking || ctx->handTrackers[hand] == XR_NULL_HANDLE) {
        ctx->pinchPointValid[hand] = 0;
        ctx->handRayValid[hand] = 0;
        ctx->palmValid[hand] = 0;
        ctx->palmTracked[hand] = 0;
        ctx->palmOpen[hand] = 0;
        ctx->indexTipValid[hand] = 0;
        return;
    }

    XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
    XrHandJointLocationsEXT locations = { XR_TYPE_HAND_JOINT_LOCATIONS_EXT };
    locations.jointCount = XR_HAND_JOINT_COUNT_EXT;
    locations.jointLocations = joints;
    XrHandTrackingAimStateFB aim = { XR_TYPE_HAND_TRACKING_AIM_STATE_FB };
    if (ctx->handAim) {
        locations.next = &aim;
    }

    XrHandJointsLocateInfoEXT locate = { XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT };
    locate.baseSpace = ctx->localSpace;
    locate.time = ctx->predictedDisplayTime;
    int located = XR_SUCCEEDED(ctx->pfnLocateHandJoints(ctx->handTrackers[hand], &locate,
                                                         &locations))
            && locations.isActive;
    if (located && ctx->handAim) {
        ctx->aimPinch[hand] = (aim.status & XR_HAND_TRACKING_AIM_VALID_BIT_FB)
                && (aim.status & XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB);
    }
    // Into the screen's frame, all of them, so the ray and the pinch point
    // come out where the aim poses are
    for (int j = 0; located && j < XR_HAND_JOINT_COUNT_EXT; j++) {
        located = intoFrame(xform, &joints[j].pose);
    }
    if (!located) {
        ctx->pinchPointValid[hand] = 0;
        ctx->handRayValid[hand] = 0;
        ctx->palmValid[hand] = 0;
        ctx->palmTracked[hand] = 0;
        ctx->palmOpen[hand] = 0;
        ctx->indexTipValid[hand] = 0;
        return;
    }

    // depth3d G5b/M3: capture palm pose (per-hand latched VALID vs TRACKED), open-hand check, and index fingertip
    const XrHandJointLocationEXT* palm = &joints[XR_HAND_JOINT_PALM_EXT];
    int palmValid = 0, palmTracked = 0;
    int palmTrackMode = paletteClassifyLocationFlagsForHand(
            &ctx->palette.palmTrackLatch, hand, (uint64_t)palm->locationFlags,
            &palmValid, &palmTracked);
    if (palmTrackMode != PALETTE_TRACK_MODE_NONE) {
        LOGI("depth3d: hand %d palm tracking mode: %s", hand,
             palmTrackMode == PALETTE_TRACK_MODE_TRACKED_BIT
                     ? "TRACKED bits active" : "VALID-only fallback (no TRACKED bits seen yet)");
    }
    if (palmValid) {
        // OpenXR palm joint: -Y points out of the palm, -Z points toward fingers, +X right/left.
        // Convert to palette-palm convention (+Z out of palm, +Y toward fingers) so base normal
        // faces eyes when the user holds their palm toward their face.
        Vec3 pOut = quatRotate(palm->pose.orientation, (Vec3){ 0.0f, -1.0f, 0.0f });
        Vec3 pFing = quatRotate(palm->pose.orientation, (Vec3){ 0.0f, 0.0f, -1.0f });
        Vec3 pX = vecNorm(vecCross(pFing, pOut));
        Vec3 pY = vecCross(pOut, pX);
        ctx->palmPose[hand].position = palm->pose.position;
        ctx->palmPose[hand].orientation = quatFromBasis(pX, pY, pOut);
        ctx->palmValid[hand] = 1;
        ctx->palmTracked[hand] = palmTracked;
        // Open palm: middle & ring tips extended (>= 6.5 cm from palm) and not pinching
        const XrHandJointLocationEXT* midTip = &joints[XR_HAND_JOINT_MIDDLE_TIP_EXT];
        const XrHandJointLocationEXT* ringTip = &joints[XR_HAND_JOINT_RING_TIP_EXT];
        int tipsOk = (midTip->locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)
                && (ringTip->locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT);
        int openHand = 0;
        if (tipsOk) {
            Vec3 pp = { palm->pose.position.x, palm->pose.position.y, palm->pose.position.z };
            Vec3 mp = { midTip->pose.position.x, midTip->pose.position.y, midTip->pose.position.z };
            Vec3 rp = { ringTip->pose.position.x, ringTip->pose.position.y, ringTip->pose.position.z };
            Vec3 dm = vecSub(mp, pp);
            Vec3 dr = vecSub(rp, pp);
            float dMid = sqrtf(vecDot(dm, dm));
            float dRing = sqrtf(vecDot(dr, dr));
            openHand = (dMid >= 0.065f && dRing >= 0.060f && !ctx->aimPinch[hand] && !ctx->pinchDown[hand]) ? 1 : 0;
        }
        ctx->palmOpen[hand] = openHand;
    }
    else {
        ctx->palmValid[hand] = 0;
        ctx->palmTracked[hand] = 0;
        ctx->palmOpen[hand] = 0;
    }

    if (headValid) {
        buildHandRay(ctx, hand, head, joints);
    }
    else {
        // No shoulder to cast from, and last frame's ray is stale
        ctx->handRayValid[hand] = 0;
    }

    const XrHandJointLocationEXT* thumb = &joints[XR_HAND_JOINT_THUMB_TIP_EXT];
    const XrHandJointLocationEXT* index = &joints[XR_HAND_JOINT_INDEX_TIP_EXT];
    if (index->locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) {
        ctx->indexTipPos[hand].x = index->pose.position.x;
        ctx->indexTipPos[hand].y = index->pose.position.y;
        ctx->indexTipPos[hand].z = index->pose.position.z;
        ctx->indexTipValid[hand] = 1;
    }
    else {
        ctx->indexTipValid[hand] = 0;
    }
    if (!(thumb->locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)
            || !(index->locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
        ctx->pinchPointValid[hand] = 0;
        return;
    }

    float dx = thumb->pose.position.x - index->pose.position.x;
    float dy = thumb->pose.position.y - index->pose.position.y;
    float dz = thumb->pose.position.z - index->pose.position.z;
    ctx->tipGap[hand] = sqrtf(dx * dx + dy * dy + dz * dz);
    ctx->tipsValid[hand] = 1;

    // Where the pinch happened, which is what a drag follows
    ctx->pinchPoint[hand].x = (thumb->pose.position.x + index->pose.position.x) * 0.5f;
    ctx->pinchPoint[hand].y = (thumb->pose.position.y + index->pose.position.y) * 0.5f;
    ctx->pinchPoint[hand].z = (thumb->pose.position.z + index->pose.position.z) * 0.5f;
    ctx->pinchPointValid[hand] = 1;
}

// The sliders place the screen, the grab moves it from there. Moving either
// slider is taken as the user asking for the placement back. Says whether it
// reseeded, since a room holding the screen has to know the placement waiting
// behind it has changed.
int updatePlacement(XrCtx* ctx, float distance, float quadWidth, float curvature) {
    ScreenPlacementState ps;
    ps.placementValid = ctx->placementValid;
    ps.sliderSeen = ctx->sliderSeen;
    ps.lastDistance = ctx->lastDistance;
    ps.lastQuadWidth = ctx->lastQuadWidth;
    ps.screenPose = ctx->screenPose;
    ps.screenWidth = ctx->screenWidth;
    ps.screenRadius = ctx->screenRadius;
    ps.poseNeedsCurveMigration = ctx->poseNeedsCurveMigration;
    ps.poseDirty = ctx->poseDirty;
    ps.grabMode = ctx->grabMode;

    float oldW = ctx->screenWidth;
    float oldR = ctx->screenRadius;
    Vec3 origin = { 0.0f, 0.0f, 0.0f };
    Vec3 headRef = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
    int migrated = 0;
    // M1/R1: Palette sessions (LOCAL_FILE & DREAMA_HOST) allow wide bounds & canonical origin;
    // Moonlight keeps strict streaming limits (2..8 m, 30..90 deg, max width 16 m).
    int hasPal = sessionHasPalette(ctx);
    int reseeded = screenUpdatePlacementForMode(&ps, hasPal ? origin : headRef,
                                                distance, quadWidth, curvature,
                                                ctx->cylinderSupported, hasPal,
                                                &migrated);
    ctx->placementValid = ps.placementValid;
    ctx->sliderSeen = ps.sliderSeen;
    ctx->lastDistance = ps.lastDistance;
    ctx->lastQuadWidth = ps.lastQuadWidth;
    ctx->screenPose = ps.screenPose;
    ctx->screenWidth = ps.screenWidth;
    ctx->screenRadius = ps.screenRadius;
    if (reseeded) {
        ctx->screenFaceRef = origin;
    }
    if (reseeded || ctx->screenPlacedDistM < 0.25f) {
        ctx->screenPlacedDistM = reseeded ? distance : screenPlacedDistanceFromOrigin(ctx->screenPose);
    }
    ctx->poseNeedsCurveMigration = ps.poseNeedsCurveMigration;
    ctx->poseDirty = ps.poseDirty;
    ctx->grabMode = ps.grabMode;
    if (migrated) {
        LOGI("depth3d: migrated legacy screen pose (w %.2f -> %.2f m, r %.2f -> %.2f m)",
             oldW, ctx->screenWidth, oldR, ctx->screenRadius);
    }
    return reseeded;
}

// Whether a room has the picture on its wall: one is chosen and the picture
// is not round the viewer. Round the viewer the room is down and the screen is
// the viewer's own again, set from the palette as anywhere else, for after.
static int roomHangsPicture(XrCtx* ctx) {
    return roomEffective(ctx) > 0 && !immersiveActive(ctx);
}

// The palette's 巨幕 preset, the headset's own giant screen: far (SCREEN_GIANT_DIST_M), wide
// (SCREEN_GIANT_FOV_DEG), its centre SCREEN_GIANT_ELEV_DEG above the eye and facing the viewer,
// round the way the screen is now. Off puts back the pose it replaced when nothing has moved the
// screen since; otherwise the previous dimensions, level with the eye, the way it is now
// (screenGiantToggle). A room hangs its own picture, so there it is the dimensions alone, as the
// sliders are.
static void applyScreenGiant(XrCtx* ctx, int on, float fovDeg, float distM, float curve,
                             float nominalW) {
    if (screenInputStopGlide(&ctx->screenCtrl)) {
        ctx->adjustSnap.valid = 0;
    }
    ctx->screenNominalW = nominalW;
    ctx->screenNominalCheckPending = 0;
    float fov = screenClampDistFov(fovDeg);
    float dist = screenClampDist(distM);
    float qCurve = screenQuantizeCurve(curve);
    ctx->panelCurve = qCurve;
    if (!ctx->placementValid || roomHangsPicture(ctx)) {
        // As screenApplyLocalDims does there: the curve is kept, the room's placement is not touched
        ctx->giantSnap.valid = 0;
        return;
    }
    Vec3 head = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
    int faceActive = screenFaceViewerActive(sessionHasPalette(ctx), 0, ctx->screenFaceViewer);
    ctx->screenPose = screenGiantToggle(&ctx->giantSnap, on, ctx->screenPose, &ctx->screenFaceRef,
                                        head, dist, faceActive);
    screenPlacementForLocal(fov, dist, qCurve, ctx->cylinderSupported,
                            &ctx->screenWidth, &ctx->screenRadius);
    ctx->screenPlacedDistM = screenPlacedDistanceFromOrigin(ctx->screenPose);
    screenSetDistStamp(&ctx->screenSetDist, ctx->screenPose, dist);
    ctx->poseDirty = 1;
    LOGEV("depth3d: giant screen preset %s (fov %.1f deg, dist %.2f m)", on ? "on" : "off",
          fov, dist);
}

// Size, distance and curve from the palette's sliders
static void applyLocalScreenDims(XrCtx* ctx, float fovDeg, float distM, float curve,
                                 float nominalW) {
    // A stick adjust's glide still running stops where it is first (the palette's numbers are
    // the ones kept; a palette press during a glide has landed and saved it already, so these
    // numbers were made from the landed screen)
    if (screenInputStopGlide(&ctx->screenCtrl)) {
        ctx->adjustSnap.valid = 0;
    }
    ctx->giantSnap.valid = 0;
    ctx->screenNominalW = nominalW;
    ctx->screenNominalCheckPending = 0;
    ScreenPlacementState ps;
    ps.placementValid = ctx->placementValid;
    ps.sliderSeen = ctx->sliderSeen;
    ps.lastDistance = ctx->lastDistance;
    ps.lastQuadWidth = ctx->lastQuadWidth;
    ps.screenPose = ctx->screenPose;
    ps.screenWidth = ctx->screenWidth;
    ps.screenRadius = ctx->screenRadius;
    ps.poseNeedsCurveMigration = ctx->poseNeedsCurveMigration;
    ps.poseDirty = ctx->poseDirty;
    ps.grabMode = ctx->grabMode;
    Vec3 head = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
    screenApplyLocalDims(&ps, head, fovDeg, distM, curve,
                         ctx->cylinderSupported, roomHangsPicture(ctx), &ctx->panelCurve);
    ctx->screenPose = ps.screenPose;
    ctx->screenWidth = ps.screenWidth;
    ctx->screenRadius = ps.screenRadius;
    if (ps.placementValid && !roomHangsPicture(ctx)) {
        ctx->screenPlacedDistM = screenPlacedDistanceFromOrigin(ctx->screenPose);
        // Put at the palette's distance from the head, so that is where it was put
        screenSetDistStamp(&ctx->screenSetDist, ctx->screenPose, screenClampDist(distM));
    }
    ctx->poseDirty = ps.poseDirty;
}

// Drains all cross-thread local playback / palette requests enqueued via JNI
// onto the render thread so palette, stereo, and screen placement state are
// mutated from a single thread without races.
// Synchronizes canonical persisted passthrough-window coordinates from the live
// LOCAL rect: converts to STAGE whenever STAGE is valid so recentres, out-of-app
// recentres, and reboots keep the window anchored on the physical desk (B1/M2),
// while strictly preserving any saved STAGE rect when STAGE is unavailable this
// session (L1: returns 0 so callers never persist a session-temp LOCAL over STAGE).
static int ptWinSyncCanonicalFromLocal(XrCtx* ctx) {
    int shouldPersist = 0;
    int effectiveStageValid = (ctx->ptWinStageValid && !ctx->ptWinTempLocalActive) ? 1 : 0;
    ctx->ptWinTempLocalActive = ptWinSyncCanonicalAfterLocalChange(
            &ctx->ptWinCanonical, &ctx->ptWin,
            effectiveStageValid, ctx->ptWinLastStageInLocal,
            &shouldPersist);
    return shouldPersist;
}

void applyPendingLocalCmds(XrCtx* ctx, int allowPlacement) {
    if (ctx == NULL || !ctx->localCmdLockReady) {
        return;
    }
    struct LocalPendingCmds cmd;
    pthread_mutex_lock(&ctx->localCmdLock);
    cmd = ctx->localPending;
    memset(&ctx->localPending, 0, sizeof(ctx->localPending));
    if (cmd.hasScreenDims && !allowPlacement) {
        ctx->localPending.hasScreenDims = 1;
        ctx->localPending.screenFovDeg = cmd.screenFovDeg;
        ctx->localPending.screenDistM = cmd.screenDistM;
        ctx->localPending.screenCurve = cmd.screenCurve;
        ctx->localPending.screenNominalW = cmd.screenNominalW;
        ctx->localPending.screenDimsSeq = cmd.screenDimsSeq;
        cmd.hasScreenDims = 0;
    }
    if (cmd.hasScreenGiant && !allowPlacement) {
        ctx->localPending.hasScreenGiant = 1;
        ctx->localPending.screenGiantOn = cmd.screenGiantOn;
        ctx->localPending.giantFovDeg = cmd.giantFovDeg;
        ctx->localPending.giantDistM = cmd.giantDistM;
        ctx->localPending.giantCurve = cmd.giantCurve;
        ctx->localPending.giantNominalW = cmd.giantNominalW;
        ctx->localPending.screenGiantSeq = cmd.screenGiantSeq;
        cmd.hasScreenGiant = 0;
    }
    pthread_mutex_unlock(&ctx->localCmdLock);

    if (cmd.hasHand) {
        paletteSetHand(&ctx->palette, cmd.handRight);
        LOGI("depth3d: palette mounted on %s hand", cmd.handRight ? "right" : "left");
    }
    if (cmd.hasRowMask) {
        ctx->paletteActiveRowMask = cmd.rowMask;
    }
    if (cmd.hasRaiseToShow) {
        paletteSetRaiseToShow(&ctx->palette, cmd.raiseToShow);
        LOGI("depth3d: palette raise-to-show %s", cmd.raiseToShow ? "on" : "off");
    }
    if (cmd.hasDebugPoke) {
        paletteSetDebugPoke(&ctx->palette, cmd.debugPoke);
    }
    if (cmd.hasDebugHandRaise) {
        paletteSetDebugHandRaise(&ctx->palette, cmd.debugHandRaise);
    }
    if (cmd.hasDebugHandPoke) {
        paletteSetDebugHandPoke(&ctx->palette, cmd.debugHandPoke);
    }
    if (paletteMailboxDrain(&cmd.paletteMailbox, &ctx->palette, nowNs())) {
        LOGI("depth3d: palette playback-start raise cooldown applied");
    }
    if (cmd.close) {
        ctx->paletteCloseRequested = 1;
        ctx->paletteBarOpenRequested = 0;
        ctx->paletteSummonRequested = 0;
    }
    if (cmd.summon) {
        ctx->paletteSummonRequested = 1;
        ctx->paletteCloseRequested = 0;
    }
    if (cmd.barOpen) {
        ctx->paletteBarOpenRequested = 1;
        ctx->paletteCloseRequested = 0;
    }
    if (cmd.pinToggle) {
        ctx->palettePinToggleRequested = 1;
    }
    if (cmd.hasPassthroughDim) {
        ctx->passthroughDim = (sessionHasPalette(ctx) && cmd.passthroughDim) ? 1 : 0;
    }
    if (cmd.hasSourceFormat && ctx->stereoSourceFormat != cmd.sourceFormat) {
        ctx->stereoSourceFormat = cmd.sourceFormat;
        if (cmd.sourceFormat != STEREO_SRC_AUTO) {
            ctx->stereoWaiting = 0;
        }
        ctx->warpRedraw = 1;
        LOGEV("depth3d: stereo source format %d", cmd.sourceFormat);
    }
    if (cmd.hasStereoStrength) {
        if (cmd.stereoSeparation >= 0.0f) {
            ctx->panelSeparation = cmd.stereoSeparation;
        }
        if (cmd.stereoConvergence >= 0.0f && cmd.stereoConvergence <= 1.0f) {
            ctx->convergence = cmd.stereoConvergence;
            storeAtomicFloat(&ctx->userConvergenceBits, ctx->convergence, memory_order_relaxed);
            ctx->warpRedraw = 1;
        }
        if (cmd.stereoDepthLocal > 0.0f) {
            ctx->depthLocal = cmd.stereoDepthLocal;
        }
        int depthGaveUp = atomic_load_explicit(&ctx->depthGaveUp, memory_order_relaxed);
        int effectiveOn = cmd.stereoOn;
        if (sessionHasPalette(ctx) && ctx->stereoSourceFormat == STEREO_SRC_AUTO && depthGaveUp) {
            effectiveOn = 0;
        }
        if (sessionHasPalette(ctx) && effectiveOn
                && ctx->stereoSourceFormat == STEREO_SRC_AUTO
                && ctx->stereoMode == DEPTH_MODE_OFF) {
            // Promote to DEPTH_MODE_MODEL lazily on first 3D ON in AUTO mode
            ctx->stereoMode = DEPTH_MODE_MODEL;
        }
        setStereoLive(ctx, effectiveOn, "palette");
        if (ctx->stereoSourceFormat != STEREO_SRC_AUTO) {
            ctx->stereoWaiting = 0;
        }
        ctx->warpRedraw = 1;
    }
    if (cmd.pendingHaptic > PALETTE_HAPTIC_NONE) {
        ctx->palettePendingHaptic = paletteMergeHaptic(ctx->palettePendingHaptic, cmd.pendingHaptic);
    }
    if (cmd.hasNominalW) {
        // Ahead of the placement commands in the batch: theirs, sent later, stand. The saved
        // one, checked against the restored screen before the stick first reads it
        ctx->screenNominalW = cmd.nominalW;
        ctx->screenNominalCheckPending = 1;
    }
    if (cmd.hasPtWinConfig) {
        ctx->ptWinTempLocalActive = 0;
        ctx->ptWinCanonical = cmd.ptWinConfig;
        ptWinClampRect(&ctx->ptWinCanonical);
        if (ctx->ptWinCanonical.frameKind == PT_WIN_FRAME_STAGE) {
            if (ctx->ptWinStageValid) {
                ptWinStageToLocal(&ctx->ptWinCanonical, ctx->ptWinLastStageInLocal, &ctx->ptWin);
            } else {
                // Wait for tickPassthroughWindowPose to locate STAGE on this frame
                // before rendering; never draw raw STAGE coordinates as LOCAL.
                ctx->ptWin = ctx->ptWinCanonical;
                ctx->ptWin.frameKind = PT_WIN_FRAME_LOCAL;
                ctx->ptWin.hasRegion = 0;
            }
        } else {
            ctx->ptWin = ctx->ptWinCanonical;
            if (ctx->ptWinStageValid && ctx->ptWin.hasRegion) {
                ptWinLocalToStage(&ctx->ptWin, ctx->ptWinLastStageInLocal, &ctx->ptWinCanonical);
                ctx->ptWinDirtyOut = 1;
            }
        }
        if (!ctx->ptWinCanonical.enabled && ctx->ptWinEdit.mode != PT_EDIT_OFF) {
            ptWinEditStop(&ctx->ptWinEdit, &ctx->ptWin, 1);
            ptWinSyncCanonicalFromLocal(ctx);
            ctx->ptWinEditEndedCmd = 1;
        }
        ctx->ptWinStateGen++;
        LOGEV("ptwin: config enabled=%d hasRegion=%d frame=%d center=(%.2f,%.2f,%.2f) size=%.2fx%.2f h=%.2f yaw=%.2f",
              ctx->ptWinCanonical.enabled, ctx->ptWinCanonical.hasRegion,
              ctx->ptWinCanonical.frameKind,
              ctx->ptWinCanonical.center.x, ctx->ptWinCanonical.center.y, ctx->ptWinCanonical.center.z,
              ctx->ptWinCanonical.width, ctx->ptWinCanonical.depth, ctx->ptWinCanonical.boxHeight,
              ctx->ptWinCanonical.yaw);
    }
    if (cmd.hasPtWinEnabled) {
        int wantOn = cmd.ptWinEnabledVal ? 1 : 0;
        if (!wantOn && ctx->ptWinEdit.mode != PT_EDIT_OFF) {
            // L3: Turning the toggle OFF mid-edit commits the live edited native rect
            // rather than clobbering it with a stale Java cache (and respects L1 when
            // working in a session-temp LOCAL rect over a preserved STAGE rect).
            ptWinEditStop(&ctx->ptWinEdit, &ctx->ptWin, 1);
            ctx->ptWin.enabled = 0;
            if (ptWinSyncCanonicalFromLocal(ctx)) {
                ctx->ptWinDirtyOut = 1;
            }
            ctx->ptWinEditEndedCmd = 1;
            ctx->ptWinStateGen++;
            LOGEV("ptwin: toggle OFF mid-edit committed live rect (tempLocal=%d)",
                  ctx->ptWinTempLocalActive);
        } else if (!(cmd.ptWinEditCmd == PT_WIN_EDIT_CMD_BEGIN && wantOn && !ctx->ptWin.hasRegion)) {
            if (ctx->ptWinTempLocalActive) {
                // L1: Toggle session-only temp LOCAL rect without touching saved STAGE.
                int prevOn = ctx->ptWin.enabled;
                ctx->ptWin.enabled = wantOn;
                if (prevOn != wantOn) {
                    ctx->ptWinStateGen++;
                }
                LOGEV("ptwin: toggle temp-local enabled=%d (saved STAGE preserved)", wantOn);
            } else {
                int prevOn = ctx->ptWinCanonical.enabled;
                ctx->ptWin.enabled = wantOn;
                ctx->ptWinCanonical.enabled = wantOn;
                if (prevOn != wantOn) {
                    // L3: Persist enabled only once native has actually applied it.
                    ctx->ptWinDirtyOut = 1;
                    ctx->ptWinStateGen++;
                }
                LOGEV("ptwin: toggle enabled=%d (hasRegion=%d)", wantOn, ctx->ptWinCanonical.hasRegion);
            }
        }
    }
    if (cmd.ptWinEditCmd == PT_WIN_EDIT_CMD_BEGIN) {
        if (ctx->alphaBlendSupported && !immersiveActive(ctx)) {
            if (ctx->ptWinCanonical.hasRegion
                    && ctx->ptWinCanonical.frameKind == PT_WIN_FRAME_STAGE
                    && !ctx->ptWin.hasRegion && ctx->ptWinStageValid && !ctx->ptWinTempLocalActive) {
                ptWinStageToLocal(&ctx->ptWinCanonical, ctx->ptWinLastStageInLocal, &ctx->ptWin);
            }
            XrPosef headPose;
            memset(&headPose, 0, sizeof(headPose));
            headPose.orientation.w = 1.0f;
            int headValid = 0;
            if (ctx->headWorldPoseValid) {
                headPose = ctx->headWorldPose;
                headValid = 1;
            } else {
                headPose.position = ctx->headPos;
                headValid = 1;
            }
            int hadRegion = ctx->ptWin.hasRegion;
            ptWinEditBegin(&ctx->ptWinEdit, &ctx->ptWin, headValid, headPose);
            ptWinSyncCanonicalFromLocal(ctx);
            ctx->ptWinStateGen++;
            LOGEV("ptwin: edit begin (hadRegion=%d tempLocal=%d) center=(%.2f,%.2f,%.2f) size=%.2fx%.2f",
                  hadRegion, ctx->ptWinTempLocalActive,
                  ctx->ptWin.center.x, ctx->ptWin.center.y, ctx->ptWin.center.z,
                  ctx->ptWin.width, ctx->ptWin.depth);
        }
    } else if (cmd.ptWinEditCmd == PT_WIN_EDIT_CMD_COMMIT) {
        if (ctx->ptWinEdit.mode != PT_EDIT_OFF) {
            ptWinEditStop(&ctx->ptWinEdit, &ctx->ptWin, 1);
            if (ptWinSyncCanonicalFromLocal(ctx)) {
                ctx->ptWinDirtyOut = 1;
            }
            ctx->ptWinEditEndedCmd = 1;
            ctx->ptWinStateGen++;
            LOGEV("ptwin: edit committed via UI (tempLocal=%d)", ctx->ptWinTempLocalActive);
        }
    } else if (cmd.ptWinEditCmd == PT_WIN_EDIT_CMD_CANCEL) {
        if (ctx->ptWinEdit.mode != PT_EDIT_OFF) {
            ptWinEditStop(&ctx->ptWinEdit, &ctx->ptWin, 0);
            if (ptWinSyncCanonicalFromLocal(ctx)) {
                ctx->ptWinDirtyOut = 1;
            }
            ctx->ptWinEditEndedCmd = 1;
            ctx->ptWinStateGen++;
            LOGEV("ptwin: edit cancelled via UI (restored startRect hasRegion=%d enabled=%d tempLocal=%d)",
                  ctx->ptWin.hasRegion, ctx->ptWin.enabled, ctx->ptWinTempLocalActive);
        }
    }
    if (cmd.hasPtWinCmdSeq) {
        ctx->ptWinAppliedSeq = cmd.ptWinCmdSeq;
    }
    if (allowPlacement && (cmd.hasScreenDims || cmd.hasScreenGiant)) {
        // Both in one batch run in the order they were sent, so the later one's numbers stand
        int giantFirst = cmd.hasScreenDims && cmd.hasScreenGiant
                && screenLocalCmdGiantFirst(cmd.screenDimsSeq, cmd.screenGiantSeq);
        if (cmd.hasScreenGiant && giantFirst) {
            applyScreenGiant(ctx, cmd.screenGiantOn, cmd.giantFovDeg, cmd.giantDistM,
                             cmd.giantCurve, cmd.giantNominalW);
        }
        if (cmd.hasScreenDims) {
            applyLocalScreenDims(ctx, cmd.screenFovDeg, cmd.screenDistM, cmd.screenCurve,
                                 cmd.screenNominalW);
        }
        if (cmd.hasScreenGiant && !giantFirst) {
            applyScreenGiant(ctx, cmd.screenGiantOn, cmd.giantFovDeg, cmd.giantDistM,
                             cmd.giantCurve, cmd.giantNominalW);
        }
    }
    if (cmd.hasSubtitleState && ctx->localMedia) {
        int prevMode = ctx->subtitlePosMode;
        ctx->subtitleVisible = cmd.subtitleVisible ? 1 : 0;
        ctx->subtitleCueId = cmd.subtitleCueId;
        ctx->subtitlePosDeg = cmd.subtitlePosDeg;
        ctx->subtitleCurveMode = cmd.subtitleCurveMode;
        ctx->subtitleCustomCurvePct = cmd.subtitleCustomCurvePct;
        ctx->subtitleFloatAuto = cmd.subtitleFloatAuto ? 1 : 0;
        ctx->subtitleFloatAutoOffset = cmd.subtitleFloatAutoOffset;
        ctx->subtitleFloatFixedSteps = cmd.subtitleFloatFixedSteps;
        ctx->subtitlePosMode = cmd.subtitlePosMode;
        ctx->subtitleTrackActive = cmd.subtitleTrackActive ? 1 : 0;
        if (cmd.subtitleContentFrac > 0.01f) {
            ctx->subtitleContentFrac = cmd.subtitleContentFrac;
        }
        ctx->subtitleReserveFrac = cmd.subtitleReserveFrac >= 0.0f ? cmd.subtitleReserveFrac : 0.0f;
        ctx->subtitleAuthoredTop = cmd.subtitleAuthoredTop ? 1 : 0;
        if (prevMode != ctx->subtitlePosMode) {
            subtitleAvoidanceReset(&ctx->subtitleAvoid);
            overlaySubtitleSlotEaseReset(&ctx->subtitleSlotEase);
        }
        if (cmd.subtitleAnimateDepth) {
            ctx->subtitleDepthAnimFlag = 1;
        }
    }
}

// Unified mutable screen target descriptor so primary (screenId == 0) and every
// Dreama Host extra virtual screen (screenId >= 1) share the exact same grab,
// resize, sphere-drag, stick-adjust, level-settle, and recentre code paths.
typedef struct {
    int screenId;
    XrPosef* pose;
    float* width;
    float* radius;
    float* panelCurve;      // NULL for primary (uses ctx->panelCurve)
    float* nominalW;
    float* placedDistM;
    ScreenSetDist* setDist;
    Vec3* faceRef;
    float hOverW;
    int* poseDirtyFlag;
} ScreenManipTarget;

static float extraScreenHOverW(const XrCtx* ctx, int screenIndex) {
    for (int i = 0; i < XR_MAX_EXTRA_SCREENS; i++) {
        if (ctx->extraScreens[i].active && ctx->extraScreens[i].screenIndex == screenIndex
                && ctx->extraScreens[i].width > 0 && ctx->extraScreens[i].height > 0) {
            return (float)ctx->extraScreens[i].height / (float)ctx->extraScreens[i].width;
        }
    }
    return screenHOverW(ctx);
}

static int hasActiveExtraScreens(const XrCtx* ctx) {
    if (ctx->sessionKind != SESSION_KIND_DREAMA_HOST) {
        return 0;
    }
    for (int i = 0; i < XR_MAX_EXTRA_SCREENS; i++) {
        if (ctx->extraScreens[i].active && ctx->extraScreens[i].screenIndex > 0) {
            return 1;
        }
    }
    return 0;
}

static int resolveScreenTarget(XrCtx* ctx, const XrMultiScreenPlacement* extraLayout,
                               int extraLayoutCount, int screenId, int promoteToPlaced,
                               ScreenManipTarget* out) {
    if (ctx == NULL || out == NULL) {
        return 0;
    }
    if (screenId <= 0 || ctx->sessionKind != SESSION_KIND_DREAMA_HOST) {
        out->screenId = 0;
        out->pose = &ctx->screenPose;
        out->width = &ctx->screenWidth;
        out->radius = &ctx->screenRadius;
        out->panelCurve = NULL;
        out->nominalW = &ctx->screenNominalW;
        out->placedDistM = &ctx->screenPlacedDistM;
        out->setDist = &ctx->screenSetDist;
        out->faceRef = &ctx->screenFaceRef;
        out->hOverW = screenHOverW(ctx);
        out->poseDirtyFlag = &ctx->poseDirty;
        return 1;
    }

    XrMultiScreenOverride* ov = xrMultiScreenStoreFindMut(&ctx->extraPlacements, screenId);
    if ((ov == NULL || !ov->placed) && promoteToPlaced) {
        const XrMultiScreenPlacement* src = NULL;
        if (extraLayout != NULL) {
            for (int i = 0; i < extraLayoutCount; i++) {
                if (extraLayout[i].screenIndex == screenId) {
                    src = &extraLayout[i];
                    break;
                }
            }
        }
        if (src == NULL) {
            return 0;
        }
        XrMultiScreenOverride initOv;
        memset(&initOv, 0, sizeof(initOv));
        initOv.screenIndex = screenId;
        initOv.placed = 1;
        initOv.pose = src->pose;
        initOv.width = src->width;
        initOv.radius = src->radius;
        initOv.panelCurve = effectiveCurvature(ctx);
        initOv.placedDistM = screenPlacedDistanceFromOrigin(src->pose);
        Vec3 head = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
        float d = screenDistanceFrom(src->pose, head);
        float fov = screenFovFromPlacement(src->width, d, src->radius, src->curved);
        initOv.nominalWidthM = screenKeptNominalWidth(0.0f, fov, d);
        initOv.faceRef = head;
        initOv.hasExplicitPitch = 1;
        ov = xrMultiScreenStoreSetPlaced(&ctx->extraPlacements, screenId, &initOv);
    }
    if (ov == NULL || !ov->placed) {
        return 0;
    }

    out->screenId = screenId;
    out->pose = &ov->pose;
    out->width = &ov->width;
    out->radius = &ov->radius;
    out->panelCurve = &ov->panelCurve;
    out->nominalW = &ov->nominalWidthM;
    out->placedDistM = &ov->placedDistM;
    out->setDist = &ov->setDist;
    out->faceRef = &ov->faceRef;
    out->hOverW = extraScreenHOverW(ctx, screenId);
    out->poseDirtyFlag = &ctx->extraPosesDirty;
    return 1;
}

// Recentring is the user saying where forward is. The screen comes round to
// straight ahead of the new forward, and how far away, how big and how curved
// it is stay as they were set. A room hangs its own picture on its wall, so
// there it is the placement waiting behind the room that comes round.
void recentreScreen(XrCtx* ctx) {
    // A drag, or the ease square after one, lands first: the recentre keeps
    // the roll and tilt it is handed, and the ease could not finish on a pose
    // something else set
    Vec3 headNow = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
    ScreenManipTarget activeT;
    if (resolveScreenTarget(ctx, NULL, 0, ctx->activeScreenId, 0, &activeT)) {
        screenLevelSnap(&ctx->screenLevel, activeT.pose, headNow);
    }
    else {
        ctx->screenLevel.active = 0;
    }
    ctx->grabMode = GRAB_NONE;
    ctx->activeScreenId = 0;
    // A stick adjust gliding to rest stops where it is (it places along the old forward), and
    // is saved there on the next input frame (adjustSavedInPlace)
    if (screenInputStopGlideSaveNext(&ctx->screenCtrl)) {
        ctx->adjustSnap.valid = 0;
    }
    subtitleAvoidanceReset(&ctx->subtitleAvoid);
    ctx->subtitleBelowDanmakuAvoiding = 0;
    overlaySubtitleSlotEaseReset(&ctx->subtitleSlotEase);
    if (!ctx->placementValid) {
        // Nothing placed yet, and the first frame places it ahead anyway
        LOGI("recentred before the screen was placed");
        return;
    }
    int inRoom = ctx->roomHoldingScreen;
    XrPosef* pose = inRoom ? &ctx->savedScreenPose : &ctx->screenPose;
    XrPosef was = *pose;
    // A1/A2: G2 auto-facing applies to local playback outside rooms only; PC streaming and
    // setting OFF run exact pre-G2 poseRecentred(was).
    int faceActive = screenFaceViewerActive(sessionHasPalette(ctx),
                                            inRoom || roomHangsPicture(ctx),
                                            ctx->screenFaceViewer);
    *pose = screenRecentrePoseFrom(was, faceActive, ctx->screenFaceRef);
    ctx->screenFaceRef = screenPlacementOrigin();
    if (ctx->sessionKind == SESSION_KIND_DREAMA_HOST
            && xrMultiScreenStorePlacedCount(&ctx->extraPlacements) > 0) {
        xrMultiScreenRecentrePlaced(&ctx->extraPlacements, was, faceActive);
        ctx->extraPosesDirty = 1;
        ctx->arrangeDirty = 1;
    }
    if (inRoom) {
        // Written when the room hands it back, since what is saved from a
        // room's frames is the wall's placement rather than the user's
        ctx->recentredInRoom = 1;
    }
    else {
        ctx->screenPlacedDistM = screenPlacedDistanceFromOrigin(ctx->screenPose);
        ctx->poseDirty = 1;
        if (hasActiveExtraScreens(ctx)) {
            ctx->arrangeDirty = 1;
        }
    }
    ctx->danmaku.surroundReanchorPending = 1;
    if (ctx->dmZoneDrag.isSurroundDrag) {
        danmakuZoneDragReset(&ctx->dmZoneDrag);
    }
    if (ctx->danmaku.surroundManual) {
        ctx->danmaku.surroundManual = 0;
        ctx->danmaku.surroundAzOffsetDeg = 0.0f;
        ctx->danmaku.surroundElevDeg = OVERLAY_SURROUND_DEFAULT_CENTER_DEG;
        ctx->danmaku.surroundRadiusM = OVERLAY_SURROUND_RADIUS_MAX_M;
        ctx->dmSurroundResetOut = 1;
    }
    Vec3 back = { 0.0f, 0.0f, 1.0f };
    Vec3 fwd = quatRotate(was.orientation, back);
    XrVector3f p = pose->position;
    LOGEV("recentred%s: screen from %.2f %.2f %.2f, turned %.1f deg, to %.2f %.2f %.2f;"
          " kept distance %.2f m, width %.2f m, radius %.2f m, curve %.2f, head lock %d",
          inRoom ? " behind the room" : "", was.position.x, was.position.y, was.position.z,
          atan2f(fwd.x, fwd.z) * 180.0f / (float)M_PI, p.x, p.y, p.z,
          sqrtf(p.x * p.x + p.y * p.y + p.z * p.z),
          inRoom ? ctx->savedScreenWidth : ctx->screenWidth,
          inRoom ? ctx->savedScreenRadius : ctx->screenRadius, effectiveCurvature(ctx),
          ctx->headLockedPref);
}

// A move or sphere drag let go, from the head where it is now (screenGrabMoveFinish)
static void grabMoveFinished(XrCtx* ctx) {
    ScreenManipTarget t;
    if (!resolveScreenTarget(ctx, NULL, 0, ctx->activeScreenId, 0, &t)) {
        return;
    }
    Vec3 head = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
    screenGrabMoveFinish(*t.pose, head, t.placedDistM, t.setDist);
    if (sessionHasPalette(ctx) && *t.nominalW > 0.0f && ctx->grabMode == GRAB_MOVE
            && roomEffective(ctx) <= 0 && !immersiveActive(ctx)) {
        // Moved, the screen keeps its width and the distance changed under it: W checked
        // against the screen where it was let go (a 巨幕 W of 50 m pulled in to 0.6 m at
        // 110 deg and moved out to 1.0 m shows 81 deg; pushed to 1.05 m it went to 110 deg)
        int curved = effectiveCurvature(ctx) > SCREEN_CURVE_EPS && ctx->cylinderSupported;
        *t.nominalW = screenNominalWidthAfterMove(*t.nominalW, *t.pose,
                                                  head, *t.width,
                                                  *t.radius, curved);
        if (t.screenId == 0) {
            ctx->screenNominalCheckPending = 0;
        }
    }
}

// Handed back only when a grab ends, so preferences are written once per move
// rather than every frame of it
static void writeInputPose(XrCtx* ctx, float* out) {
    out[IN_BAR_SCREEN] = (float)ctx->barScreenShown;
    out[IN_BAR_STATE] = (float)ctx->barStateShown;
    if (ctx->extraPosesDirty) {
        ctx->extraPosesDirty = 0;
        out[IN_EXTRA_POSE_DIRTY] = 1.0f;
    }
    if (ctx->poseDirty) {
        ctx->poseDirty = 0;
        if (hasActiveExtraScreens(ctx)) {
            ctx->arrangeDirty = 1;
        }
        // Where a settle still running after a release lands, not the frame of it this is: a video
        // switch or a restart before it lands keeps the pose it was going to (and when it lands it
        // is saved again, the same)
        Vec3 head = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
        XrPosef saved = (ctx->activeScreenId == 0)
                ? screenLevelLandedPose(&ctx->screenLevel, ctx->screenPose, head)
                : ctx->screenPose;
        out[IN_POSE_DIRTY] = 1.0f;
        out[IN_POSE + 0] = saved.position.x;
        out[IN_POSE + 1] = saved.position.y;
        out[IN_POSE + 2] = saved.position.z;
        out[IN_POSE + 3] = saved.orientation.x;
        out[IN_POSE + 4] = saved.orientation.y;
        out[IN_POSE + 5] = saved.orientation.z;
        out[IN_POSE + 6] = saved.orientation.w;
        out[IN_POSE + 7] = ctx->screenWidth;
        out[IN_POSE + 8] = ctx->screenRadius;
        out[IN_POSE + 9] = ctx->panelCurve;
        // The nominal width goes with the pose (0: none set yet, which Java does not write)
        out[IN_ADJUST_NOMINAL_W_MM] = roundf(ctx->screenNominalW * 1000.0f);
        out[IN_POSE_FACE_REF + 0] = ctx->screenFaceRef.x;
        out[IN_POSE_FACE_REF + 1] = ctx->screenFaceRef.y;
        out[IN_POSE_FACE_REF + 2] = ctx->screenFaceRef.z;
        // The near-screen state the placement is in and the distance it reads, as xr_layers.c and
        // the danmaku read them, so it comes back in the same state (and Kotlin starts in it)
        float setDistM = screenSetDistRead(screenSetDistInForce(ctx), saved);
        overlaySurroundNearSave(ctx->danmaku.screenNear, ctx->danmaku.screenNearSeeded, setDistM,
                                &out[IN_POSE_NEAR]);
    }
    if (ctx->arrangeDirty) {
        ctx->arrangeDirty = 0;
        out[IN_ARRANGE_DIRTY] = 1.0f;
    }
}

// How far along the half diagonal to the held corner a point on the picture
// is, as it stood when the grab began: 0 at the centre, 1 on the corner.
// Measured from the centre, since that is what holds. The half diagonal is the
// held corner's own position, so projecting onto it keeps that corner under
// the ray. Measuring from the far corner along the whole diagonal, as this did
// when that corner was the anchor, would leave the bracket creeping out at half
// the speed of the hand.
static float diagonalReachAt(XrCtx* ctx, float px, float py) {
    float halfX = -ctx->grabOppX;
    float halfY = -ctx->grabOppY;
    float halfLen = halfX * halfX + halfY * halfY;
    return halfLen > 0.0f ? (px * halfX + py * halfY) / halfLen : 1.0f;
}

static float diagonalReach(XrCtx* ctx, float u, float v) {
    return diagonalReachAt(ctx, (u - 0.5f) * ctx->grabWidth, (0.5f - v) * ctx->grabHeight);
}

// Gaze clicks with a pinch, so the source that pointed says nothing about
// which hand pressed. This is that hand: the one pinching now, right first.
static int pinchingHand(XrCtx* ctx) {
    if (ctx->triggerEdge[HAND_RIGHT]) {
        return HAND_RIGHT;
    }
    if (ctx->triggerEdge[HAND_LEFT]) {
        return HAND_LEFT;
    }
    if (ctx->triggerDown[HAND_RIGHT]) {
        return HAND_RIGHT;
    }
    if (ctx->triggerDown[HAND_LEFT]) {
        return HAND_LEFT;
    }
    return -1;
}

// Whether the joints are still giving a pinch to follow. Where the runtime
// says what a pinch is, the pinch is whatever it says, and the joints only
// give the point.
static int pinchTracked(XrCtx* ctx, int hand) {
    if (hand < 0 || hand >= HAND_COUNT || !ctx->pinchPointValid[hand]) {
        return 0;
    }
    if (ctx->pinchSrc[hand] != PINCH_SRC_JOINTS) {
        return ctx->triggerDown[hand];
    }
    return ctx->pinchDown[hand];
}

// Where the hand carrying a drag is: the pinch itself, since that is the part
// the user feels moving, and the aim only where the joints give no pinch
static Vec3 gazeHandPos(XrCtx* ctx, const XrPosef* aims, int hand) {
    if (pinchTracked(ctx, hand)) {
        return ctx->pinchPoint[hand];
    }
    Vec3 p = { aims[hand].position.x, aims[hand].position.y, aims[hand].position.z };
    return p;
}

// The eyes chose the target, the hand that pinched moves it. Hands back that
// hand, with where it started and how much the target is geared up by, or -1
// if nothing is pinching.
static int gazeDragHand(XrCtx* ctx, const XrPosef* aims, const int* valid, Vec3 target,
                        Vec3* outStart, float* outScale) {
    int hand = pinchingHand(ctx);
    if (hand < 0 || (!valid[hand] && !pinchTracked(ctx, hand))) {
        return -1;
    }
    Vec3 handPos = gazeHandPos(ctx, aims, hand);
    Vec3 head = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
    *outStart = handPos;
    *outScale = dragScale(head, target, handPos);
    return hand;
}

// How far the hand carrying a drag the eyes started has taken it, eased in
// from the pinch and held while the head turns
static Vec3 gazeDragCarry(XrCtx* ctx, DragRamp* ramp, Vec3 travel, int64_t nowNs) {
    int held = 0;
    Vec3 carry = dragRampStep(ramp, travel, ctx->headTurnRate, nowNs, &held);
    if (held && !ctx->dragHeldByHead) {
        LOGI("drag held, head turning %.0f deg/s", ctx->headTurnRate);
    }
    ctx->dragHeldByHead = held;
    return carry;
}

// A move just picked a screen up: palette sessions outside a room square it
// up to the head from here on with no roll; PC streaming keeps main's drag
static void startScreenLevel(XrCtx* ctx) {
    int mode = screenDragOrientMode(sessionHasPalette(ctx), roomHangsPicture(ctx),
                                    ctx->screenFaceViewer);
    if (mode == SCREEN_DRAG_HOLD) {
        ctx->screenLevel.active = 0;
        return;
    }
    ScreenManipTarget t;
    if (!resolveScreenTarget(ctx, NULL, 0, ctx->activeScreenId, 0, &t)) {
        ctx->screenLevel.active = 0;
        return;
    }
    Vec3 head = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
    screenLevelBegin(&ctx->screenLevel, mode, *t.pose, ctx->grabAim.orientation, head,
                     ctx->lastInputNs);
}

// Move and resize both work off the handle the ray was over when the grip
// closed (or trigger on an off-picture handle). Generalised to activeScreenId
// (0 = primary, >= 1 = Dreama Host extra screen) so every screen shares one path.
static void applyGrab(XrCtx* ctx, XrPosef* aims, const int* valid, const float* grab, int hand,
                      int hover, int hoverScreen, int corner, int offPicture,
                      const XrMultiScreenPlacement* extraLayout, int extraLayoutCount,
                      float height, int curved) {
    for (int h = 0; h < HAND_COUNT; h++) {
        int wasDown = ctx->grabDown[h];
        ctx->grabDown[h] = grab[h] > (wasDown ? PRESS_OFF : PRESS_ON);
        ctx->gripEdge[h] = ctx->grabDown[h] && !wasDown;
    }

    // Mutual exclusion: GRAB_SPHERE and local screen adjustment own the screen,
    // so applyGrab must never start a bar/corner grab while either is active.
    if (!screenAllowExternalGrab(ctx->grabMode, &ctx->screenCtrl)) {
        return;
    }

    if (ctx->grabMode != GRAB_NONE) {
        int stillHeld = ctx->grabByTrigger ? ctx->triggerDown[ctx->grabHand]
                                           : ctx->grabDown[ctx->grabHand];
        // A grab the eyes started is carried by the pinch, which the joints
        // keep reporting where the hand's own ray has dropped out
        int stillThere = valid[ctx->grabHand]
                || (ctx->grabByGaze && pinchTracked(ctx, ctx->grabHand));
        if (!stillHeld || !stillThere) {
            ScreenManipTarget relT;
            int hasRelT = resolveScreenTarget(ctx, extraLayout, extraLayoutCount,
                                              ctx->activeScreenId, 0, &relT);
            // M1/T1: Refresh placed distance from origin on move-bar release
            if (ctx->grabMode == GRAB_MOVE || ctx->grabMode == GRAB_SPHERE) {
                grabMoveFinished(ctx);
                // Whatever is left of the ease square finishes after the
                // release, toward the head where it is now
                Vec3 headNow = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
                if (hasRelT) {
                    screenLevelRelease(&ctx->screenLevel, *relT.pose, headNow);
                }
            }
            // Persist where it ended up, not every frame of the drag
            ctx->grabMode = GRAB_NONE;
            ctx->grabByGaze = 0;
            if (hasRelT) {
                *relT.poseDirtyFlag = 1;
                if (hasActiveExtraScreens(ctx)) {
                    ctx->arrangeDirty = 1;
                }
            }
            return;
        }
    }

    if (ctx->grabMode == GRAB_NONE) {
        // Nothing to pick up with the picture round the viewer: the panel the
        // bar hangs from is not drawn, and moving it would only move the bar
        if (immersiveActive(ctx)) {
            return;
        }
        // A 3d room holds the picture on its wall and forces the pose every
        // frame, so a move could only fight it and the bar is not drawn there.
        // A room that lets its picture be resized has corners, and those set
        // how much of the room's screen the picture fills; in any other room
        // the corners are not even hovered.
        int roomStyle = roomPlaced(ctx);
        if (roomStyle > 0 && (hover != HOVER_CORNER || !roomResizable(roomStyle))) {
            return;
        }
        if (hand < 0 || (hover != HOVER_BAR && hover != HOVER_CORNER)) {
            return;
        }

        // Apps disagree about which button grabs, so both do. The trigger only
        // counts where the handle hangs outside the picture, since inside it is
        // a left click and the bottom corners of a desktop are worth clicking.
        int byGrip = ctx->gripEdge[hand];
        int byTrigger = ctx->triggerEdge[hand] && offPicture;
        if (!byGrip && !byTrigger) {
            return;
        }

        int targetId = (ctx->sessionKind == SESSION_KIND_DREAMA_HOST && hoverScreen > 0
                && roomStyle <= 0) ? hoverScreen : 0;
        // Snap any still-settling ease square on a previously moved screen before switching.
        if (ctx->screenLevel.active && ctx->activeScreenId != targetId) {
            ScreenManipTarget prevT;
            if (resolveScreenTarget(ctx, extraLayout, extraLayoutCount,
                                    ctx->activeScreenId, 0, &prevT)) {
                Vec3 headNow = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
                screenLevelSnap(&ctx->screenLevel, prevT.pose, headNow);
                *prevT.poseDirtyFlag = 1;
            }
        }

        // For an extra screen, look up its current geometry before promoting so
        // gaze-grab ray validation fails cleanly without detaching it.
        XrPosef curPose = ctx->screenPose;
        float curW = ctx->screenWidth;
        float curH = height;
        float curR = ctx->screenRadius;
        int curCurved = curved;
        if (targetId > 0) {
            const XrMultiScreenPlacement* pl = NULL;
            for (int i = 0; i < extraLayoutCount; i++) {
                if (extraLayout[i].screenIndex == targetId) {
                    pl = &extraLayout[i];
                    break;
                }
            }
            if (pl == NULL) {
                return;
            }
            curPose = pl->pose;
            curW = pl->width;
            curH = pl->height;
            curR = pl->radius;
            curCurved = pl->curved;
        }

        ctx->grabByTrigger = !byGrip;

        // Eyes pick the handle up, a hand carries it. Run off the eye ray the
        // picture would follow wherever the user looked next.
        int mover = hand;
        ctx->grabByGaze = hand == SRC_GAZE;
        if (ctx->grabByGaze) {
            float gu, gv;
            if (!screenPick(aims[hand], curPose, curW, curH, curR, curCurved, &gu, &gv)) {
                ctx->grabByGaze = 0;
                return;
            }
            Vec3 target = screenPoint(gu, gv, curPose, curW, curH, curR, curCurved);
            mover = gazeDragHand(ctx, aims, valid, target, &ctx->grabHandStart,
                                 &ctx->grabScale);
            if (mover < 0) {
                ctx->grabByGaze = 0;
                return;
            }
            dragRampStart(&ctx->grabRamp, ctx->lastInputNs);
            LOGI("gaze grab: %s screen %d by hand %d, scale %.2f",
                 hover == HOVER_BAR ? "move" : "resize", targetId, mover, ctx->grabScale);
        }

        // For corner resize, ensure ray hits the target plane before promoting to placed.
        float cornerU = 0.0f, cornerV = 0.0f;
        if (hover == HOVER_CORNER
                && !screenPick(aims[hand], curPose, curW, curH, curR, curCurved,
                               &cornerU, &cornerV)) {
            ctx->grabByGaze = 0;
            return;
        }

        ScreenManipTarget t;
        if (!resolveScreenTarget(ctx, extraLayout, extraLayoutCount, targetId, 1, &t)) {
            ctx->grabByGaze = 0;
            return;
        }
        ctx->activeScreenId = targetId;

        if (hover == HOVER_CORNER) {
            // A resize holds the pose it picked up, so an ease square still
            // running from the last move lands now rather than stopping
            // part way for good
            Vec3 headNow = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
            screenLevelSnap(&ctx->screenLevel, t.pose, headNow);
        }
        ctx->grabHand = mover;
        ctx->grabAim = aims[mover];
        ctx->grabScreen = *t.pose;
        ctx->grabWidth = *t.width;
        ctx->grabHeight = *t.width * t.hOverW;
        ctx->grabRadius = *t.radius;
        ctx->grabHeadPos.x = ctx->headPos.x;
        ctx->grabHeadPos.y = ctx->headPos.y;
        ctx->grabHeadPos.z = ctx->headPos.z;

        if (hover == HOVER_BAR) {
            ctx->grabMode = GRAB_MOVE;
            ctx->grabPitch = screenPosePitch(t.pose->orientation);
            ctx->grabRoll = screenPoseRoll(t.pose->orientation);
            startScreenLevel(ctx);
            return;
        }

        // The centre is the anchor, and the drag runs along the half diagonal
        // out to the corner being held
        int right = (corner == 1 || corner == 3);
        int bottom = (corner >= 2);
        ctx->grabOppX = (right ? -0.5f : 0.5f) * ctx->grabWidth;
        ctx->grabOppY = (bottom ? 0.5f : -0.5f) * ctx->grabHeight;
        // A room's drag is measured from where the ray met that diagonal now.
        // A hand carrying it starts from the corner itself.
        ctx->grabRoomPercent = (targetId == 0 && roomStyle > 0)
                ? roomScreenPercent(ctx, roomStyle) : 0;
        ctx->grabRoomReach = ctx->grabByGaze ? 1.0f : diagonalReach(ctx, cornerU, cornerV);
        ctx->grabMode = GRAB_RESIZE;
        return;
    }

    ScreenManipTarget t;
    if (!resolveScreenTarget(ctx, extraLayout, extraLayoutCount, ctx->activeScreenId, 0, &t)) {
        ctx->grabMode = GRAB_NONE;
        ctx->grabByGaze = 0;
        ctx->activeScreenId = 0;
        return;
    }

    int h = ctx->grabHand;
    if (ctx->grabMode == GRAB_MOVE) {
        Vec3 carry = { 0.0f, 0.0f, 0.0f };
        if (ctx->grabByGaze) {
            // Nothing to attach to, since the eyes did the pointing. The
            // picture slides by however far the hand has carried it.
            Vec3 travel = vecSub(gazeHandPos(ctx, aims, h), ctx->grabHandStart);
            carry = gazeDragCarry(ctx, &ctx->grabRamp, travel, ctx->lastInputNs);
        }
        // Palette sessions square the screen up to the live head with no roll
        // (pitched at it too with "屏幕朝向我" on); PC streaming keeps main's
        // drag, grabPitch and grabRoll held verbatim
        Vec3 headNow = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
        if (ctx->screenLevel.active && !ctx->screenLevel.released) {
            screenGrabMoveStepLevel(&ctx->screenLevel, ctx->grabByGaze, ctx->grabScreen,
                                    ctx->grabAim, aims[h], carry, ctx->grabScale, headNow,
                                    ctx->lastInputNs, t.pose, t.placedDistM);
            *t.faceRef = screenFaceRefAfterDrag(&ctx->screenLevel, *t.faceRef, headNow);
        }
        else {
            screenGrabMoveStep(ctx->grabByGaze, ctx->grabScreen, ctx->grabAim, aims[h],
                               carry, ctx->grabScale, headNow,
                               ctx->grabPitch, ctx->grabRoll,
                               t.pose, t.placedDistM);
        }
        return;
    }

    // Resize. Everything is measured against the pose the grab started from,
    // so growing the screen cannot feed back into where the ray lands on it.
    float reach;
    if (ctx->grabByGaze) {
        // The hand runs the corner out from where it was, along the screen's
        // own axes, rather than a ray landing on the plane
        Vec3 travel = vecSub(gazeHandPos(ctx, aims, h), ctx->grabHandStart);
        Vec3 carry = gazeDragCarry(ctx, &ctx->grabRamp, travel, ctx->lastInputNs);
        Vec3 xAxis = { 1.0f, 0.0f, 0.0f };
        Vec3 yAxis = { 0.0f, 1.0f, 0.0f };
        Vec3 right = quatRotate(ctx->grabScreen.orientation, xAxis);
        Vec3 up = quatRotate(ctx->grabScreen.orientation, yAxis);
        reach = diagonalReachAt(ctx, -ctx->grabOppX + vecDot(carry, right) * ctx->grabScale,
                                -ctx->grabOppY + vecDot(carry, up) * ctx->grabScale);
    }
    else {
        float u, v;
        if (!screenPick(aims[h], ctx->grabScreen, ctx->grabWidth, ctx->grabHeight,
                           ctx->grabRadius, curved, &u, &v)) {
            return;
        }
        reach = diagonalReach(ctx, u, v);
    }
    float scale = reach < 0.05f ? 0.05f : reach;

    int roomStyle = roomPlaced(ctx);
    if (t.screenId == 0 && roomStyle > 0) {
        int percent = roomResizePercent(ctx->grabRoomPercent, ctx->grabRoomReach, reach);
        if (percent != ctx->roomScreen[roomStyle]) {
            ctx->roomScreen[roomStyle] = percent;
            ctx->roomScreenUnsaved = roomStyle;
        }
        applyRoomPlacement(ctx, roomStyle, screenHOverW(ctx), 0);
        return;
    }

    float d = screenDistanceFrom(ctx->grabScreen, ctx->grabHeadPos);
    float curve = effectiveCurvature(ctx);
    float startFov = screenFovFromPlacement(ctx->grabWidth, d, ctx->grabRadius, curved);
    float targetFlatW = screenFlatWidth(startFov, d) * scale;
    float targetFov = screenFovFromFlatWidth(targetFlatW, d);
    if (sessionHasPalette(ctx)) {
        // R1: Palette-session corner resize stays within 30..90 deg (never jumps if starting outside 30..90)
        float clampedFov = screenClampLocalSizeTarget(startFov, targetFov);
        screenPlacementForLocal(clampedFov, d, curve, ctx->cylinderSupported,
                                t.width, t.radius);
        if (t.panelCurve != NULL) {
            *t.panelCurve = curve;
        }
        *t.nominalW = screenKeptNominalWidth(0.0f, clampedFov, d);
        if (t.screenId == 0) {
            ctx->screenNominalCheckPending = 0;
            ctx->resizeSavePending = 1;
            ctx->resizeFovDeg = screenClampDistFov(clampedFov);
            ctx->resizeDistM = screenClampDist(d);
            ctx->resizeNominalW = ctx->screenNominalW;
        }
    }
    else {
        // R1: PC streaming corner resize matches main strictly (30..90 deg, max width 16 m)
        screenPlacementForFov(targetFov, d, curve, ctx->cylinderSupported,
                              t.width, t.radius);
    }

    // The centre stays where it was, so the screen grows evenly about the spot
    // it was placed on rather than walking off towards one corner
    t.pose->position = ctx->grabScreen.position;
    t.pose->orientation = ctx->grabScreen.orientation;
}

// The press was meant for the thing that is open, not for the host behind it.
// Gaze has no button of its own, so swallowing a gaze press means swallowing
// the pinch that stood in for it.
static void swallowTrigger(XrCtx* ctx, int src) {
    if (src < 0 || src >= SRC_COUNT) {
        return;
    }
    ctx->triggerSwallowed[src] = 1;
    if (src == SRC_GAZE) {
        for (int h = 0; h < HAND_COUNT; h++) {
            if (ctx->triggerDown[h]) {
                ctx->triggerSwallowed[h] = 1;
            }
        }
    }
}

// The local bar's scale as the layers draw it: round the viewer against the
// panel it hangs from there, not the flat screen it will go back to after
static float localBarScale(const XrCtx* ctx) {
    if (immersiveActive(ctx)) {
        return screenTransportScaleForDistance(immersiveUiPanelWidthM(ctx),
                                               immersiveUiDistM(ctx));
    }
    return screenTransportScaleForDistance(ctx->screenWidth, ctx->screenPlacedDistM);
}

// Whether a hover is one of the pieces hung against the furniture's frame
// rather than the picture itself
static int onFurniture(int hover) {
    return hover == HOVER_BAR || hover == HOVER_ENVBUTTON || hover == HOVER_COGBUTTON
            || hover == HOVER_KBBUTTON || hover == HOVER_EXITBUTTON
            || hover == HOVER_STEREOBUTTON || hover == HOVER_RAYBUTTON
            || hover == HOVER_AIMBUTTON || hover == HOVER_PADBUTTON;
}

// Where the ray lands on furniture rather than on the picture. The grid and the
// panels have planes of their own, and the bar and its buttons sit on the bar's
// frame under the picture. Everything else sits on the screen.
static Vec3 furniturePoint(XrCtx* ctx, int hover, float u, float v, XrPosef screenPose,
                           float height, float radius, int curved, const BarFrame* bar) {
    if (onFurniture(hover)) {
        return screenPoint(u, v, bar->pose, bar->width, bar->height, bar->radius, bar->curved);
    }
    if (hover == HOVER_PICKER) {
        float pickW, pickH;
        XrPosef pose = pickerPose(ctx, &pickW, &pickH);
        return screenPoint(u, v, pose, pickW, pickH, 0.0f, 0);
    }
    if (hover == HOVER_COGPANEL) {
        return screenPoint(u, v, ctx->cogPose, ctx->cogW, ctx->cogH, 0.0f, 0);
    }
    if (hover == HOVER_KBPANEL) {
        return screenPoint(u, v, ctx->kbPose, ctx->kbW, ctx->kbH, 0.0f, 0);
    }
    if (hover == HOVER_EXITPROMPT) {
        return screenPoint(u, v, ctx->exitPose, ctx->exitW, ctx->exitH, 0.0f, 0);
    }
    if (hover == HOVER_REPORT) {
        return screenPoint(u, v, ctx->reportPose, ctx->reportW, ctx->reportH, 0.0f, 0);
    }
    if (hover == HOVER_HINT) {
        return screenPoint(u, v, ctx->hintPose, ctx->hintW, ctx->hintH, 0.0f, 0);
    }
    if (hover == HOVER_PALETTE || hover == HOVER_PALETTE_DEADZONE) {
        return screenPoint(u, v, ctx->palettePose.pose,
                           paletteWidthM(&ctx->palette), paletteHeightM(&ctx->palette), 0.0f, 0);
    }
    if (hover == HOVER_DANMAKU_ZONE) {
        return ctx->dmZoneHitWorld;
    }
    return screenPoint(u, v, screenPose, ctx->screenWidth, height, radius, curved);
}

void destroyXrInput(XrCtx* ctx) {
    for (int h = 0; h < HAND_COUNT; h++) {
        if (ctx->handTrackers[h] != XR_NULL_HANDLE && ctx->pfnDestroyHandTracker != NULL) {
            ctx->pfnDestroyHandTracker(ctx->handTrackers[h]);
            ctx->handTrackers[h] = XR_NULL_HANDLE;
        }
    }
    for (int h = 0; h < SRC_COUNT; h++) {
        if (ctx->aimSpaces[h] != XR_NULL_HANDLE) {
            xrDestroySpace(ctx->aimSpaces[h]);
            ctx->aimSpaces[h] = XR_NULL_HANDLE;
        }
    }
    for (int h = 0; h < HAND_COUNT; h++) {
        if (ctx->handAimSpaces[h] != XR_NULL_HANDLE) {
            xrDestroySpace(ctx->handAimSpaces[h]);
            ctx->handAimSpaces[h] = XR_NULL_HANDLE;
        }
        if (ctx->gripSpaces[h] != XR_NULL_HANDLE) {
            xrDestroySpace(ctx->gripSpaces[h]);
            ctx->gripSpaces[h] = XR_NULL_HANDLE;
        }
    }
    if (ctx->actionSet != XR_NULL_HANDLE) {
        // Takes its actions with it
        xrDestroyActionSet(ctx->actionSet);
        ctx->actionSet = XR_NULL_HANDLE;
    }
    ctx->inputReady = 0;
}

// Everything one pass over the sources works out before deciding what the
// ray is on, shared between the stages below
typedef struct {
    // The IN_ slots handed back to Java
    float* out;
    int64_t now;
    float dt;
    // Into the frame the screen is in, which is the head's while it is head
    // locked and the local space's otherwise
    FrameXform xform;
    int roomOn;
    int curved;
    // The surface the ray picks against: the screen's, or round the viewer
    // the fixed panel's
    float width;
    float height;
    float radius;
    // How big the picture's corner brackets are, 0 where it has none
    float cornerSide;
    XrPosef screenPose;
    // Where the bar's row hangs, under the picture as drawn
    BarFrame bar;
    // The head in that frame, which head locked is where it always is
    XrPosef headPose;
    int headValid;
    XrPosef aimPoses[SRC_COUNT];
    XrPosef rawAimPoses[SRC_COUNT];
    int aimValid[SRC_COUNT];
    float hitU[SRC_COUNT];
    float hitV[SRC_COUNT];
    int hitScreen[SRC_COUNT];
    int hovers[SRC_COUNT];
    int corners[SRC_COUNT];
    XrMultiScreenPlacement extraLayout[XR_MAX_EXTRA_SCREENS];
    int extraLayoutCount;
    int moved;
    // The same per hand, for each controller's own clock
    int handMoved[HAND_COUNT];
    int pinching;
    // A hand that only pinches while the eyes point: aimed, but hovering
    // nothing, so it neither claims a press the eyes aimed nor draws a ray
    int pinchOnly[HAND_COUNT];
    // Each hand's grip and thumbstick this frame
    float grab[HAND_COUNT];
    XrVector2f stick[HAND_COUNT];
    // Whether the gaze was asked for this frame, and came back usable
    int gazeAsked;
    int gazeUsable;
    // The source doing the pointing, or -1, and what it is over
    int hand;
    int hover;
} InputFrame;

// Whether the eyes are what is doing the pointing. A controller in use takes
// it, and so do the hands while the eyes are missing.
static int gazePointing(XrCtx* ctx) {
    return ctx->eyeGaze && ctx->gazeEnabled && !ctx->controllerAwake
            && !ctx->gazeBridge.bridged;
}

// Whether the eyes would be pointing but for the bridge, which is when the
// gaze is still asked for: the bridge has to see them come back
static int gazeWanted(XrCtx* ctx) {
    return ctx->eyeGaze && ctx->gazeEnabled && !ctx->controllerAwake;
}

static int handInUse(XrCtx* ctx, int h) {
    return controllerInUse(ctx->profileKind[h], ctx->aimTracked[h], ctx->aimClock[h].awake);
}

// Whether a hand is the pad's rather than the pointer's: gamepad mode, with a
// controller in it. Hands that are tracked instead point as they always do.
static int padHand(XrCtx* ctx, int h) {
    return ctx->padMode && ctx->profileKind[h] == PROFILE_CONTROLLER;
}

// The pad's controller is off the pointer whole: no ray, nothing pressed and
// nothing to point with, and its filters forget it, so when it comes back to
// the pointer its ray does not sweep in from where it last was
static void padHandAway(XrCtx* ctx, int h) {
    ctx->triggerDown[h] = 0;
    ctx->triggerEdge[h] = 0;
    ctx->triggerValue[h] = 0.0f;
    ctx->pinchDown[h] = 0;
    ctx->aimTracked[h] = 0;
    ctx->aimFilterPos[h][0].valid = 0;
    ctx->aimFilterPos[h][1].valid = 0;
    ctx->aimFilterPos[h][2].valid = 0;
    ctx->aimFilterRot[h].valid = 0;
    ctx->poseSeen[h] = 0;
}

// A drag the eyes started, which finishes as theirs
static int gazeHoldingPress(XrCtx* ctx) {
    return (ctx->grabMode != GRAB_NONE && (ctx->grabByGaze || ctx->grabHand == SRC_GAZE))
            || (ctx->cogDragSlider >= 0
                && (ctx->cogDragByGaze || ctx->cogDragHand == SRC_GAZE));
}

// Who points, settled once at the top of the frame off the last frame's
// clocks, so nothing in a frame disagrees about it
static void updateControllerAwake(XrCtx* ctx) {
    int awake = handInUse(ctx, HAND_LEFT) || handInUse(ctx, HAND_RIGHT);
    // A controller picked up in the middle of a drag the eyes are holding
    // would take the pointer away and leave the drag half done
    if (awake && !ctx->controllerAwake && gazeHoldingPress(ctx)) {
        awake = 0;
    }
    if (awake == ctx->controllerAwake) {
        return;
    }
    ctx->controllerAwake = awake;
    // Only worth saying where there are eyes to hand it back to
    if (ctx->eyeGaze && ctx->gazeEnabled) {
        LOGEV("pointer: %s", awake ? "controller" : ctx->gazeBridge.bridged ? "hands" : "eyes");
    }
}

// Anything the last frame left held. The bridge only switches with none, so a
// press always ends with the source that started it.
static int pressHeld(XrCtx* ctx) {
    return ctx->triggerDown[HAND_LEFT] || ctx->triggerDown[HAND_RIGHT]
            || ctx->grabMode != GRAB_NONE || ctx->cogDragSlider >= 0;
}

// The hands pointing for eyes gone GAZE_BRIDGE_SEC, and giving it back the
// moment usable eyes return. Settled at the top of the frame after the
// controllers, off the last frame's gaze, for the same reason.
static void updateGazeBridge(XrCtx* ctx) {
    float sec = 0.0f;
    int event = gazeBridgeUpdate(&ctx->gazeBridge, ctx->eyeGaze && ctx->gazeEnabled,
                                 ctx->controllerAwake,
                                 ctx->sessionState == XR_SESSION_STATE_FOCUSED,
                                 pressHeld(ctx), nowNs(), GAZE_BRIDGE_SEC, &sec);
    if (event == BRIDGE_ON) {
        LOGEV("gaze bridge on after %.1f s, the hands point until the eyes are back", sec);
    }
    else if (event == BRIDGE_OFF) {
        LOGEV("gaze bridge off after %.1f s", sec);
    }
}

// Whether a source may point at a panel or the grid: the ones the pointing
// source is picked from, so not a hand that only pinches, not a sleeping
// pointer, and not a controller lying down while the eyes point
static int canPoint(XrCtx* ctx, const InputFrame* f, int h) {
    if (!f->aimValid[h] || !ctx->pointerAwake) {
        return 0;
    }
    if (h >= HAND_COUNT) {
        return 1;
    }
    return !f->pinchOnly[h] && !(gazePointing(ctx) && !handInUse(ctx, h));
}

// A local corner resize let go (whichever way the grab ended): saved as a stick adjust is,
// so the local size and distance keys, the palette and the nominal width all take the new
// size, and a later palette save writes it rather than the one from before. Nothing in a
// room or round the viewer (their placement is not the one saved). A stick adjust under way
// (hold: begun on the frame the grab let go) puts it off: the adjust's own save, from the
// resized screen, stands for it; one undone puts the resized screen back, and it is saved then.
static void emitResizeSave(XrCtx* ctx, float* out, int inRoom, int hold) {
    if (!ctx->resizeSavePending || ctx->grabMode == GRAB_RESIZE) {
        return;
    }
    if (!sessionHasPalette(ctx) || inRoom || out[IN_ADJUST_SAVED] != 0.0f) {
        // Not saved here, or the adjust saved this frame already has the screen as it is
        ctx->resizeSavePending = 0;
        return;
    }
    if (hold) {
        return;
    }
    ctx->resizeSavePending = 0;
    float fovDeg = ctx->resizeFovDeg;
    float distM = ctx->resizeDistM;
    // The resize's (an adjust undone after it, or a focus loss's, has its own back by now)
    ctx->screenNominalW = ctx->resizeNominalW;
    out[IN_ADJUST_SAVED] = 1.0f;
    out[IN_ADJUST_FOV_TENTHS] = roundf(fovDeg * 10.0f);
    out[IN_ADJUST_DIST_CM] = roundf(distM * 100.0f);
    out[IN_ADJUST_NOMINAL_W_MM] = roundf(ctx->screenNominalW * 1000.0f);
    out[IN_ADJUST_INCHES] = (float)screenDiagonalInches(fovDeg, distM);
    out[IN_ADJUST_PRESET] = (float)screenSizePresetIndex(fovDeg);
    LOGEV("depth3d: corner resize saved (fov %.1f deg, dist %.2f m)", fovDeg, distM);
}

// Gaze has no button of its own, so a pinch from either hand clicks wherever
// the eyes have landed
static void gazeTrigger(XrCtx* ctx, const InputFrame* f) {
    if (f->aimValid[SRC_GAZE]) {
        ctx->triggerDown[SRC_GAZE] = ctx->triggerDown[HAND_LEFT] || ctx->triggerDown[HAND_RIGHT];
        ctx->triggerEdge[SRC_GAZE] = ctx->triggerEdge[HAND_LEFT] || ctx->triggerEdge[HAND_RIGHT];
        ctx->usingHands[SRC_GAZE] = 1;
    }
    else {
        ctx->triggerDown[SRC_GAZE] = 0;
        ctx->triggerEdge[SRC_GAZE] = 0;
        ctx->usingHands[SRC_GAZE] = 0;
    }
}

// Drops whatever the pointer was holding once it stops being watched
static void releaseInput(XrCtx* ctx, float* out) {
    ctx->buttonsDown = 0;
    ctx->middleSwallowed = 0;
    ctx->beamVisible = 0;
    // Nothing is being read, so last frame's answer must not stand
    ctx->aimTracked[HAND_LEFT] = 0;
    ctx->aimTracked[HAND_RIGHT] = 0;
    // And the eyes are not being asked for, which is not their going missing
    gazeBridgeTrack(&ctx->gazeBridge, 0, 0, 0);
    if (ctx->screenLevel.active) {
        // Nobody is watching, so the ease square lands now rather than
        // finishing late with a jump when focus comes back
        Vec3 head = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
        ScreenManipTarget t;
        if (resolveScreenTarget(ctx, NULL, 0, ctx->activeScreenId, 0, &t)) {
            screenLevelSnap(&ctx->screenLevel, t.pose, head);
            *t.poseDirtyFlag = 1;
        }
        else {
            ctx->screenLevel.active = 0;
        }
    }
    if (ctx->grabMode != 0) {
        ScreenManipTarget t;
        int hasT = resolveScreenTarget(ctx, NULL, 0, ctx->activeScreenId, 0, &t);
        if (ctx->grabMode == GRAB_MOVE || ctx->grabMode == GRAB_SPHERE) {
            grabMoveFinished(ctx);
        }
        // Dropping focus mid grab has to count as letting go, or the
        // anchor is stale when focus comes back and the screen jumps
        ctx->grabMode = 0;
        ctx->grabByGaze = 0;
        if (hasT) {
            *t.poseDirtyFlag = 1;
        }
    }
    float fovDeg = 0.0f;
    float distM = 0.0f;
    if (screenInputLandGlide(&ctx->screenCtrl, &fovDeg, &distM)) {
        // Let go already and gliding to rest: focus going lands it where it is, saved there
        // as the rest would have saved it (B can no longer undo it)
        ctx->adjustSnap.valid = 0;
        ctx->screenAdjustActive = 0; // kept as it is, not undone below
        ScreenManipTarget t;
        if (resolveScreenTarget(ctx, NULL, 0, ctx->activeScreenId, 0, &t)) {
            *t.poseDirtyFlag = 1;
            *t.nominalW = screenInputNominalWidth(&ctx->screenCtrl);
            if (t.screenId == 0) {
                out[IN_ADJUST_SAVED] = 1.0f;
                out[IN_ADJUST_FOV_TENTHS] = roundf(fovDeg * 10.0f);
                out[IN_ADJUST_DIST_CM] = roundf(distM * 100.0f);
                out[IN_ADJUST_NOMINAL_W_MM] = roundf(ctx->screenNominalW * 1000.0f);
                out[IN_ADJUST_INCHES] = (float)screenDiagonalInches(fovDeg, distM);
                out[IN_ADJUST_PRESET] = (float)screenSizePresetIndex(fovDeg);
            }
            if (hasActiveExtraScreens(ctx)) {
                ctx->arrangeDirty = 1;
            }
        }
        LOGEV("depth3d: screen adjust glide landed by focus loss (screen %d, fov %.1f deg, dist %.2f m)",
              ctx->activeScreenId, fovDeg, distM);
    }
    if (ctx->screenAdjustActive) {
        // M2: Focus loss restores pose, width, radius AND placedDistM identically to B-undo
        ScreenManipTarget t;
        if (resolveScreenTarget(ctx, NULL, 0, ctx->activeScreenId, 0, &t)) {
            screenAdjustSnapshotRestore(&ctx->adjustSnap, t.pose, t.width,
                                        t.radius, t.placedDistM);
            if (ctx->screenCtrl.preAdjustNominalW > 0.0f) {
                *t.nominalW = ctx->screenCtrl.preAdjustNominalW;
            }
            if (t.screenId > 0) {
                if (!ctx->adjustSnapWasPlaced) {
                    xrMultiScreenStoreClear(&ctx->extraPlacements, t.screenId);
                }
                ctx->extraPosesDirty = 1;
                if (hasActiveExtraScreens(ctx)) {
                    ctx->arrangeDirty = 1;
                }
            }
        }
        ctx->screenAdjustActive = 0;
    }
    ctx->activeScreenId = 0;
    ctx->barScreenShown = -1;
    ctx->barStateShown = HOST_BAR_STATE_REST;
    // A corner resize the focus loss let go, or one an adjust held off and the focus loss
    // undid: saved now (a glide landed above has saved the screen as it is instead)
    emitResizeSave(ctx, out, roomEffective(ctx) > 0 || immersiveActive(ctx), 0);
    ctx->uiHapticSecondAtNs = 0;
    screenInputReset(&ctx->screenCtrl);
    screenStickBadgeReset(&ctx->stickBadge);
    screenGroundRefReset(&ctx->groundRef);
    ptWinSwallowReset(&ctx->ptWinSwallow);
    ctx->ptWinEditEndedCmd = 0;
    ctx->screenAdjustHand = -1;
    ctx->stickBadgeVisible = 0;
    ctx->stickBadgeAlpha = 0.0f;
    danmakuZoneDragReset(&ctx->dmZoneDrag);
    memset(&ctx->dmZoneOut, 0, sizeof(ctx->dmZoneOut));
    paletteOnSystemOverlay(&ctx->palette, nowNs());
    paletteEndDrag(&ctx->palette);
    ctx->paletteDragHand = -1;
    ctx->paletteSliderDragging = 0;
    ctx->paletteSliderHand = -1;
    ctx->paletteNearRayActive = 0;
    ctx->paletteRayOnLastFrame = 0;
    ctx->palettePose.visible = 0;
    if (ctx->cogDragSlider >= 0) {
        // Same for a slider: a drag must not survive the trigger it
        // was being held with going unwatched. Ending it here still
        // writes the value, since out is flushed on the way out.
        cogDragEnded(ctx, out);
    }
    if (ctx->placementValid) {
        writeInputPose(ctx, out);
    }
}

// The buttons along the bar, claimed off what the hover test said about the
// same point. u and v are on the bar's frame, which is the picture outside a
// room and a frame under the room's picture inside one.
static int furnitureHover(XrCtx* ctx, int hover, float u, float v, const BarFrame* bar) {
    if (!sessionHasLegacyBar(ctx)) {
        // Palette sessions (local playback & Dreama Host) replace the legacy Moonlight
        // bottom bar & 7 buttons with the VR Quick Palette. Corners stay live.
        return hover == HOVER_BAR ? HOVER_HALO : hover;
    }
    // The button reaches past the left end of the bar's zone, so it is tested
    // here rather than after a hand has been picked. Otherwise the part of it
    // outside that zone belongs to no hand at all.
    if ((hover == HOVER_NONE || hover == HOVER_BAR)
            && barButtonHit(ctx, BAR_SLOT_ENV, u, v, bar)) {
        hover = HOVER_ENVBUTTON;
    }
    // The cog is the same button on the other side of the bar, so it is
    // claimed the same way
    if ((hover == HOVER_NONE || hover == HOVER_BAR)
            && barButtonHit(ctx, BAR_SLOT_COG, u, v, bar)) {
        hover = HOVER_COGBUTTON;
    }
    // The rest sit further out, past the ends of the bar's zone entirely.
    // That is halo ground, so each has to claim the halo back or the ray
    // never reaches it: the keyboard and the exit button one place out, then
    // gamepad mode and the ray's switch, then head aim and the 3D switch.
    static const int OUTER[6] = {
        BAR_SLOT_KB, BAR_SLOT_EXIT, BAR_SLOT_PAD, BAR_SLOT_AIM, BAR_SLOT_RAY, BAR_SLOT_STEREO
    };
    static const int HOVERS[6] = {
        HOVER_KBBUTTON, HOVER_EXITBUTTON, HOVER_PADBUTTON, HOVER_AIMBUTTON, HOVER_RAYBUTTON,
        HOVER_STEREOBUTTON
    };
    for (int i = 0; i < 6; i++) {
        if ((hover == HOVER_NONE || hover == HOVER_BAR || hover == HOVER_HALO)
                && barButtonHit(ctx, OUTER[i], u, v, bar)) {
            hover = HOVERS[i];
        }
    }
    return hover;
}

// In a room the picture is on the room's wall and the bar hangs under it in
// the same plane, larger than the picture's own share would make it. The
// picture keeps what lands on it, then the buttons take theirs, then the
// corner brackets, then the bar's zone, and anything else is the picture's
// margin or nothing. The buttons go before the brackets because on a small
// picture the row is wider than the picture and its outer buttons sit under
// the bottom corners: a button is a small target, and a bracket still has the
// rest of its zone and the top corners do the same. The hit is left in the
// coordinates of whichever of the two claimed it.
static void roomHover(XrCtx* ctx, InputFrame* f, int h) {
    float pu = 0.0f, pv = 0.0f;
    int picture = HOVER_NONE;
    if (screenPick(f->aimPoses[h], f->screenPose, f->width, f->height,
                      f->radius, f->curved, &pu, &pv)) {
        picture = hoverTest(pu, pv, f->width, f->height, f->cornerSide,
                            &f->corners[h]);
        if (picture != HOVER_SCREEN && ctx->localMedia && immersiveTransportShown(ctx)) {
            float barScale = localBarScale(ctx);
            if (ctx->transportYieldVFrac > 0.0f || barScale > 1.001f) {
                float vHOverW = screenHOverW(ctx);
                float vAspect = vHOverW > 1e-4f ? (1.0f / vHOverW) : (16.0f / 9.0f);
                if (screenTransportBarHitScaled(pu, pv, vAspect,
                                                ctx->transportYieldVFrac, barScale)) {
                    picture = HOVER_SCREEN;
                }
            }
        }
    }
    if (picture == HOVER_SCREEN) {
        f->hovers[h] = picture;
        f->hitU[h] = pu;
        f->hitV[h] = pv;
        return;
    }

    float su, sv;
    const BarFrame* bar = &f->bar;
    int row = HOVER_NONE;
    if (screenPick(f->aimPoses[h], bar->pose, bar->width, bar->height, bar->radius,
                      bar->curved, &su, &sv)) {
        int unused;
        row = furnitureHover(ctx, hoverTest(su, sv, bar->width, bar->height, 0.0f, &unused),
                             su, sv, bar);
    }
    if (onFurniture(row) && row != HOVER_BAR) {
        f->hovers[h] = row;
        f->hitU[h] = su;
        f->hitV[h] = sv;
        return;
    }
    if (picture == HOVER_CORNER) {
        f->hovers[h] = picture;
        f->hitU[h] = pu;
        f->hitV[h] = pv;
        return;
    }
    if (row == HOVER_BAR) {
        f->hovers[h] = row;
        f->hitU[h] = su;
        f->hitV[h] = sv;
        return;
    }

    // The picture's own bar zone means nothing here, the frame's does
    f->hovers[h] = picture == HOVER_BAR ? HOVER_HALO : picture;
    f->hitU[h] = pu;
    f->hitV[h] = pv;
}

static void computeExtraScreenLayoutForInput(XrCtx* ctx, InputFrame* f) {
    f->extraLayoutCount = 0;
    if (ctx->sessionKind != SESSION_KIND_DREAMA_HOST || immersiveActive(ctx)) {
        return;
    }
    XrMultiScreenDesc descs[XR_MAX_EXTRA_SCREENS];
    int n = 0;
    for (int i = 0; i < XR_MAX_EXTRA_SCREENS; i++) {
        if (ctx->extraScreens[i].active && ctx->extraScreens[i].screenIndex > 0
                && ctx->extraScreens[i].width > 0 && ctx->extraScreens[i].height > 0) {
            descs[n].screenIndex = ctx->extraScreens[i].screenIndex;
            descs[n].aspect = (float)ctx->extraScreens[i].width / (float)ctx->extraScreens[i].height;
            n++;
        }
    }
    if (n <= 0) {
        return;
    }
    float arcR = ctx->screenPlacedDistM >= 0.5f
            ? ctx->screenPlacedDistM
            : screenPlacedDistanceFromOrigin(f->screenPose);
    if (arcR < 0.5f) {
        arcR = 3.0f;
    }
    float curve = f->roomOn ? 0.0f : effectiveCurvature(ctx);
    Vec3 viewer = f->xform.toHead
            ? (Vec3){ 0.0f, 0.0f, 0.0f }
            : (Vec3){ ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
    f->extraLayoutCount = xrMultiScreenComputeLayoutWithOverrides(
            f->screenPose, f->width, f->height, arcR, f->radius, f->curved,
            curve, ctx->cylinderSupported, viewer,
            descs, n, &ctx->extraPlacements, f->extraLayout, XR_MAX_EXTRA_SCREENS);
}

// Where a source's ray lands: the keyboard, the picture and its furniture, or
// in a room the picture and the stand in
static void hoverSource(XrCtx* ctx, InputFrame* f, int h) {
    f->hitScreen[h] = 0;
    // The keyboard is not modal, but it does own the ground it covers: it
    // hangs in front of the bar, so a ray that lands on it must not reach the
    // picture or the furniture behind.
    float kbU, kbV;
    int onKeyboard = ctx->kbOpen
            && screenProject(f->aimPoses[h], ctx->kbPose, ctx->kbW, ctx->kbH, 0.0f, 0,
                             &kbU, &kbV)
            && kbU >= 0.0f && kbU <= 1.0f && kbV >= 0.0f && kbV <= 1.0f;
    if (onKeyboard) {
        f->hovers[h] = HOVER_KBPANEL;
        f->hitU[h] = kbU;
        f->hitV[h] = kbV;
        return;
    }

    // Dreama Host outside a 3D room: unified nearest-hit picking across primary
    // (screenIndex 0) and all extra virtual screens (screenIndex >= 1), including
    // every screen's move bar and 4 corner resize brackets.
    if (ctx->sessionKind == SESSION_KIND_DREAMA_HOST && !f->roomOn) {
        XrMultiScreenPickResult pick;
        if (xrMultiScreenPickWithHandles(
                f->aimPoses[h], f->screenPose, f->width, f->height, f->radius, f->curved,
                f->cornerSide, 1 /* allowBar */, 1 /* allowExtraCorners */,
                f->extraLayout, f->extraLayoutCount, &pick)) {
            f->hovers[h] = pick.hoverKind;
            f->hitScreen[h] = pick.screenIndex;
            f->corners[h] = pick.corner;
            f->hitU[h] = pick.u;
            f->hitV[h] = pick.v;
        }
        return;
    }

    // Dreama Host inside a 3D room with extra screens: allow ray picking onto
    // secondary surfaces (nearest hit) while primary keeps roomHover for wall resize.
    if (f->extraLayoutCount > 0) {
        int pickedScreen = 0;
        float pickedU = 0.0f, pickedV = 0.0f;
        if (xrMultiScreenPick(f->aimPoses[h], f->screenPose, f->width, f->height,
                              f->radius, f->curved, f->extraLayout, f->extraLayoutCount,
                              &pickedScreen, &pickedU, &pickedV)
                && pickedScreen > 0) {
            f->hovers[h] = HOVER_SCREEN;
            f->hitScreen[h] = pickedScreen;
            f->hitU[h] = pickedU;
            f->hitV[h] = pickedV;
            return;
        }
    }

    if (!f->roomOn) {
        if (screenPick(f->aimPoses[h], f->screenPose, f->width, f->height,
                          f->radius, f->curved, &f->hitU[h], &f->hitV[h])) {
            int hover = hoverTest(f->hitU[h], f->hitV[h], f->width, f->height,
                                  f->cornerSide, &f->corners[h]);
            if (hover != HOVER_SCREEN && ctx->localMedia && immersiveTransportShown(ctx)) {
                float barScale = localBarScale(ctx);
                if (ctx->transportYieldVFrac > 0.0f || barScale > 1.001f) {
                    float vHOverW = screenHOverW(ctx);
                    float vAspect = vHOverW > 1e-4f ? (1.0f / vHOverW) : (16.0f / 9.0f);
                    if (screenTransportBarHitScaled(f->hitU[h], f->hitV[h], vAspect,
                                                    ctx->transportYieldVFrac, barScale)) {
                        hover = HOVER_SCREEN;
                    }
                }
            }
            f->hovers[h] = furnitureHover(ctx, hover, f->hitU[h], f->hitV[h], &f->bar);
        }
    }
    else {
        roomHover(ctx, f, h);
    }
}

// How fast the head is turning in the world, for the guard on a drag the eyes
// started. Head locked, a still hand stays put in the room while the head
// turns, so the world is the frame that matters either way.
static void updateHeadTurn(XrCtx* ctx, InputFrame* f) {
    if (!f->xform.ok) {
        ctx->headTurnLastValid = 0;
        ctx->headTurnRate = 0.0f;
        return;
    }
    ctx->headTurnRate = ctx->headTurnLastValid
            ? turnRateDegS(f->xform.head.orientation, ctx->headTurnLast, f->dt) : 0.0f;
    ctx->headTurnLast = f->xform.head.orientation;
    ctx->headTurnLastValid = 1;
}

// Says which source a hand's pinch is read from, the first time a hand uses
// it in the session: on a hand profile, or with no profile at all and the
// joints finding a hand
static void sayPinchSource(XrCtx* ctx, int h) {
    int src = ctx->pinchSrc[h];
    int seen = ctx->profileKind[h] == PROFILE_HANDS
            || (ctx->profileKind[h] == PROFILE_NONE && ctx->tipsValid[h]);
    if (!seen || (ctx->pinchSrcSaid & (1u << src))) {
        return;
    }
    ctx->pinchSrcSaid |= 1u << src;
    switch (src) {
        case PINCH_SRC_VALUE: {
            float on, off;
            pinchValuePair(ctx->onExtHands[h], &on, &off);
            LOGEV("pinch: the runtime's pinch value (%s), on %.2f, off %.2f", ctx->onExtHands[h]
                  ? "hand_interaction_ext" : "microsoft hand_interaction select", on, off);
            break;
        }
        case PINCH_SRC_AIM:
            LOGEV("pinch: the runtime's pinching flag (XR_FB_hand_tracking_aim), no hand "
                  "profile with a pinch on hand %d", h);
            break;
        case PINCH_SRC_JOINTS:
            LOGEV("pinch: thumb to index tip off the joints, on %.0f mm, off %.0f mm, the "
                  "runtime giving no pinch on hand %d", PINCH_ON_M * 1000.0f,
                  PINCH_OFF_M * 1000.0f, h);
            break;
        default:
            LOGEV("pinch: nothing to read one from on hand %d", h);
            break;
    }
}

// Reads every source: the triggers, the aim poses and where each ray lands
static void readSources(XrCtx* ctx, InputFrame* f) {
    int gazeSpace = ctx->aimSpaces[SRC_GAZE] != XR_NULL_HANDLE;
    // A controller that is the pad's points at nothing and presses nothing, so
    // it is never read here
    for (int h = 0; h < HAND_COUNT; h++) {
        if (padHand(ctx, h)) {
            padHandAway(ctx, h);
        }
    }
    // The eyes point and the hands only pinch, which is the rule while gaze
    // is on and no controller is in use
    int gazeMode = gazePointing(ctx) && gazeSpace;
    // The bridge still asks for the gaze, since it has to see the eyes come
    // back, but gives it nothing to point with
    int gazeWatch = gazeWanted(ctx) && gazeSpace;
    for (int h = 0; h < SRC_COUNT; h++) {
        if (h < HAND_COUNT && padHand(ctx, h)) {
            continue;
        }
        if (h < HAND_COUNT) {
            f->grab[h] = seenGrip(ctx, h);
            f->stick[h] = seenStick(ctx, h);
            int wasDown = ctx->triggerDown[h];
            float value = seenTrigger(ctx, h);
            // The joints are read whatever is on the hand, since the ray and
            // the point a drag follows come out of them too
            readJoints(ctx, h, &f->xform, &f->headPose, f->headValid);
            if (ctx->profileKind[h] == PROFILE_CONTROLLER) {
                ctx->pinchDown[h] = 0;
                ctx->triggerDown[h] = pressHysteresis(value, wasDown, PRESS_ON, PRESS_OFF);
            }
            else {
                // A hand's pinch comes from one source, the runtime's own
                // where it gives one, and is a press the frame it crosses.
                // Runtimes that offer nothing leave it at rest, which is what
                // a headset with nothing in its hands should report.
                int bound = (ctx->extHandClick && ctx->onExtHands[h])
                        || (ctx->msftHandClick && ctx->onMsftHands[h]);
                ctx->pinchSrc[h] = pinchSource(bound, ctx->handAim, ctx->jointTracking);
                ctx->pinchDown[h] = pinchStep(ctx->pinchSrc[h], ctx->onExtHands[h],
                                              ctx->pinchDown[h], value, ctx->aimPinch[h],
                                              ctx->tipsValid[h], ctx->tipGap[h]);
                ctx->triggerDown[h] = ctx->pinchDown[h];
                sayPinchSource(ctx, h);
            }
            ctx->triggerEdge[h] = ctx->triggerDown[h] && !wasDown;

            // Diagnostics only. A press held from a pinch reads zero here, so
            // a hand click shows as a hold that never leaves 0.00.
            ctx->triggerValue[h] = value;
            if (ctx->triggerEdge[h]) {
                ctx->triggerHoldMin[h] = value;
                ctx->triggerDipFrames[h] = 0;
                ctx->triggerRetaps[h] = 0;
                ctx->triggerDipping[h] = 0;
            }
            else if (ctx->triggerDown[h]) {
                if (value < ctx->triggerHoldMin[h]) {
                    ctx->triggerHoldMin[h] = value;
                }
                if (value < PRESS_ON) {
                    ctx->triggerDipFrames[h]++;
                    ctx->triggerDipping[h] = 1;
                }
                else if (ctx->triggerDipping[h]) {
                    ctx->triggerRetaps[h]++;
                    ctx->triggerDipping[h] = 0;
                }
            }
        }
        else if (!gazeWatch) {
            // No eyes, or a controller is doing the pointing: the gaze ray is
            // not built at all, so it hovers nothing and the pinch that stands
            // in for its button is left to the hands' own rays
            continue;
        }

        XrSpaceLocation loc = { XR_TYPE_SPACE_LOCATION };
        const XrSpaceLocationFlags needed = XR_SPACE_LOCATION_POSITION_VALID_BIT
                | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
        // Never the controller's on a hand: once the runtime has moved the
        // hand over, that can go on reporting a pose, fully valid, from
        // wherever the controller was put down
        int handActions = onHandActions(ctx, h);
        XrSpace space = handActions ? ctx->handAimSpaces[h] : ctx->aimSpaces[h];
        int ok = space != XR_NULL_HANDLE
                && XR_SUCCEEDED(xrLocateSpace(space, ctx->localSpace,
                                              ctx->predictedDisplayTime, &loc))
                && intoFrame(&f->xform, &loc.pose);
        int located = ok && (loc.locationFlags & needed) == needed;
        if (h == SRC_GAZE) {
            // Tracked as well as valid. Untracked takes the not located path
            // below and leaves the gaze invalid for the frame.
            located = ok && gazeUsable((unsigned)loc.locationFlags);
            f->gazeAsked = 1;
            f->gazeUsable = located;
        }
        else {
            // A hand the runtime has lost still reports a last known pose, and
            // taking that for a controller in use is what made the pointing
            // flap between it and the eyes
            ctx->aimTracked[h] = located && aimFullyTracked((unsigned)loc.locationFlags)
                    && actionPoseActive(ctx, handActions ? ctx->handAimAction : ctx->aimAction,
                                        h);
        }
        int fromJoints = 0;
        if (!located) {
            // No controller and no pointer pose from the runtime, so the ray
            // built out of the joints stands in. This is what makes hand
            // pointing work on runtimes that refuse the hand profile.
            if (h < HAND_COUNT && ctx->handRayValid[h]) {
                loc.pose = ctx->handRay[h];
                fromJoints = 1;
            }
            else {
                // Filtering across a tracking gap would sweep the ray in
                // from wherever the hand was last seen
                if (h < HAND_COUNT) {
                    ctx->aimFilterPos[h][0].valid = 0;
                    ctx->aimFilterPos[h][1].valid = 0;
                    ctx->aimFilterPos[h][2].valid = 0;
                    ctx->aimFilterRot[h].valid = 0;
                }
                continue;
            }
        }
        // The eyes are back but the bridge keeps the pointer with the hands
        // until the pinches let go, so the pose goes no further
        if (h == SRC_GAZE && !gazeMode) {
            continue;
        }
        // Hands and controllers go through the pose filter. Gaze does not:
        // eyes move in saccades and the cursor is already smoothed downstream.
        // Keep raw un-filtered pose for F2 palette cursor (single retuned 1-Euro filter).
        f->rawAimPoses[h] = loc.pose;
        if (h < HAND_COUNT) {
            XrPosef filtered = loc.pose;
            filtered.position.x = euroFilter(&ctx->aimFilterPos[h][0], filtered.position.x,
                                             f->dt, ctx->aimMinCutoff, ctx->aimBeta);
            filtered.position.y = euroFilter(&ctx->aimFilterPos[h][1], filtered.position.y,
                                             f->dt, ctx->aimMinCutoff, ctx->aimBeta);
            filtered.position.z = euroFilter(&ctx->aimFilterPos[h][2], filtered.position.z,
                                             f->dt, ctx->aimMinCutoff, ctx->aimBeta);
            filtered.orientation = euroFilterQuat(&ctx->aimFilterRot[h], filtered.orientation,
                                                  f->dt, ctx->aimMinCutoff, ctx->aimBeta);
            f->aimPoses[h] = filtered;
        }
        else {
            f->aimPoses[h] = loc.pose;
        }
        f->aimValid[h] = 1;

        if (ctx->poseSeen[h] && f->dt > 0.0f) {
            Vec3 now3 = { loc.pose.position.x, loc.pose.position.y, loc.pose.position.z };
            Vec3 was3 = { ctx->lastAim[h].position.x, ctx->lastAim[h].position.y,
                          ctx->lastAim[h].position.z };
            Vec3 step = vecSub(now3, was3);
            float speed = sqrtf(step.x * step.x + step.y * step.y + step.z * step.z) / f->dt;

            // Angle between the two orientations, from the dot product of the
            // quaternions, which is half the rotation
            XrQuaternionf a = loc.pose.orientation, b = ctx->lastAim[h].orientation;
            float dot = fabsf(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w);
            if (dot > 1.0f) {
                dot = 1.0f;
            }
            float turn = 2.0f * acosf(dot) / f->dt;

            // Hands and eyes are never still, so their motion says nothing
            // about intent and the gate would just hold the pointer on forever.
            // A locked hand's is taken back out once the lock is applied.
            if (!ctx->usingHands[h] && h != SRC_GAZE
                    && (speed > POINTER_MOVE_SPEED || turn > POINTER_TURN_SPEED)) {
                f->moved = 1;
                f->handMoved[h] = 1;
            }
        }
        ctx->lastAim[h] = loc.pose;
        ctx->poseSeen[h] = 1;

        // A tracked hand's ray is a guess drawn from the shoulder through the
        // knuckle, so left pointing while the eyes do it would claim every
        // press they aimed and drag whatever it lay across
        if (gazeMode && h < HAND_COUNT && (ctx->usingHands[h] || fromJoints)) {
            f->pinchOnly[h] = 1;
            continue;
        }
        hoverSource(ctx, f, h);
    }
}

// Puts the hand lock hint away, for good when asked, which Java stores so later
// sessions skip it
static void closeHandHint(XrCtx* ctx, InputFrame* f, int forGood, const char* by) {
    ctx->hintOpen = 0;
    ctx->hintHoverZone = HINT_ZONE_NONE;
    if (forGood) {
        f->out[IN_HINT] = 1.0f;
    }
    LOGEV("hand lock hint put away by %s, %s", by,
          forGood ? "not shown again" : "back next session");
}

// Locks the hands out or lets them back in, from the triple pinch
static void setHandsLocked(XrCtx* ctx, int locked, const char* from) {
    ctx->handsLocked = locked;
    LOGEV("hands %s by %s", locked ? "locked" : "unlocked", from);
    if (locked) {
        // Put the ray away and let go of anything held, so locking mid drag
        // does not leave the screen stuck to a hand or a button down on the
        // host
        ctx->pointerAwake = 0;
        ctx->buttonsDown = 0;
        ctx->stillFor = 0.0f;
        ctx->movingFor = 0.0f;
        if (ctx->grabMode != GRAB_NONE) {
            ScreenManipTarget t;
            int hasT = resolveScreenTarget(ctx, NULL, 0, ctx->activeScreenId, 0, &t);
            if (ctx->grabMode == GRAB_MOVE || ctx->grabMode == GRAB_SPHERE) {
                // Let go like a release: what is left of the ease square
                // finishes toward the head, rather than the roll and tilt of
                // this frame of it staying for good
                grabMoveFinished(ctx);
                Vec3 headNow = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
                if (hasT) {
                    screenLevelRelease(&ctx->screenLevel, *t.pose, headNow);
                }
            }
            ctx->grabMode = GRAB_NONE;
            ctx->grabByGaze = 0;
            if (hasT) {
                *t.poseDirtyFlag = 1;
                if (hasActiveExtraScreens(ctx)) {
                    ctx->arrangeDirty = 1;
                }
            }
        }
    }
}

// The triple pinch, which is what turns the lock. Read before the lock is
// applied, since a locked hand has to be able to use it to get back, and off
// the press the pinch makes, whichever way the runtime reports it. The first
// two presses are left alone, so a click is never late; the third is held
// back from everything until it lets go, whichever way the lock went.
static void updateLockGesture(XrCtx* ctx, InputFrame* f) {
    for (int h = 0; h < HAND_COUNT; h++) {
        if (!ctx->handsEnabled || ctx->profileKind[h] == PROFILE_CONTROLLER) {
            triplePinchReset(&ctx->triplePinch[h]);
            continue;
        }
        if (triplePinchStep(&ctx->triplePinch[h], ctx->triggerDown[h], f->now)) {
            // Trying what the hint says puts the hint away too
            if (ctx->hintOpen) {
                closeHandHint(ctx, f, 0, "the triple pinch");
            }
            setHandsLocked(ctx, !ctx->handsLocked, "the triple pinch");
            // Nothing in view moves when a gesture locks the hands, so the
            // toast says so
            noticePush(&ctx->notices, ctx->handsLocked ? TOAST_HANDS_LOCKED
                                                       : TOAST_HANDS_UNLOCKED, 0);
        }
        if (triplePinchHeld(&ctx->triplePinch[h])) {
            ctx->triggerDown[h] = 0;
            ctx->triggerEdge[h] = 0;
        }
    }
}

// Keeps locked hands off everything, and gives gaze the pinch it clicks with
static void applyHandLock(XrCtx* ctx, InputFrame* f) {
    // Locked hands reach nothing. Everything is dropped at once, the aim as
    // well as the pinch, so there is no ray to chase, no click to land and no
    // grab to start, and their movement wakes nothing either. Every hand
    // that is not a controller, the test the triple pinch reads by, so a
    // hand pinching off the joints or the aim flag is locked as surely as
    // one on a hand profile. The triple pinch is read before this, so it
    // still gets them back. Controllers are untouched: they never had the
    // problem.
    int locked = 0;
    for (int h = 0; h < HAND_COUNT; h++) {
        if (!ctx->handsLocked || ctx->profileKind[h] == PROFILE_CONTROLLER) {
            continue;
        }
        f->hovers[h] = HOVER_NONE;
        f->aimValid[h] = 0;
        f->handMoved[h] = 0;
        ctx->triggerDown[h] = 0;
        ctx->triggerEdge[h] = 0;
        locked = 1;
    }
    // Movement is only ever a hand's, so what is left of it is the hands
    // still free
    if (locked) {
        f->moved = f->handMoved[HAND_LEFT] || f->handMoved[HAND_RIGHT];
    }

    gazeTrigger(ctx, f);
}

// Whether a button is down on this controller. Each is read on this hand's
// own path, since a press on the other controller says nothing about this one.
static int controllerPressed(XrCtx* ctx, const InputFrame* f, int h) {
    return ctx->triggerDown[h] || f->grab[h] > PRESS_ON || stickPushed(f->stick[h])
            || actionBool(ctx, ctx->rightClickAction, h)
            || actionBool(ctx, ctx->middleClickAction, h)
            || seenStickClick(ctx, h);
}

// The pointer's clock again, one per controller. The shared one is held on by
// the other hand and the eyes, so on its own it never retires a controller
// that was put down, and while the eyes point a controller has to be awake on
// this one to take the pointer off them.
static void updateControllerClocks(XrCtx* ctx, InputFrame* f) {
    int eyesPoint = ctx->eyeGaze && ctx->gazeEnabled;
    int swallowed = 0;
    for (int h = 0; h < HAND_COUNT; h++) {
        // The pad's controllers are never in use as pointers, so the eyes keep
        // the pointer however the buttons are pressed
        if (ctx->profileKind[h] != PROFILE_CONTROLLER || padHand(ctx, h)) {
            controllerClockReset(&ctx->aimClock[h]);
            continue;
        }
        // Where the eyes point, movement alone never wakes a controller: one
        // lying on a lap and nudged took the pointing off them for five
        // seconds at a time, often with its ray on nothing
        int pressWakes = eyesPoint;
        int pressed = pressWakes && controllerPressed(ctx, f, h);
        int holding = ctx->triggerDown[h] || stickPushed(f->stick[h]);
        int swallow = 0;
        int event = controllerClockStep(&ctx->aimClock[h], f->dt, f->handMoved[h], pressed,
                                        holding, ctx->triggerDown[h], pressWakes,
                                        ctx->pointerSleepOn, ctx->pointerWake,
                                        ctx->pointerSleep, &swallow);
        if (event == CLOCK_PRESSED || event == CLOCK_PICKED_UP) {
            LOGI("controller %d %s, its ray is back", h,
                 event == CLOCK_PRESSED ? "pressed" : "picked up");
            // The shared pointer comes with it, or nothing would hover
            ctx->pointerAwake = 1;
            ctx->stillFor = 0.0f;
        }
        else if (event == CLOCK_PUT_DOWN) {
            LOGI("controller %d put down, its ray is gone", h);
        }
        // The press that woke it is held back for as long as it is held: its
        // ray was hidden, so there was nothing to aim it with
        if (swallow) {
            ctx->triggerDown[h] = 0;
            ctx->triggerEdge[h] = 0;
            swallowed = 1;
        }
    }
    // The eyes were already handed whatever trigger was down, so one held
    // back here has to come off them too
    if (swallowed && ctx->usingHands[SRC_GAZE]) {
        gazeTrigger(ctx, f);
    }
}

// Wakes the pointer on a pinch or a deliberate move and retires it once the
// controller has been still a while
static void updatePointerWake(XrCtx* ctx, InputFrame* f) {
    // A pinch is what a hand has instead of deliberate movement: it turns the
    // pointer on, and keeps it on for as long as pinches keep arriving. The
    // one that does the waking is swallowed rather than passed on as a click,
    // since the user was reaching for the pointer and not for the screen.
    for (int h = 0; h < SRC_COUNT; h++) {
        if (!ctx->usingHands[h]) {
            ctx->pinchSwallowed[h] = 0;
            continue;
        }
        if (ctx->triggerDown[h]) {
            f->pinching = 1;
            if (!ctx->pointerAwake) {
                ctx->pointerAwake = 1;
                ctx->pinchSwallowed[h] = 1;
            }
        }
        else {
            ctx->pinchSwallowed[h] = 0;
        }
        if (ctx->pinchSwallowed[h]) {
            ctx->triggerDown[h] = 0;
            ctx->triggerEdge[h] = 0;
        }
    }

    // A press taken by the grid, the panel or the keyboard stays taken for as
    // long as it is held, and letting go is what hands the trigger back
    for (int h = 0; h < SRC_COUNT; h++) {
        if (!ctx->triggerDown[h]) {
            ctx->triggerSwallowed[h] = 0;
        }
    }

    // The thumbstick is as deliberate as a pinch: a controller held still
    // while a long page scrolled used to be retired mid scroll, and the stick
    // did nothing until it was waved about. A push wakes the pointer at once
    // and holds it up for the usual time after the last one.
    int stick = stickPushed(f->stick[HAND_LEFT]) || stickPushed(f->stick[HAND_RIGHT]);
    if (stick) {
        ctx->pointerAwake = 1;
    }

    // Deliberate movement wakes the pointer, a controller put down retires it
    if (f->pinching || stick) {
        // Only the pinch clock matters while hands are in charge
        ctx->stillFor = 0.0f;
        ctx->movingFor = 0.0f;
    }
    else if (f->moved) {
        ctx->movingFor += f->dt;
        ctx->stillFor = 0.0f;
        if (ctx->movingFor >= ctx->pointerWake) {
            ctx->pointerAwake = 1;
        }
    }
    else {
        ctx->stillFor += f->dt;
        ctx->movingFor = 0.0f;
        if (ctx->stillFor >= ctx->pointerSleep) {
            ctx->pointerAwake = 0;
        }
    }

    // With the pause switched off a controller in the hand keeps the pointer
    // up however still it is held, so the stick and the trigger always work.
    // Hands keep their own rule, since a resting hand points at the screen.
    if (!ctx->pointerSleepOn && (ctx->profileKind[HAND_LEFT] == PROFILE_CONTROLLER
                                 || ctx->profileKind[HAND_RIGHT] == PROFILE_CONTROLLER)) {
        ctx->pointerAwake = 1;
        ctx->stillFor = 0.0f;
    }

    // The hand lock hint and quick palette wait on presses, so the pointer stays up.
    if (ctx->hintOpen || ctx->palette.open) {
        ctx->pointerAwake = 1;
        ctx->stillFor = 0.0f;
    }

    updateControllerClocks(ctx, f);
}

// Chooses the source doing the pointing, and what it is over
static void pickPointingSource(XrCtx* ctx, InputFrame* f) {
    // The hand holding the trigger wins, so a drag is never stolen by the other
    // one drifting across the screen. Right hand otherwise.
    static const int order[SRC_COUNT] = { HAND_RIGHT, HAND_LEFT, SRC_GAZE };

    // While the eyes point, a controller has to be in use to take the pointer
    // off them. One put down goes on reporting a pose, and lying with its ray
    // across a button it lit the button and ate every pinch aimed elsewhere.
    if (gazePointing(ctx)) {
        for (int h = 0; h < HAND_COUNT; h++) {
            if (!handInUse(ctx, h)) {
                f->hovers[h] = HOVER_NONE;
            }
        }
    }

    f->hand = -1;
    for (int i = 0; i < SRC_COUNT; i++) {
        int h = order[i];
        if (f->hovers[h] == HOVER_SCREEN && ctx->triggerDown[h]) {
            f->hand = h;
            break;
        }
    }
    // A hand on something beats one merely near it, so a controller resting in
    // the margin never takes the pointer off the one being aimed
    for (int pass = 0; pass < 2 && f->hand < 0; pass++) {
        for (int i = 0; i < SRC_COUNT && f->hand < 0; i++) {
            int h = order[i];
            if (f->hovers[h] == HOVER_NONE || (pass == 0 && f->hovers[h] == HOVER_HALO)) {
                continue;
            }
            f->hand = h;
        }
    }

    if (!ctx->pointerAwake && ctx->grabMode == GRAB_NONE) {
        f->hand = -1;
        for (int h = 0; h < SRC_COUNT; h++) {
            f->hovers[h] = HOVER_NONE;
        }
    }

    f->hover = f->hand >= 0 ? f->hovers[f->hand] : HOVER_NONE;
    if (f->hover == HOVER_CORNER) {
        ctx->hoverCorner = f->corners[f->hand];
    }
}

// Puts every button and hover mark back to rest, for this frame to relight
// whichever the ray is on
static void clearHotState(XrCtx* ctx) {
    ctx->pickerHover = -1;
    ctx->ptWinPickerHover = -1;
    ctx->envButtonHot = 0;
    ctx->cogButtonHot = 0;
    ctx->cogHoverSlider = -1;
    ctx->cogHoverCell = -1;
    ctx->cogHoverStep = 0;
    ctx->pickerPick = -1;
    ctx->kbButtonHot = 0;
    ctx->kbHoverKey = -1;
    ctx->kbKeyDown = 0;
    ctx->exitButtonHot = 0;
    ctx->exitHoverZone = EXIT_ZONE_NONE;
    ctx->stereoButtonHot = 0;
    ctx->rayButtonHot = 0;
    ctx->aimButtonHot = 0;
    ctx->padButtonHot = 0;
    ctx->reportHoverZone = REPORT_ZONE_NONE;
    ctx->cogReportHot = 0;
}

// The picker is modal: while it is open the ray belongs to it and nothing
// reaches the picture behind
static void updatePicker(XrCtx* ctx, InputFrame* f) {
    f->hover = HOVER_PICKER;
    // Anything the hands were pointing at before belongs to the screen,
    // and reading those coordinates as grid coordinates would land the
    // ray somewhere it never was
    f->hand = -1;
    float pickW, pickH;
    XrPosef pose = pickerPose(ctx, &pickW, &pickH);
    for (int h = 0; h < SRC_COUNT; h++) {
        float pu, pv;
        if (!canPoint(ctx, f, h)) {
            continue;
        }
        if (!screenProject(f->aimPoses[h], pose, pickW, pickH, 0.0f, 0, &pu, &pv)) {
            continue;
        }
        if (pu < 0.0f || pu > 1.0f || pv < 0.0f || pv > 1.0f) {
            continue;
        }
        // Each band is a header strip over a row of cells. Below the cells sits
        // an optional passthrough-window footer bar when alpha-blend is available.
        int effH = ctx->alphaBlendSupported ? PICKER_TEX_H : PICKER_BASE_TEX_H;
        float py = pv * (float)effH;
        if (ctx->alphaBlendSupported && py >= (float)PICKER_BASE_TEX_H) {
            int pill = -1;
            if (pu >= PICKER_PT_TOGGLE_L && pu <= PICKER_PT_TOGGLE_R) {
                pill = 0;
            } else if (pu >= PICKER_PT_EDIT_L && pu <= PICKER_PT_EDIT_R) {
                pill = 1;
            }
            if (pill < 0) {
                continue;
            }
            ctx->ptWinPickerHover = pill;
            f->hand = h;
            f->hitU[h] = pu;
            f->hitV[h] = pv;
            if (ctx->triggerEdge[h]) {
                ctx->ptWinPickerActionOut = (pill == 0)
                        ? PT_WIN_PICKER_ACT_TOGGLE : PT_WIN_PICKER_ACT_EDIT;
                ctx->pickerOpen = 0;
                ctx->clickPending = 1;
                swallowTrigger(ctx, h);
            }
            break;
        }
        int band = (int)(py / (float)PICKER_BAND_PX);
        if (band < 0) band = 0;
        if (band >= PICKER_ROWS) band = PICKER_ROWS - 1;
        float inBand = py - band * PICKER_BAND_PX;
        if (inBand < PICKER_HEADER_PX) {
            continue;
        }
        int col = (int)(pu * PICKER_COLS);
        if (col >= PICKER_COLS) col = PICKER_COLS - 1;
        // The grid is drawn full whatever shipped, so a cell past the last
        // real one is a blank tile: pointing at nothing, like a header strip
        int cell = band * PICKER_COLS + col;
        if (cell >= ctx->pickerCells) {
            continue;
        }
        ctx->pickerHover = cell;
        f->hand = h;
        f->hitU[h] = pu;
        f->hitV[h] = pv;

        if (ctx->triggerEdge[h]) {
            ctx->pickerPick = ctx->pickerHover;
            ctx->pickerChoice = ctx->pickerHover;
            ctx->pickerOpen = 0;
            ctx->clickPending = 1;
            swallowTrigger(ctx, h);
        }
        break;
    }

    // A press that lands on no cell, whether on a header strip or nowhere
    // near the grid at all, closes it
    if (ctx->pickerOpen && ctx->pickerHover < 0 && ctx->ptWinPickerHover < 0) {
        for (int h = 0; h < SRC_COUNT; h++) {
            if (ctx->triggerEdge[h]) {
                ctx->pickerOpen = 0;
                swallowTrigger(ctx, h);
            }
        }
    }
}

// A press on a key: the sheet it leaves showing and what it types, one key a
// frame, which is as fast as anyone presses them. Into the report sheet
// nothing is held, since nothing there would act on Ctrl, Alt or Win and the
// host must not be left holding one.
static void pressKey(XrCtx* ctx, InputFrame* f, int key, int intoReport) {
    int code = ctx->kbCodes[ctx->kbState][key];
    KbPress press = kbPress(ctx->kbState, intoReport ? 0 : ctx->kbMods, code);
    if (intoReport) {
        press.mods = 0;
        press.codeMods = 0;
    }
    if (press.code > 0) {
        f->out[IN_KEY] = (float)press.code;
        f->out[IN_KEY_MODS] = (float)press.codeMods;
    }
    if (press.mods != ctx->kbMods) {
        LOGI("keyboard modifiers %d -> %d%s", ctx->kbMods, press.mods,
             press.code > 0 ? ", let go after the key" : "");
    }
    ctx->kbState = press.sheet;
    ctx->kbMods = press.mods;
    if (press.hide) {
        ctx->kbOpen = 0;
        LOGI("keyboard closed");
    }
}

// A press on a part of the report sheet. A field takes the keys, bringing
// the keyboard back if it was hidden. Send goes only once Java has said the
// note and the address will do, and closes the sheet along with Cancel.
static void pressReport(XrCtx* ctx, InputFrame* f, int zone) {
    if (zone == REPORT_ZONE_NONE || (zone == REPORT_ZONE_SEND && !ctx->reportSendReady)) {
        if (zone == REPORT_ZONE_SEND) {
            LOGI("report send pressed before the note will do");
        }
        return;
    }
    ctx->clickPending = 1;
    f->out[IN_REPORT] = (float)zone;
    if (zone == REPORT_ZONE_NOTE || zone == REPORT_ZONE_EMAIL) {
        if (!ctx->kbOpen) {
            ctx->kbOpen = 1;
            ctx->kbState = KB_STATE_LOWER;
            ctx->kbPose = kbPanelPose(ctx, &ctx->kbW, &ctx->kbH);
        }
        LOGI("report field %s takes the keys", zone == REPORT_ZONE_NOTE ? "note" : "address");
        return;
    }
    ctx->reportOpen = 0;
    ctx->kbOpen = 0;
    LOGEV("report sheet %s", zone == REPORT_ZONE_SEND ? "sent" : "cancelled");
}

// A press on a slider. The eyes only choose the row, so a gaze press hands the
// drag to the hand that pinched and remembers where the thumb was put.
static void cogStartDrag(XrCtx* ctx, InputFrame* f, int h, int face, int row, float pu,
                         float pv) {
    ctx->cogDragByGaze = 0;
    ctx->cogDragHand = h;
    ctx->cogDragSizeActive = 0;
    if (sessionHasPalette(ctx) && face == COG_TAB_SCREEN && row == COG_SLIDER_SIZE) {
        Vec3 headRef = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
        float d = screenDistanceFrom(ctx->screenPose, headRef);
        int curved = effectiveCurvature(ctx) > SCREEN_CURVE_EPS && ctx->cylinderSupported;
        ctx->cogDragStartFov = screenFovFromPlacement(ctx->screenWidth, d, ctx->screenRadius,
                                                      curved);
        ctx->cogDragStartT = cogRunPlace(pu);
        ctx->cogDragSizeActive = 1;
    }
    if (h == SRC_GAZE) {
        Vec3 target = screenPoint(pu, pv, ctx->cogPose, ctx->cogW, ctx->cogH, 0.0f, 0);
        int hand = gazeDragHand(ctx, f->aimPoses, f->aimValid, target,
                                &ctx->cogDragHandStart, &ctx->cogDragScale);
        if (hand < 0) {
            // No hand to carry it, so the press sets the value where it
            // landed and the drag ends on the next frame, which is what
            // writes the value
            ctx->cogDragHand = -1;
            ctx->cogDragSlider = row;
            ctx->cogDragFace = face;
            cogApplySlider(ctx, face, row, pu);
            return;
        }
        ctx->cogDragByGaze = 1;
        ctx->cogDragHand = hand;
        ctx->cogDragStartU = pu;
        dragRampStart(&ctx->cogDragRamp, f->now);
        LOGI("gaze drag: slider %d by hand %d, scale %.2f", row, hand, ctx->cogDragScale);
    }
    ctx->cogDragSlider = row;
    ctx->cogDragFace = face;
    // Jumps to where the press landed rather than waiting for the first bit
    // of movement
    cogApplySlider(ctx, face, row, pu);
}

// Modal in the same way the grid is, and against the pose frozen when
// it opened rather than wherever the screen has since been dragged to
static void updateCogPanel(XrCtx* ctx, InputFrame* f) {
    f->hover = HOVER_COGPANEL;
    f->hand = -1;
    int face = cogFace(ctx);

    // A drag keeps the hand that started it, and keeps it even once the
    // ray has wandered off the panel, so a slider can be run to either end
    // in one go. The display and Room tabs are cells apart from their tracks.
    if (ctx->cogDragSlider >= 0 && ctx->cogDragFace != face) {
        // A room came or went mid drag, which only a debug property can do,
        // and the row under the thumb is another row now
        cogDragEnded(ctx, f->out);
    }
    else if (ctx->cogDragSlider >= 0 && cogRowIsTrack(face, ctx->cogDragSlider)) {
        int h = ctx->cogDragHand;
        float pu = 0.0f, pv = 0.0f;
        int held = h >= 0 && ctx->triggerDown[h]
                && (f->aimValid[h] || (ctx->cogDragByGaze && pinchTracked(ctx, h)));
        if (held && ctx->cogDragByGaze) {
            // The eyes picked the row, the hand runs the thumb along it: its
            // travel across the panel's own width, past a dead zone, since at
            // the gearing a far panel asks for a shaking pinch would slide it
            Vec3 travel = vecSub(gazeHandPos(ctx, f->aimPoses, h), ctx->cogDragHandStart);
            Vec3 carry = gazeDragCarry(ctx, &ctx->cogDragRamp,
                                       dragDeadZone(travel, GAZE_DRAG_DEAD_M), f->now);
            Vec3 xAxis = { 1.0f, 0.0f, 0.0f };
            Vec3 right = quatRotate(ctx->cogPose.orientation, xAxis);
            pu = ctx->cogDragStartU + vecDot(carry, right) * ctx->cogDragScale / ctx->cogW;
            if (pu < 0.0f) pu = 0.0f;
            if (pu > 1.0f) pu = 1.0f;
            pv = cogRowV(face, ctx->cogDragSlider);
        }
        else if (held) {
            held = screenProject(f->aimPoses[h], ctx->cogPose, ctx->cogW, ctx->cogH,
                                 0.0f, 0, &pu, &pv);
        }
        if (held) {
            // Still the eyes' drag as far as the rest of the frame goes, so no
            // ray is drawn out of the hand that happens to be carrying it
            f->hand = ctx->cogDragByGaze ? SRC_GAZE : h;
            f->hitU[f->hand] = pu;
            f->hitV[f->hand] = pv;
            ctx->cogHoverSlider = ctx->cogDragSlider;
            cogApplySlider(ctx, face, ctx->cogDragSlider, pu);
        }
        else {
            cogDragEnded(ctx, f->out);
        }
    }

    for (int h = 0; f->hand < 0 && h < SRC_COUNT; h++) {
        float pu, pv;
        if (!canPoint(ctx, f, h)) {
            continue;
        }
        if (!screenProject(f->aimPoses[h], ctx->cogPose, ctx->cogW, ctx->cogH,
                           0.0f, 0, &pu, &pv)) {
            continue;
        }
        if (pu < 0.0f || pu > 1.0f || pv < 0.0f || pv > 1.0f) {
            continue;
        }
        f->hand = h;
        f->hitU[h] = pu;
        f->hitV[h] = pv;

        // The tab bar runs across the top, one even slot per tab. A press
        // up here changes tab and reaches nothing else.
        if (pv < COG_TAB_BAR_B) {
            if (ctx->triggerEdge[h]) {
                int t = (int)(pu * COG_TAB_COUNT);
                if (t >= COG_TAB_COUNT) t = COG_TAB_COUNT - 1;
                ctx->cogTab = t;
                ctx->clickPending = 1;
                ctx->cogDragSlider = -1;
                ctx->cogDragHand = -1;
                ctx->cogDragFace = -1;
                ctx->cogDragByGaze = 0;
            }
            break;
        }

        // A row that can do nothing here is drawn greyed, and the ray
        // passes over it as if it were not there
        int rowCount = cogTabRowCount(face);
        int row = -1;
        for (int s = 0; s < rowCount; s++) {
            if (!cogRowLive(ctx, face, s)) {
                continue;
            }
            if (fabsf(pv - cogRowV(face, s)) < cogRowHalf(face)) {
                row = s;
                break;
            }
        }

        if (row >= 0 && !cogRowIsTrack(face, row)) {
            // Cells, so a press picks one rather than starting a drag
            int cell = cogCellAt(pu, cogRowCells(face, row));
            ctx->cogHoverSlider = cell >= 0 ? row : -1;
            ctx->cogHoverCell = cell;
            if (cell >= 0 && ctx->triggerEdge[h]) {
                cogApplyCell(ctx, face, row, cell, f->out);
                ctx->clickPending = 1;
            }
            break;
        }

        // Sliders: a step button at each end, then the run between them,
        // which stops where a button starts so a press on one is never a
        // jump along the track
        int part = row >= 0 ? cogTrackPart(pu) : TRACK_PART_NONE;
        if (part == TRACK_PART_NONE) {
            row = -1;
        }
        ctx->cogHoverSlider = row;
        if (part == TRACK_PART_DOWN || part == TRACK_PART_UP) {
            int dir = part == TRACK_PART_UP ? 1 : -1;
            ctx->cogHoverStep = dir;
            if (ctx->triggerEdge[h]) {
                cogStepTrack(ctx, face, row, dir, f->out);
                ctx->clickPending = 1;
            }
            break;
        }

        // depth3d: tab 4 carries stream quick-menu cell rows (handled above when
        // !localMedia) and no reset or external report buttons.
        if (face == COG_TAB_ABOUT) {
            ctx->cogReportHot = 0;
            break;
        }

        // The screen, 3D and Picture tabs have a reset button under their
        // rows
        int onReset = (face == COG_TAB_SCREEN || face == COG_TAB_3D || face == COG_TAB_PICTURE)
                && pu >= COG_RESET_L && pu <= COG_RESET_R
                && pv >= COG_RESET_T && pv <= COG_RESET_B;
        if (onReset && ctx->triggerEdge[h]) {
            ctx->clickPending = 1;
        }
        if (onReset && ctx->triggerEdge[h] && face == COG_TAB_3D) {
            // The running model's own pair, handed down when the session
            // started, so the button works the same way whatever the
            // preferences were left on. Still allowed while stereo is off,
            // where it does no harm and keeps the button from being a dead
            // rectangle.
            ctx->panelSeparation = ctx->defaultSeparation;
            ctx->separationCurrent = ctx->defaultSeparation;
            ctx->convergence = ctx->defaultConvergence;
            storeAtomicFloat(&ctx->userConvergenceBits, ctx->convergence, memory_order_relaxed);
            ctx->warpRedraw = 1;
            f->out[IN_SETTING] = (float)SETTING_RESET_3D;
            f->out[IN_SETTING_VALUE] = 0.0f;
            LOGEV("3d settings reset from the panel to separation %d, convergence %d",
                  separationUnits(ctx->defaultSeparation),
                  (int)roundf(ctx->defaultConvergence * 100.0f));
        }
        else if (onReset && ctx->triggerEdge[h] && face == COG_TAB_PICTURE) {
            // All four at once, written by the same road
            pictureReset(ctx);
            f->out[IN_SETTING] = (float)SETTING_RESET_PICTURE;
            f->out[IN_SETTING_VALUE] = 0.0f;
        }
        else if (onReset && ctx->triggerEdge[h]) {
            // Hands the curve back to the preference and drops the
            // placement, which is all it takes: updatePlacement reseeds
            // from the preferences on the next frame and marks the pose
            // dirty itself, so the reset persists with nothing else to do.
            // The panel stays open so the jump is visible.
            ctx->panelCurve = -1.0f;
            ctx->placementValid = 0;
            LOGI("screen placement reset from the panel");
        }
        else if (row >= 0 && ctx->triggerEdge[h]) {
            cogStartDrag(ctx, f, h, face, row, pu, pv);
            ctx->clickPending = 1;
        }
    }

    // A press that lands off the panel closes it, which is also how the
    // cog button shuts what it opened. One inside that hits nothing is
    // swallowed, so a near miss does not put the panel away.
    if (f->hand < 0) {
        for (int h = 0; h < SRC_COUNT; h++) {
            if (ctx->triggerEdge[h]) {
                ctx->cogOpen = 0;
                swallowTrigger(ctx, h);
            }
        }
    }
}

// Modal like the grid and the panel, and against the pose frozen when
// it opened. Ending the stream is not something to do by accident, so
// nothing outside the prompt is reachable while it is up.
static void updateExitPrompt(XrCtx* ctx, InputFrame* f) {
    f->hover = HOVER_EXITPROMPT;
    f->hand = -1;

    for (int h = 0; h < SRC_COUNT; h++) {
        float pu, pv;
        if (!canPoint(ctx, f, h)) {
            continue;
        }
        if (!screenProject(f->aimPoses[h], ctx->exitPose, ctx->exitW, ctx->exitH,
                           0.0f, 0, &pu, &pv)) {
            continue;
        }
        if (pu < 0.0f || pu > 1.0f || pv < 0.0f || pv > 1.0f) {
            continue;
        }
        f->hand = h;
        f->hitU[h] = pu;
        f->hitV[h] = pv;
        ctx->exitHoverZone = exitPromptZone(pu, pv);

        if (ctx->triggerEdge[h]) {
            // The two buttons tick, and the rest of the sheet only closes it
            if (ctx->exitHoverZone != EXIT_ZONE_NONE) {
                ctx->clickPending = 1;
            }
            if (ctx->exitHoverZone == EXIT_ZONE_EXIT) {
                // Said once. Java takes the session down from here, and
                // the prompt closes either way so a refused exit leaves
                // the button usable.
                f->out[IN_EXIT] = 1.0f;
                LOGI("exit confirmed from the prompt");
            }
            ctx->exitConfirmOpen = 0;
            swallowTrigger(ctx, h);
        }
        break;
    }

    // A press anywhere off the sheet puts it away, the way one off the
    // grid closes that
    if (f->hand < 0) {
        for (int h = 0; h < SRC_COUNT; h++) {
            if (ctx->triggerEdge[h]) {
                ctx->exitConfirmOpen = 0;
                swallowTrigger(ctx, h);
            }
        }
    }
}

// Modal like the prompt, but with the keyboard under it reachable too, since
// that is what fills it in. Keys go to Java in the key slot as ever, and Java
// puts them in the field that has them rather than sending them to the host.
// Losing a typed note to a stray press would be worse than the other panels'
// way of closing on one, so only Cancel and Send put it away.
static void updateReport(XrCtx* ctx, InputFrame* f) {
    f->hover = HOVER_REPORT;
    f->hand = -1;

    for (int h = 0; h < SRC_COUNT; h++) {
        float pu, pv;
        if (!canPoint(ctx, f, h)) {
            continue;
        }
        if (screenProject(f->aimPoses[h], ctx->reportPose, ctx->reportW, ctx->reportH,
                          0.0f, 0, &pu, &pv)
                && pu >= 0.0f && pu <= 1.0f && pv >= 0.0f && pv <= 1.0f) {
            f->hand = h;
            f->hitU[h] = pu;
            f->hitV[h] = pv;
            ctx->reportHoverZone = reportZone(pu, pv);
            if (ctx->triggerEdge[h]) {
                pressReport(ctx, f, ctx->reportHoverZone);
                swallowTrigger(ctx, h);
            }
            break;
        }
        // The keyboard under it, which this source's hover already found
        if (ctx->kbOpen && f->hovers[h] == HOVER_KBPANEL) {
            f->hand = h;
            f->hover = HOVER_KBPANEL;
            int key = kbKeyAt(ctx, f->hitU[h], f->hitV[h]);
            ctx->kbHoverKey = key;
            ctx->kbKeyDown = key >= 0 && ctx->triggerDown[h];
            if (key >= 0 && ctx->triggerEdge[h]) {
                ctx->clickPending = 1;
                pressKey(ctx, f, key, 1);
                swallowTrigger(ctx, h);
            }
            break;
        }
    }

    // Anywhere else a press does nothing, and reaches nothing behind
    if (f->hand < 0) {
        for (int h = 0; h < SRC_COUNT; h++) {
            if (ctx->triggerEdge[h]) {
                swallowTrigger(ctx, h);
            }
        }
    }
}

// The hand lock hint comes up the first time in a session a hand is doing the
// pointing, once it has for a moment, with nothing else up, nothing held and
// the hands not locked, and only once its art has arrived: a modal nobody can
// see would eat every press
static void updateHintOpening(XrCtx* ctx, InputFrame* f) {
    if (!ctx->hintWanted || ctx->hintShown || !ctx->hintReady) {
        return;
    }
    int hand = -1;
    for (int h = 0; h < HAND_COUNT && hand < 0; h++) {
        if (ctx->usingHands[h] && f->aimValid[h] && !f->pinchOnly[h]) {
            hand = h;
        }
    }
    int clear = !panelUp(ctx) && !ctx->panelFadingOut && !ctx->handsLocked
            && !ctx->controllerAwake && !pressHeld(ctx);
    if (hand < 0 || !clear) {
        ctx->hintPointingNs = 0;
        return;
    }
    if (ctx->hintPointingNs == 0) {
        ctx->hintPointingNs = f->now;
    }
    if (f->now - ctx->hintPointingNs < HINT_POINTING_NS) {
        return;
    }
    ctx->hintOpen = 1;
    ctx->hintShown = 1;
    ctx->hintHoverZone = HINT_ZONE_NONE;
    ctx->hintPose = handHintPose(ctx, &ctx->hintW, &ctx->hintH);
    // The press that puts it away wants a ray to aim with
    ctx->pointerAwake = 1;
    ctx->stillFor = 0.0f;
    LOGEV("hand lock hint up: hand %d is pointing", hand);
}

// Modal like the exit prompt, against the pose frozen when it opened. All it
// asks is to be read, so any press puts it away: on "Don't show this again"
// for good, anywhere else for this session.
static void updateHandHint(XrCtx* ctx, InputFrame* f) {
    f->hover = HOVER_HINT;
    f->hand = -1;
    int zone = HINT_ZONE_NONE;
    for (int h = 0; h < SRC_COUNT; h++) {
        float pu, pv;
        if (!canPoint(ctx, f, h)) {
            continue;
        }
        if (!screenProject(f->aimPoses[h], ctx->hintPose, ctx->hintW, ctx->hintH,
                           0.0f, 0, &pu, &pv)) {
            continue;
        }
        if (pu < 0.0f || pu > 1.0f || pv < 0.0f || pv > 1.0f) {
            continue;
        }
        f->hand = h;
        f->hitU[h] = pu;
        f->hitV[h] = pv;
        zone = handHintZone(pu, pv);
        break;
    }
    ctx->hintHoverZone = zone;

    // The source on the sheet first, so a pinch the eyes aimed at a button
    // lands on it rather than reading as a press off it from the hand
    int pressed = f->hand >= 0 && ctx->triggerEdge[f->hand] ? f->hand : -1;
    for (int h = 0; h < SRC_COUNT && pressed < 0; h++) {
        if (ctx->triggerEdge[h]) {
            pressed = h;
        }
    }
    if (pressed < 0) {
        return;
    }
    int on = pressed == f->hand ? zone : HINT_ZONE_NONE;
    if (on != HINT_ZONE_NONE) {
        ctx->clickPending = 1;
    }
    closeHandHint(ctx, f, on == HINT_ZONE_NEVER,
                  on == HINT_ZONE_NEVER ? "\"Don't show this again\""
                  : on == HINT_ZONE_OK ? "OK" : "a press off its buttons");
    // The press was the sheet's, not the host's behind it
    for (int h = 0; h < SRC_COUNT; h++) {
        if (ctx->triggerEdge[h]) {
            swallowTrigger(ctx, h);
        }
    }
}

// Lights whichever piece of furniture the ray is on, and acts on a press there.
// A press on any of them, a key included, ticks.
static void updateFurniture(XrCtx* ctx, InputFrame* f) {
    int pressed = f->hand >= 0 && ctx->triggerEdge[f->hand];
    if (pressed && (f->hover == HOVER_ENVBUTTON || f->hover == HOVER_COGBUTTON
            || f->hover == HOVER_KBBUTTON || f->hover == HOVER_EXITBUTTON
            || f->hover == HOVER_STEREOBUTTON || f->hover == HOVER_RAYBUTTON
            || f->hover == HOVER_AIMBUTTON || f->hover == HOVER_PADBUTTON
            || (f->hover == HOVER_KBPANEL
                && kbKeyAt(ctx, f->hitU[f->hand], f->hitV[f->hand]) >= 0))) {
        ctx->clickPending = 1;
    }
    if (f->hover == HOVER_ENVBUTTON) {
        ctx->envButtonHot = 1;
        if (ctx->triggerEdge[f->hand]) {
            ctx->pickerOpen = 1;
        }
    }
    else if (f->hover == HOVER_COGBUTTON) {
        ctx->cogButtonHot = 1;
        if (ctx->triggerEdge[f->hand]) {
            ctx->cogOpen = !ctx->cogOpen;
            if (ctx->cogOpen) {
                // Always opens on the first tab, so the button does the same
                // thing every time
                ctx->cogTab = COG_TAB_SCREEN;
                ctx->cogPose = cogPanelPose(ctx, &ctx->cogW, &ctx->cogH);
            }
        }
    }
    else if (f->hover == HOVER_KBBUTTON) {
        ctx->kbButtonHot = 1;
        if (ctx->triggerEdge[f->hand]) {
            ctx->kbOpen = !ctx->kbOpen;
            if (ctx->kbOpen) {
                // Always comes up in lowercase, so the first key is where the
                // eye expects it however it was left last time
                ctx->kbState = KB_STATE_LOWER;
                ctx->kbPose = kbPanelPose(ctx, &ctx->kbW, &ctx->kbH);
            }
            LOGI("keyboard %s", ctx->kbOpen ? "open" : "closed");
        }
    }
    else if (f->hover == HOVER_EXITBUTTON) {
        ctx->exitButtonHot = 1;
        if (ctx->triggerEdge[f->hand]) {
            ctx->exitConfirmOpen = 1;
            ctx->exitHoverZone = EXIT_ZONE_NONE;
            ctx->exitPose = exitPromptPose(ctx, &ctx->exitW, &ctx->exitH);
            // The press belonged to the button, not to the host behind it
            swallowTrigger(ctx, f->hand);
            LOGI("exit prompt open");
        }
    }
    else if (f->hover == HOVER_STEREOBUTTON) {
        ctx->stereoButtonHot = 1;
        if (ctx->triggerEdge[f->hand]) {
            setStereoLive(ctx, !ctx->stereoLive, "the bar button");
            // The 3D tab rings its switch, but from the bar the only sign
            // is the picture going flat, which is easy to miss
            noticePush(&ctx->notices, ctx->stereoLive ? TOAST_3D_ON : TOAST_3D_OFF, 0);
        }
    }
    else if (f->hover == HOVER_RAYBUTTON) {
        ctx->rayButtonHot = 1;
        if (ctx->triggerEdge[f->hand]) {
            // The beam going or coming back under the hand is the feedback
            setRayOn(ctx, !raySwitchOn(ctx->raySetting, ctx->rayFlipped), "the bar button");
        }
    }
    else if (f->hover == HOVER_AIMBUTTON) {
        ctx->aimButtonHot = 1;
        if (ctx->triggerEdge[f->hand]) {
            int on = !headAimSwitchOn(ctx->headAimSetting, ctx->headAimFlipped);
            setHeadAimOn(ctx, on, "the bar button");
            // Nothing shows it until the head turns, by which time the game
            // has turned with it
            noticePush(&ctx->notices, on ? TOAST_HEAD_AIM_ON : TOAST_HEAD_AIM_OFF, 0);
        }
    }
    else if (f->hover == HOVER_PADBUTTON) {
        ctx->padButtonHot = 1;
        if (ctx->triggerEdge[f->hand]) {
            // Pressed with a controller this is the way into gamepad mode, the
            // press held back from the pad; the way out is the hands, the eyes
            // or the switch on the controllers. Says which with a toast.
            setPadMode(ctx, !ctx->padMode, "the bar button");
        }
    }
    else if (f->hover == HOVER_KBPANEL) {
        int key = kbKeyAt(ctx, f->hitU[f->hand], f->hitV[f->hand]);
        ctx->kbHoverKey = key;
        ctx->kbKeyDown = key >= 0 && ctx->triggerDown[f->hand];
        if (key >= 0 && ctx->triggerEdge[f->hand]) {
            pressKey(ctx, f, key, 0);
        }
    }
}

// A press that lands on nothing at all puts the keyboard away, the same way
// one off the grid or the settings panel closes those. Only empty ground
// counts: a press on the picture is a mouse click and stays one, and the
// furniture and the keys themselves keep their own meanings. Every source
// is checked rather than the one doing the pointing, so a second hand can
// dismiss it while the first is still on the screen.
static void dismissKeyboard(XrCtx* ctx, InputFrame* f) {
    if (ctx->kbOpen && !ctx->pickerOpen && !ctx->cogOpen && !ctx->exitConfirmOpen
            && !ctx->reportOpen && !ctx->hintOpen) {
        for (int h = 0; h < SRC_COUNT; h++) {
            if (!canPoint(ctx, f, h) || !ctx->triggerEdge[h]) {
                continue;
            }
            // The halo is the invisible fringe around the picture, so it reads
            // as empty space too
            if (f->hovers[h] == HOVER_NONE || f->hovers[h] == HOVER_HALO) {
                ctx->kbOpen = 0;
                swallowTrigger(ctx, h);
                LOGI("keyboard closed");
                break;
            }
        }
    }
}

// One line that says whether gaze is tracking, whether it is the thing
// doing the pointing, and whether a pinch is reaching us at all. Logged
// only when it changes, so it costs nothing while it sits still.
static void logInputSnapshot(XrCtx* ctx, InputFrame* f) {
    int snapshot = (f->aimValid[SRC_GAZE] ? 1 : 0) | (f->hand == SRC_GAZE ? 2 : 0)
            | ((ctx->triggerDown[HAND_LEFT] || ctx->triggerDown[HAND_RIGHT]) ? 4 : 0)
            | (ctx->pointerAwake ? 8 : 0);
    if (snapshot != ctx->lastSnapshot) {
        ctx->lastSnapshot = snapshot;
        LOGI("input: gaze tracked %d, pointing by gaze %d, pinch %d, awake %d",
             (snapshot & 1) != 0, (snapshot & 2) != 0, (snapshot & 4) != 0,
             (snapshot & 8) != 0);
    }
}

// Resolves read-only geometry of screenId (0 = primary, >= 1 = extra screen) in InputFrame.
static int readInputScreenGeom(const XrCtx* ctx, const InputFrame* f, int screenId,
                               XrPosef* outPose, float* outW, float* outH,
                               float* outR, int* outCurved) {
    if (screenId <= 0 || ctx->sessionKind != SESSION_KIND_DREAMA_HOST) {
        *outPose = f->screenPose;
        *outW = f->width;
        *outH = f->height;
        *outR = f->radius;
        *outCurved = f->curved;
        return 1;
    }
    for (int i = 0; i < f->extraLayoutCount; i++) {
        if (f->extraLayout[i].screenIndex == screenId) {
            *outPose = f->extraLayout[i].pose;
            *outW = f->extraLayout[i].width;
            *outH = f->extraLayout[i].height;
            *outR = f->extraLayout[i].radius;
            *outCurved = f->extraLayout[i].curved;
            return 1;
        }
    }
    *outPose = f->screenPose;
    *outW = f->width;
    *outH = f->height;
    *outR = f->radius;
    *outCurved = f->curved;
    return 0;
}

// Nothing goes to the host mid drag, and the ray ends on the handle
// being held rather than wherever it is now pointing
static void beamToHandle(XrCtx* ctx, InputFrame* f) {
    ctx->buttonsDown = 0;
    ctx->scrollCarry = 0.0f;
    ctx->filterU.valid = 0;
    ctx->filterV.valid = 0;

    if (f->headValid) {
        XrPosef tPose;
        float tW, tH, tR;
        int tCurved;
        readInputScreenGeom(ctx, f, ctx->activeScreenId, &tPose, &tW, &tH, &tR, &tCurved);

        Vec3 local;
        local.z = 0.0f;
        if (ctx->grabMode == GRAB_MOVE) {
            local.x = 0.0f;
            if (ctx->sessionKind == SESSION_KIND_DREAMA_HOST) {
                local.y = -(tH * 0.5f + HOST_BAR_DROP_FRAC * tW);
            }
            else {
                local.y = -(f->bar.height * 0.5f + BAR_DROP_FRAC * f->bar.width);
            }
        }
        else if (ctx->grabMode == GRAB_SPHERE) {
            local.x = 0.0f;
            local.y = 0.0f;
        }
        else {
            float side = (ctx->activeScreenId > 0 && ctx->sessionKind == SESSION_KIND_DREAMA_HOST)
                    ? (tW * CORNER_FRAC) : cornerSide(ctx);
            local.x = (ctx->grabOppX > 0.0f ? -0.5f : 0.5f) * (tW + side);
            local.y = (ctx->grabOppY > 0.0f ? -0.5f : 0.5f) * (tH + side);
        }
        curveLocal(&local, tR, tCurved, NULL);
        Vec3 handle = quatRotate(tPose.orientation, local);
        ctx->beamStart = f->aimPoses[ctx->grabHand].position;
        ctx->beamEnd.x = tPose.position.x + handle.x;
        ctx->beamEnd.y = tPose.position.y + handle.y;
        ctx->beamEnd.z = tPose.position.z + handle.z;
        ctx->beamVisible = 1;
        Vec3 end = { ctx->beamEnd.x, ctx->beamEnd.y, ctx->beamEnd.z };
        ctx->beamDotOnly = !beamEndAhead(f->aimPoses[ctx->grabHand], end);
    }
}

// Ends the ray on the furniture under it, whichever plane that sits on
static void beamToFurniture(XrCtx* ctx, InputFrame* f) {
    Vec3 end;
    int hitScreen = (f->hand >= 0 && f->hand < SRC_COUNT) ? f->hitScreen[f->hand] : 0;
    if (ctx->sessionKind == SESSION_KIND_DREAMA_HOST && hitScreen > 0
            && (f->hover == HOVER_BAR || f->hover == HOVER_CORNER || f->hover == HOVER_HALO)) {
        XrPosef tPose;
        float tW, tH, tR;
        int tCurved;
        readInputScreenGeom(ctx, f, hitScreen, &tPose, &tW, &tH, &tR, &tCurved);
        end = screenPoint(f->hitU[f->hand], f->hitV[f->hand], tPose, tW, tH, tR, tCurved);
    }
    else {
        end = furniturePoint(ctx, f->hover, f->hitU[f->hand], f->hitV[f->hand],
                             f->screenPose, f->height, f->radius, f->curved, &f->bar);
    }
    int palette = f->hover == HOVER_PALETTE || f->hover == HOVER_PALETTE_DEADZONE;
    ctx->beamStart = palette ? f->rawAimPoses[f->hand].position : f->aimPoses[f->hand].position;
    ctx->beamEnd.x = end.x;
    ctx->beamEnd.y = end.y;
    ctx->beamEnd.z = end.z;
    ctx->beamVisible = f->headValid;
    // The palette's near ray and poke have their own rules; the bar and the buttons share the
    // picture's plane, so the hand can be through them as through a near screen
    ctx->beamDotOnly = !palette && !beamEndAhead(f->aimPoses[f->hand], end);
}

// Smooths the hit point, hands it to Java and ends the ray on it
static void sendPointer(XrCtx* ctx, InputFrame* f, int hit) {
    if (!hit) {
        ctx->hoverScreenIndex = -1;
        return;
    }
    int hitScreen = (f->hand >= 0 && f->hand < SRC_COUNT) ? f->hitScreen[f->hand] : 0;
    ctx->hoverScreenIndex = hitScreen;
    // Filtering across a gap, a change of hands, or a screen switch would slide
    // the cursor in from wherever it used to be
    if (f->hand != ctx->lastHand || hitScreen != ctx->lastHitScreen
            || f->now - ctx->lastHitNs > POINTER_RESET_NS) {
        ctx->filterU.valid = 0;
        ctx->filterV.valid = 0;
    }
    ctx->lastHand = f->hand;
    ctx->lastHitScreen = hitScreen;
    ctx->lastHitNs = f->now;

    float u = euroFilter(&ctx->filterU, f->hitU[f->hand], f->dt, ctx->pointerMinCutoff,
                         ctx->pointerBeta);
    float v = euroFilter(&ctx->filterV, f->hitV[f->hand], f->dt, ctx->pointerMinCutoff,
                         ctx->pointerBeta);
    if (ctx->headAimActive) {
        // The head is turning the host's mouse, so a position from the ray
        // would fight it. The ray moves the cursor by how far its point moved
        // instead, on top of the head's turn.
        int dx, dy;
        pointerNudge(&ctx->headAimNudge, f->hand, u, v, ctx->inputFrames, ctx->videoWidth,
                     ctx->videoHeight, &dx, &dy);
        f->out[IN_MOUSE_DX] += (float)dx;
        f->out[IN_MOUSE_DY] += (float)dy;
    }
    else {
        f->out[IN_HIT] = 1.0f;
        f->out[IN_U] = u;
        f->out[IN_V] = v;
        f->out[IN_HIT_SCREEN] = (float)hitScreen;
    }

    // The ray is only drawn when it lands on something, which is what
    // makes a laser readable rather than a light show
    Vec3 endPoint;
    if (hitScreen > 0) {
        const XrMultiScreenPlacement* target = NULL;
        for (int i = 0; i < f->extraLayoutCount; i++) {
            if (f->extraLayout[i].screenIndex == hitScreen) {
                target = &f->extraLayout[i];
                break;
            }
        }
        if (target != NULL) {
            endPoint = screenPoint(u, v, target->pose, target->width, target->height,
                                   target->radius, target->curved);
        }
        else {
            endPoint = screenPoint(u, v, f->screenPose, f->width, f->height, f->radius,
                                   f->curved);
        }
    }
    else {
        endPoint = screenPoint(u, v, f->screenPose, f->width, f->height, f->radius,
                               f->curved);
    }
    ctx->beamStart = f->aimPoses[f->hand].position;
    ctx->beamEnd.x = endPoint.x;
    ctx->beamEnd.y = endPoint.y;
    ctx->beamEnd.z = endPoint.z;
    ctx->beamVisible = f->headValid;
    ctx->beamDotOnly = !beamEndAhead(f->aimPoses[f->hand], endPoint);
}

// Works out which host buttons are down, and logs each trigger transition
static void updateButtons(XrCtx* ctx, InputFrame* f, int hit, int suppressLeft,
                          int suppressMiddle) {
    int mask = 0;
    if (!suppressLeft) {
        for (int h = 0; h < HAND_COUNT; h++) {
            // Per hand rather than either hand, so a trigger spent on the grid or a
            // panel is out of the count while the other one still clicks
            if (ctx->triggerDown[h] && !ctx->triggerSwallowed[h]) {
                mask |= VR_BUTTON_LEFT;
            }
        }
    }
    // Only a controller has these, and in gamepad mode they are the pad's
    if (!ctx->padMode && actionBool(ctx, ctx->rightClickAction, -1)) {
        mask |= VR_BUTTON_RIGHT;
    }
    int middleRaw = !ctx->padMode && actionBool(ctx, ctx->middleClickAction, -1);
    if (!middleRaw) {
        ctx->middleSwallowed = 0;
    }
    if (suppressMiddle) {
        ctx->middleSwallowed = 1;
    }
    if (middleRaw && !ctx->middleSwallowed) {
        mask |= VR_BUTTON_MIDDLE;
    }
    // A press only counts while aimed at the screen, but a release always
    // does, so walking the pointer off the edge mid drag still lets go
    ctx->buttonsDown = (ctx->buttonsDown & mask) | (hit ? mask : 0);
    f->out[IN_BUTTONS] = (float)ctx->buttonsDown;

    // Diagnostics for the click path, one line per transition, so an ordinary
    // click costs two. A release carries the low water mark of the analog
    // value and how many frames it spent under the press threshold, which is
    // what tells a genuine pair of taps from two that merged into one press.
    int rawNow = ctx->triggerDown[HAND_LEFT] || ctx->triggerDown[HAND_RIGHT];
    int leftNow = (ctx->buttonsDown & VR_BUTTON_LEFT) ? 1 : 0;
    if (rawNow != ctx->trigLogRaw || leftNow != ctx->trigLogLeft
            || ctx->triggerDown[HAND_LEFT] != ctx->trigLogDown[HAND_LEFT]
            || ctx->triggerDown[HAND_RIGHT] != ctx->trigLogDown[HAND_RIGHT]) {
        char rel[80];
        rel[0] = '\0';
        for (int h = 0; h < HAND_COUNT; h++) {
            if (ctx->trigLogDown[h] && !ctx->triggerDown[h]) {
                snprintf(rel, sizeof(rel),
                         " up hand=%d holdMin=%.2f dipFrames=%d retaps=%d",
                         h, ctx->triggerHoldMin[h], ctx->triggerDipFrames[h],
                         ctx->triggerRetaps[h]);
            }
        }
        LOGI("trig: raw=%d%d val=%.2f,%.2f swal=%d%d edge=%d%d hit=%d awake=%d left=%d%s",
             ctx->triggerDown[HAND_LEFT], ctx->triggerDown[HAND_RIGHT],
             ctx->triggerValue[HAND_LEFT], ctx->triggerValue[HAND_RIGHT],
             ctx->triggerSwallowed[HAND_LEFT], ctx->triggerSwallowed[HAND_RIGHT],
             ctx->triggerEdge[HAND_LEFT], ctx->triggerEdge[HAND_RIGHT],
             hit ? 1 : 0, ctx->pointerAwake, leftNow, rel);

        ctx->trigLogRaw = rawNow;
        ctx->trigLogLeft = leftNow;
        ctx->trigLogDown[HAND_LEFT] = ctx->triggerDown[HAND_LEFT];
        ctx->trigLogDown[HAND_RIGHT] = ctx->triggerDown[HAND_RIGHT];
    }
}

// Winds the thumbstick into scroll clicks while the pointer is on the picture.
// With the pause off it scrolls with the ray off the picture as well, wherever
// the host's cursor was left, the way a wheel does, as long as the ray is not
// on something of ours. In Dreama Host sessions the palette hand's stick owns
// tab/page navigation while the palette is open, and hovering or adjusting the
// palette suppresses host scroll altogether.
static void updateScroll(XrCtx* ctx, InputFrame* f, int hit) {
    // Thumbstick Y adjusts 3D box height during passthrough-window editing;
    // never let it scroll the remote desktop behind it.
    if (ctx->ptWinEdit.mode != PT_EDIT_OFF) {
        ctx->scrollCarry = 0.0f;
        f->out[IN_SCROLL] = 0.0f;
        return;
    }
    // While holding trigger on a Dreama Host screen with trigger+stick adjust armed,
    // reserve the thumbstick for screen adjustment so nudging past 0.20 never fires a
    // stray host scroll click before screen adjust engages at 0.25.
    if (ctx->sessionKind == SESSION_KIND_DREAMA_HOST && ctx->triggerScreenAdjustOn
            && (ctx->screenCtrl.trigState == SCREEN_HOLD_ON_SCREEN
                || ctx->screenCtrl.trigState == SCREEN_HOLD_HINTED
                || ctx->screenCtrl.trigState == SCREEN_HOLD_ADJUSTING)) {
        ctx->scrollCarry = 0.0f;
        f->out[IN_SCROLL] = 0.0f;
        return;
    }
    int paletteOpen = ctx->palette.open && ctx->palettePose.visible;
    int paletteBusy = sessionHasPalette(ctx)
            && (ctx->palette.dragging || ctx->paletteSliderDragging);
    int scrollHand = screenRemoteDesktopScrollHand(sessionHasPalette(ctx), paletteOpen,
                                                   paletteOpHand(&ctx->palette), f->hover,
                                                   paletteBusy, ctx->screenCtrl.adjustActive);
    // The sticks are the pad's in gamepad mode, and pressed in for the
    // gamepad shortcut they scroll nothing
    XrVector2f stick = { 0.0f, 0.0f };
    if (scrollHand != -2 && !ctx->padMode && !chordHasStickClick(ctx)) {
        stick = actionVec2(ctx, ctx->scrollAction, scrollHand);
    }
    int offPicture = scrollHand != -2 && !ctx->pointerSleepOn
            && (f->hover == HOVER_NONE || f->hover == HOVER_HALO);
    if (scrollHand != -2 && (hit || offPicture) && fabsf(stick.y) > SCROLL_DEADZONE) {
        float past = (fabsf(stick.y) - SCROLL_DEADZONE) / (1.0f - SCROLL_DEADZONE);
        ctx->scrollCarry += copysignf(past * SCROLL_CLICKS_PER_SEC * f->dt, stick.y);
    }
    else {
        ctx->scrollCarry = 0.0f;
    }
    float clicks = truncf(ctx->scrollCarry);
    ctx->scrollCarry -= clicks;
    f->out[IN_SCROLL] = clicks;
}

// Aimed at nothing at all, so the ray runs off into the room rather than
// blinking out. A laser that comes and goes is harder to aim than one that
// always shows where the hand is looking, so the only thing that retires it
// is the controller being put down. Round the viewer it is short and fades
// out (pointerFreeBeamLengthM): the picture there is no surface, and a ray
// running on for metres looked as if it landed on one.
static void beamIntoRoom(XrCtx* ctx, InputFrame* f) {
    if (!ctx->beamVisible && ctx->pointerAwake && f->headValid && !ctx->beamGaze) {
        int free = f->hand;
        if (free < 0) {
            // Never a hand that only pinches, nor a controller lying down
            // while the eyes point
            free = canPoint(ctx, f, HAND_RIGHT) ? HAND_RIGHT
                    : (canPoint(ctx, f, HAND_LEFT) ? HAND_LEFT : -1);
        }
        if (free >= 0) {
            Vec3 forward = { 0.0f, 0.0f, -1.0f };
            Vec3 d = quatRotate(f->aimPoses[free].orientation, forward);
            float reach = pointerFreeBeamLengthM(ctx->localMedia && immersiveActive(ctx));
            ctx->beamStart = f->aimPoses[free].position;
            ctx->beamEnd.x = ctx->beamStart.x + d.x * reach;
            ctx->beamEnd.y = ctx->beamStart.y + d.y * reach;
            ctx->beamEnd.z = ctx->beamStart.z + d.z * reach;
            ctx->beamVisible = 1;
            ctx->beamDotOnly = 0;
            // No target, so no cursor. The dot is what says a click would
            // land somewhere.
            ctx->beamFree = 1;
        }
    }
}

// The head's yaw against the screen, which the virtual surround turns its
// speakers by so the sound stays with the picture. A screen locked to the head
// turns with it, so there the answer is always 0; a room hangs the picture on
// its wall whatever the lock says. A frame that cannot place the head keeps
// the last answer rather than snapping the sound back to the front.
static void updateAudioYaw(XrCtx* ctx, int headLocked) {
    // Round the viewer the sound stays with the picture's middle, which never
    // follows the head whatever the lock says
    int imm = immersiveActive(ctx);
    if (headLocked && !roomHangsPicture(ctx) && !imm) {
        ctx->audioYaw = 0.0f;
        return;
    }
    if (!ctx->sessionRunning || !ctx->placementValid) {
        return;
    }
    XrSpaceLocation head = { XR_TYPE_SPACE_LOCATION };
    if (XR_SUCCEEDED(xrLocateSpace(ctx->viewSpace, ctx->localSpace,
                                   ctx->predictedDisplayTime, &head))
            && (head.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0) {
        XrQuaternionf facing = imm ? immersivePanelPose(ctx, 0).orientation
                                   : ctx->screenPose.orientation;
        ctx->audioYaw = yawBetween(head.pose.orientation, facing);
    }
}

// What head aim is doing, as the log says it. A frame dropped for a jump or a
// recentre, or one turning slower than the dead zone, is still head aim on.
static int headAimDoing(int what) {
    return what == HEAD_AIM_OFF || what == HEAD_AIM_PAUSED || what == HEAD_AIM_LOST
            ? what : HEAD_AIM_SENT;
}

// Head aim: with the screen locked to the head, the head's turn since the last
// frame goes to the host as relative mouse motion, in IN_MOUSE_DX and DY.
// Measured off the head in the local space, since the screen turns with it.
// Ahead of the early returns in the input pass, as it needs neither the
// pointer nor the controllers, but paused while a panel is up, so the panel
// can be looked at without turning the game, and while the session is not
// focused or the splash is up.
static void updateHeadAim(XrCtx* ctx, int headLocked, float* out) {
    int active = headAimSwitchOn(ctx->headAimSetting, ctx->headAimFlipped) && headLocked
            && roomEffective(ctx) <= 0;
    int paused = !ctx->sessionRunning || ctx->sessionState != XR_SESSION_STATE_FOCUSED
            || ctx->splash.phase != SPLASH_GONE || !ctx->placementValid || panelUp(ctx);
    int tracked = 0;
    float yaw = 0.0f;
    float pitch = 0.0f;
    if (active && !paused) {
        // A held orientation is not a tracked one, and turning from it to the
        // real one when tracking comes back would read as a turn
        const XrSpaceLocationFlags needed = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT
                | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
        XrSpaceLocation head = { XR_TYPE_SPACE_LOCATION };
        tracked = XR_SUCCEEDED(xrLocateSpace(ctx->viewSpace, ctx->localSpace,
                                             ctx->predictedDisplayTime, &head))
                && (head.locationFlags & needed) == needed;
        if (tracked) {
            headAimAngles(head.pose.orientation, &yaw, &pitch);
        }
    }
    // Every frame up to the one shown once the recentre has landed is
    // dropped, whether or not head aim is on to see it
    int recentred = ctx->headAimRecentring;
    if (recentred && ctx->predictedDisplayTime >= ctx->headAimRecentreAt) {
        ctx->headAimRecentring = 0;
    }

    int dx = 0;
    int dy = 0;
    int what = headAimStep(&ctx->headAim, headAimBlocked(active, paused, tracked, recentred),
                           yaw, pitch, ctx->predictedDisplayTime,
                           (float)ctx->headAimSensitivity, (float)ctx->headAimDeadZone,
                           &dx, &dy);
    ctx->headAimActive = active;
    out[IN_HEAD_AIM] = active ? 1.0f : 0.0f;
    out[IN_MOUSE_DX] = (float)dx;
    out[IN_MOUSE_DY] = (float)dy;

    // On and off go in the file, the comings and goings in between only to
    // logcat, since a panel opening pauses it every time
    int doing = headAimDoing(what);
    if (doing != ctx->headAimSaid) {
        int wasOn = ctx->headAimSaid >= 0 && ctx->headAimSaid != HEAD_AIM_OFF;
        if (doing == HEAD_AIM_OFF) {
            if (wasOn) {
                LOGEV("head aim off");
            }
        }
        else {
            if (!wasOn) {
                LOGEV("head aim on: %d px a degree, dead zone %d deg/s",
                      ctx->headAimSensitivity, ctx->headAimDeadZone);
            }
            LOGI("head aim %s", doing == HEAD_AIM_SENT ? "measuring the head"
                                : doing == HEAD_AIM_PAUSED
                                ? "paused while a panel is up or the session is not focused"
                                : "waiting for the head to be tracked");
        }
        ctx->headAimSaid = doing;
        ctx->headAimSentX = 0;
        ctx->headAimSentY = 0;
        ctx->headAimCountNs = ctx->predictedDisplayTime;
    }
    if (what == HEAD_AIM_JUMPED) {
        LOGI("head aim dropped a frame turning faster than a head can");
    }
    if (doing == HEAD_AIM_SENT) {
        ctx->headAimSentX += dx;
        ctx->headAimSentY += dy;
        if (ctx->predictedDisplayTime - ctx->headAimCountNs >= HEAD_AIM_COUNT_NS) {
            if (ctx->headAimSentX != 0 || ctx->headAimSentY != 0) {
                LOGI("head aim moved the mouse %ld, %ld px in %.0f s", ctx->headAimSentX,
                     ctx->headAimSentY,
                     (ctx->predictedDisplayTime - ctx->headAimCountNs) / 1e9);
            }
            ctx->headAimSentX = 0;
            ctx->headAimSentY = 0;
            ctx->headAimCountNs = ctx->predictedDisplayTime;
        }
    }
}

// One controller as the pad reads it, all zero for a hand without one. Read
// whole in pointer mode too, since the shortcuts are made of its controls.
static void readPadHand(XrCtx* ctx, int h, PadHand* p) {
    memset(p, 0, sizeof(*p));
    if (ctx->profileKind[h] != PROFILE_CONTROLLER) {
        return;
    }
    p->grip = actionFloat(ctx, ctx->grabAction, h);
    p->menu = h == HAND_LEFT && actionBool(ctx, ctx->menuAction, h);
    p->trigger = actionFloat(ctx, ctx->triggerAction, h);
    XrVector2f stick = actionVec2(ctx, ctx->scrollAction, h);
    p->stickX = stick.x;
    p->stickY = stick.y;
    p->stickClick = actionBool(ctx, ctx->toggleAction, h);
    p->lower = actionBool(ctx, ctx->rightClickAction, h);
    p->upper = actionBool(ctx, ctx->middleClickAction, h);
}

// The pad is plugged in on the host in gamepad mode while a controller is in
// either hand. Put both down and the hands take over, and it comes out until
// one is picked up again.
static int padPlugged(XrCtx* ctx) {
    return ctx->padMode && (ctx->profileKind[HAND_LEFT] == PROFILE_CONTROLLER
                            || ctx->profileKind[HAND_RIGHT] == PROFILE_CONTROLLER);
}

// The pad as it goes to Java: at rest unless live, with anything still held
// from before it was live kept off until let go, and the comings and goings
// logged
static void settlePad(XrCtx* ctx, int plugged, int live, PadState* s, const char* why) {
    if (!plugged || !live) {
        padRest(s);
        if (plugged && !ctx->padResting) {
            LOGI("gamepad resting: %s", why);
        }
        ctx->padResting = 1;
    }
    else if (ctx->padResting) {
        // A press that was for a panel or for the switch, or for the pointer
        // before it, is not the game's
        ctx->padHeld = padHeldIn(s);
        ctx->padResting = 0;
        LOGI("gamepad live%s", ctx->padHeld != 0 ? ", holding back what is still down" : "");
    }
    padHoldBack(&ctx->padHeld, s);

    if (plugged != ctx->padAttached) {
        if (plugged) {
            LOGEV("gamepad plugged in: the controllers are one Xbox pad on the host");
        }
        else {
            LOGEV("gamepad unplugged: %s", ctx->padMode ? "no controller in either hand"
                                                        : "pointer mode");
        }
        ctx->padAttached = plugged;
    }
    // Only the buttons, since the sticks and triggers move every frame
    if (s->buttons != ctx->padButtonsSaid) {
        LOGI("gamepad buttons 0x%04x, triggers %d %d", s->buttons, s->leftTrigger,
             s->rightTrigger);
        ctx->padButtonsSaid = s->buttons;
    }
    ctx->pad = *s;
}

// Nothing is read this frame, so the pad lets go of everything and the switch
// starts again, but stays plugged in: a moment without focus is no reason for
// a game to lose its pad
static void restPad(XrCtx* ctx, const char* why) {
    PadState s;
    padRest(&s);
    padToggleReset(&ctx->padToggle);
    padChordReset(&ctx->padChord, ctx->padChord.parts);
    settlePad(ctx, padPlugged(ctx), 0, &s, why);
}

// One controller's vibration as the frame asks: a pulse at the host's level,
// or stopped. The first pulse on each controller after the host starts a
// rumble says how the runtime took it, and so does any failure.
static void hapticOut(XrCtx* ctx, int h, int action, float amp) {
    XrHapticActionInfo info = { XR_TYPE_HAPTIC_ACTION_INFO };
    info.action = ctx->hapticAction;
    info.subactionPath = ctx->handPaths[h];
    const char* side = h == HAND_LEFT ? "left" : "right";
    if (action == PAD_RUMBLE_APPLY) {
        XrHapticVibration vibration = { XR_TYPE_HAPTIC_VIBRATION };
        vibration.duration = PAD_RUMBLE_PULSE_NS;
        vibration.frequency = XR_FREQUENCY_UNSPECIFIED;
        vibration.amplitude = amp;
        XrResult res = xrApplyHapticFeedback(ctx->session, &info,
                                             (const XrHapticBaseHeader*)&vibration);
        ctx->rumblePulses++;
        if (!ctx->rumbleResultSaid[h]) {
            ctx->rumbleResultSaid[h] = 1;
            LOGI("rumble on the %s controller at %.2f for %ld ms: runtime said %s", side, amp,
                 (long)(PAD_RUMBLE_PULSE_NS / 1000000LL), xrResultName(res));
        }
        else if (XR_FAILED(res)) {
            LOGW("rumble pulse on the %s controller refused: %s", side, xrResultName(res));
        }
        return;
    }
    XrResult res = xrStopHapticFeedback(ctx->session, &info);
    LOGI("rumble stopped on the %s controller: runtime said %s", side, xrResultName(res));
}

// The host's rumble onto whichever controllers are the pad's this frame, live
// being 0 where nothing is read this frame, which stops them. What the host
// asked for stands while the pad is plugged in and goes when it comes out.
static void updateRumble(XrCtx* ctx, int live) {
    if (ctx->hapticAction == XR_NULL_HANDLE || !ctx->hapticBound) {
        return;
    }
    int on[HAND_COUNT];
    int action[HAND_COUNT];
    float amp[HAND_COUNT];
    for (int h = 0; h < HAND_COUNT; h++) {
        on[h] = live && ctx->padAttached && ctx->profileKind[h] == PROFILE_CONTROLLER;
    }
    padRumbleStep(&ctx->rumble, on, nowNs(), action, amp);
    for (int h = 0; h < HAND_COUNT; h++) {
        if (action[h] != PAD_RUMBLE_KEEP) {
            hapticOut(ctx, h, action[h], amp[h]);
        }
    }
    if (!ctx->padAttached && ctx->rumbleOn) {
        LOGI("rumble from the host dropped after %ld pulses: the pad is out", ctx->rumblePulses);
        ctx->rumbleOn = 0;
        padRumbleReset(&ctx->rumble);
    }
}

// Short single or double UI haptic pulses on the operating controller (§4.5, §6.12)
static void sendUiHapticPulse(XrCtx* ctx, int hand, int64_t durationNs, float amp) {
    if (hand < 0 || hand >= HAND_COUNT) {
        hand = HAND_RIGHT;
    }
    if (ctx->hapticAction == XR_NULL_HANDLE || !ctx->hapticBound || ctx->padAttached
            || ctx->profileKind[hand] != PROFILE_CONTROLLER) {
        return;
    }
    XrHapticActionInfo info = { XR_TYPE_HAPTIC_ACTION_INFO };
    info.action = ctx->hapticAction;
    info.subactionPath = ctx->handPaths[hand];
    XrHapticVibration vib = { XR_TYPE_HAPTIC_VIBRATION };
    vib.duration = durationNs;
    vib.frequency = XR_FREQUENCY_UNSPECIFIED;
    vib.amplitude = amp;
    xrApplyHapticFeedback(ctx->session, &info, (const XrHapticBaseHeader*)&vib);
}

static void applyUiHaptic(XrCtx* ctx, int hapticEvent, int hand, int64_t now) {
    if (ctx->uiHapticSecondAtNs != 0 && now >= ctx->uiHapticSecondAtNs) {
        int64_t dur = ctx->uiHapticSecondDurNs;
        float amp = ctx->uiHapticSecondAmp;
        int h2 = ctx->uiHapticSecondHand;
        ctx->uiHapticSecondAtNs = 0;
        sendUiHapticPulse(ctx, h2, dur, amp);
    }
    if (hapticEvent == SCREEN_HAPTIC_HINT) {
        sendUiHapticPulse(ctx, hand, (int64_t)SCREEN_HAPTIC_HINT_MS * 1000000LL,
                          SCREEN_HAPTIC_HINT_AMP);
    }
    else if (hapticEvent == SCREEN_HAPTIC_DETENT) {
        sendUiHapticPulse(ctx, hand, (int64_t)SCREEN_HAPTIC_DETENT_MS * 1000000LL,
                          SCREEN_HAPTIC_DETENT_AMP);
    }
    else if (hapticEvent == SCREEN_HAPTIC_LIMIT) {
        int64_t pulseNs = (int64_t)SCREEN_HAPTIC_LIMIT_MS * 1000000LL;
        sendUiHapticPulse(ctx, hand, pulseNs, SCREEN_HAPTIC_LIMIT_AMP);
        ctx->uiHapticSecondAtNs = now + pulseNs
                + (int64_t)SCREEN_HAPTIC_LIMIT_GAP_MS * 1000000LL;
        ctx->uiHapticSecondDurNs = pulseNs;
        ctx->uiHapticSecondAmp = SCREEN_HAPTIC_LIMIT_AMP;
        ctx->uiHapticSecondHand = hand;
    }
}

static void applyPaletteHaptic(XrCtx* ctx, int kind, int hand, int64_t now) {
    // §6.3: NEVER vibrate the palette mount hand while hand-mounted (avoids shaking the panel!)
    if (ctx->palette.open && !ctx->palette.pinned && hand == paletteMountHand(&ctx->palette)) {
        hand = paletteOpHand(&ctx->palette);
    }
    if (kind == PALETTE_HAPTIC_LAND) {
        sendUiHapticPulse(ctx, hand, (int64_t)PALETTE_HAPTIC_LAND_MS * 1000000LL,
                          PALETTE_HAPTIC_LAND_AMP);
    }
    else if (kind == PALETTE_HAPTIC_ROW) {
        sendUiHapticPulse(ctx, hand, (int64_t)PALETTE_HAPTIC_ROW_MS * 1000000LL,
                          PALETTE_HAPTIC_ROW_AMP);
    }
    else if (kind == PALETTE_HAPTIC_TICK) {
        sendUiHapticPulse(ctx, hand, (int64_t)PALETTE_HAPTIC_TICK_MS * 1000000LL,
                          PALETTE_HAPTIC_TICK_AMP);
    }
    else if (kind == PALETTE_HAPTIC_CLICK) {
        sendUiHapticPulse(ctx, hand, (int64_t)PALETTE_HAPTIC_CLICK_MS * 1000000LL,
                          PALETTE_HAPTIC_CLICK_AMP);
    }
    else if (kind == PALETTE_HAPTIC_DETENT) {
        sendUiHapticPulse(ctx, hand, (int64_t)PALETTE_HAPTIC_DETENT_MS * 1000000LL,
                          PALETTE_HAPTIC_DETENT_AMP);
    }
    else if (kind == PALETTE_HAPTIC_LIMIT) {
        int64_t pulseNs = (int64_t)PALETTE_HAPTIC_LIMIT_MS * 1000000LL;
        sendUiHapticPulse(ctx, hand, pulseNs, PALETTE_HAPTIC_LIMIT_AMP);
        ctx->uiHapticSecondAtNs = now + pulseNs
                + (int64_t)PALETTE_HAPTIC_LIMIT_GAP_MS * 1000000LL;
        ctx->uiHapticSecondDurNs = pulseNs;
        ctx->uiHapticSecondAmp = PALETTE_HAPTIC_LIMIT_AMP;
        ctx->uiHapticSecondHand = hand;
    }
}

// Mounts the hand palette from the mount controller's GRIP pose located in localSpace
// at predictedDisplayTime — matching xr_hand.c (handModelMatrix) and xr_controller.c
// (controllerModelMatrix) so the held card stays in millimetre-exact registration with
// the hand/controller model — falling back to AIM pose (reconstructed into grip frame
// via cached lastGripInAim or built-in aim->grip fallback) only if grip is not valid.
// Also logs the runtime's relative grip-in-aim transform once per session (and whenever
// debug.dreama.palette.gripmount changes).
static int locatePaletteMountPose(XrCtx* ctx, const InputFrame* f, int handTracking,
                                  XrPosef* outPose, int* outTracked, int* outPalmOpen) {
    memset(outPose, 0, sizeof(*outPose));
    outPose->orientation.w = 1.0f;
    *outTracked = 0;
    *outPalmOpen = 0;
    int palH = paletteMountHand(&ctx->palette);
    if (handTracking) {
        // P1: Hand-tracking palm-up mount is strictly behind debugHandRaiseEnabled (default OFF;
        // default hand-tracking mode keeps palette always-pinned, opened from 「调整」).
        if (ctx->palette.debugHandRaiseEnabled && ctx->palmValid[palH]) {
            *outPose = ctx->palmPose[palH];
            *outTracked = ctx->palmTracked[palH];
            *outPalmOpen = ctx->palmOpen[palH];
            return 1;
        }
        return 0;
    }
    if (ctx->profileKind[palH] != PROFILE_CONTROLLER) {
        return 0;
    }

    // 1. Primary: controller GRIP pose in localSpace at predictedDisplayTime
    int gripPoseOk = 0;
    int gripTracked = 0;
    XrPosef gripPoseLocal;
    XrPosef gripPoseInFrame;
    memset(&gripPoseLocal, 0, sizeof(gripPoseLocal));
    gripPoseLocal.orientation.w = 1.0f;
    if (ctx->gripSpaces[palH] != XR_NULL_HANDLE
            && actionPoseActive(ctx, ctx->gripAction, palH)) {
        XrSpaceLocation gripLoc = { XR_TYPE_SPACE_LOCATION };
        if (XR_SUCCEEDED(xrLocateSpace(ctx->gripSpaces[palH], ctx->localSpace,
                                       ctx->predictedDisplayTime, &gripLoc))) {
            int valid = 0, tracked = 0;
            int trackMode = paletteClassifyLocationFlagsForHand(
                    &ctx->palette.gripTrackLatch, palH, (uint64_t)gripLoc.locationFlags,
                    &valid, &tracked);
            if (trackMode != PALETTE_TRACK_MODE_NONE) {
                LOGI("depth3d: hand %d grip tracking mode: %s", palH,
                     trackMode == PALETTE_TRACK_MODE_TRACKED_BIT
                             ? "TRACKED bits active"
                             : "VALID-only fallback (no TRACKED bits seen yet)");
            }
            if (valid) {
                gripPoseLocal = gripLoc.pose;
                gripPoseInFrame = gripLoc.pose;
                if (intoFrame(&f->xform, &gripPoseInFrame)) {
                    gripPoseOk = 1;
                    gripTracked = tracked;
                }
            }
        }
    }

    if (gripPoseOk) {
        // Cache per-hand runtime grip-in-aim transform once per hand (for jump-free
        // grip->aim fallback) and log it once per session or on debug.dreama.palette.gripmount change.
        if ((!ctx->hasLastGripInAim[palH] || !ctx->gripInAimLogged || ctx->gripInAimLogPending)
                && ctx->aimSpaces[palH] != XR_NULL_HANDLE
                && actionPoseActive(ctx, ctx->aimAction, palH)) {
            XrSpaceLocation aimLoc = { XR_TYPE_SPACE_LOCATION };
            if (XR_SUCCEEDED(xrLocateSpace(ctx->aimSpaces[palH], ctx->localSpace,
                                           ctx->predictedDisplayTime, &aimLoc))) {
                int aValid = 0, aTracked = 0;
                paletteClassifyLocationFlags((uint64_t)aimLoc.locationFlags, &aValid, &aTracked);
                if (aValid) {
                    ctx->lastGripInAim[palH] = poseInFrame(aimLoc.pose, gripPoseLocal);
                    ctx->hasLastGripInAim[palH] = 1;
                    if (!ctx->gripInAimLogged || ctx->gripInAimLogPending) {
                        PaletteGripInAim gia;
                        paletteComputeGripInAim(aimLoc.pose, gripPoseLocal, &gia);
                        LOGEV("depth3d: grip-in-aim hand=%d q=(%.4f,%.4f,%.4f,%.4f) "
                              "gripX=(%.3f,%.3f,%.3f) gripY=(%.3f,%.3f,%.3f) gripZ=(%.3f,%.3f,%.3f) "
                              "pos=(%.3f,%.3f,%.3f)m",
                              palH,
                              gia.quat.x, gia.quat.y, gia.quat.z, gia.quat.w,
                              gia.gripXInAim.x, gia.gripXInAim.y, gia.gripXInAim.z,
                              gia.gripYInAim.x, gia.gripYInAim.y, gia.gripYInAim.z,
                              gia.gripZInAim.x, gia.gripZInAim.y, gia.gripZInAim.z,
                              gia.posInAim.x, gia.posInAim.y, gia.posInAim.z);
                        ctx->gripInAimLogged = 1;
                        ctx->gripInAimLogPending = 0;
                    }
                }
            }
        }
        *outPose = gripPoseInFrame;
        *outTracked = gripTracked;
        return 1;
    }

    // 2. Fallback: controller AIM pose only when grip pose is not valid.
    // Reconstruct the grip pose via cached lastGripInAim (zero jump) or the
    // built-in default aim->grip fallback if grip has never been valid yet.
    if (ctx->aimSpaces[palH] == XR_NULL_HANDLE
            || !actionPoseActive(ctx, ctx->aimAction, palH)) {
        return 0;
    }
    XrSpaceLocation loc = { XR_TYPE_SPACE_LOCATION };
    if (XR_FAILED(xrLocateSpace(ctx->aimSpaces[palH], ctx->localSpace,
                                ctx->predictedDisplayTime, &loc))) {
        return 0;
    }
    int valid = 0, tracked = 0;
    int trackMode = paletteClassifyLocationFlagsForHand(
            &ctx->palette.aimTrackLatch, palH, (uint64_t)loc.locationFlags, &valid, &tracked);
    if (trackMode != PALETTE_TRACK_MODE_NONE) {
        LOGI("depth3d: hand %d aim fallback tracking mode: %s", palH,
             trackMode == PALETTE_TRACK_MODE_TRACKED_BIT
                     ? "TRACKED bits active" : "VALID-only fallback (no TRACKED bits seen yet)");
    }
    if (!valid) {
        return 0;
    }
    XrPosef fallbackGrip = paletteResolveGripFallbackFromAim(
            loc.pose, &ctx->lastGripInAim[palH], ctx->hasLastGripInAim[palH]);
    if (!intoFrame(&f->xform, &fallbackGrip)) {
        return 0;
    }
    *outPose = fallbackGrip;
    *outTracked = tracked;
    return 1;
}

static int isPaletteHandTracking(const XrCtx* ctx) {
    return ctx->profileKind[HAND_LEFT] != PROFILE_CONTROLLER
            && ctx->profileKind[HAND_RIGHT] != PROFILE_CONTROLLER;
}

// Runs before pickPointingSource: processes pending Java open/pin/close calls,
// evaluates §6.3 raise-to-show & left-hand discovery, steps hand-mounted/pinned
// pose & fade, wakes pointer/controllers while visible, and suppresses the palette
// hand's ray/trigger/grip with per-hand release latches.
static void updateLocalPalettePre(XrCtx* ctx, InputFrame* f, XrPosef* outGrip,
                                  int* outGripValid, int* outGripTracked,
                                  int* outHandTracking) {
    int handTracking = isPaletteHandTracking(ctx);
    int gripTracked = 0;
    int palmOpen = 0;
    int gripValid = locatePaletteMountPose(ctx, f, handTracking, outGrip, &gripTracked, &palmOpen);
    *outGripValid = gripValid;
    *outGripTracked = gripTracked;
    *outHandTracking = handTracking;

    int opH = paletteOpHand(&ctx->palette);
    int otherHandBusy = ctx->screenAdjustActive || ctx->dmZoneDrag.active || ctx->grabMode != GRAB_NONE
            || ctx->triggerDown[opH] || f->grab[opH] > PRESS_OFF;

    PalettePreGlueIn in;
    memset(&in, 0, sizeof(in));
    in.headPose = f->headPose;
    // Q7: Pass world head orientation so xr_palette smooths head angular speed over 150 ms
    in.headWorldOrientValid = f->xform.ok ? 1 : 0;
    in.headWorldOrient = f->xform.head.orientation;
    in.gripPose = *outGrip;
    in.gripValid = gripValid;
    in.gripTracked = gripTracked;
    in.handTracking = handTracking;
    in.palmOpen = palmOpen;
    in.headTurnRateDegS = 0.0f;
    in.otherHandBusy = otherHandBusy;
    in.systemOverlayActive = ctx->sessionState != XR_SESSION_STATE_FOCUSED ? 1 : 0;
    in.rayOnPaletteLastFrame = ctx->paletteRayOnLastFrame;
    in.sliderDragging = ctx->paletteSliderDragging;
    in.screenAdjustActive = ctx->screenAdjustActive;
    in.colorScaleSupported = ctx->colorScaleSupported;
    in.dt = f->dt;
    in.nowNs = f->now;
    in.closeRequested = ctx->paletteCloseRequested;
    in.barOpenRequested = ctx->paletteBarOpenRequested;
    in.summonRequested = ctx->paletteSummonRequested;
    in.pinToggleRequested = ctx->palettePinToggleRequested;
    ctx->paletteCloseRequested = 0;
    ctx->paletteBarOpenRequested = 0;
    ctx->paletteSummonRequested = 0;
    ctx->palettePinToggleRequested = 0;
    for (int h = 0; h < HAND_COUNT; h++) {
        in.rawTriggerDown[h] = ctx->triggerDown[h];
        in.rawTriggerVal[h] = ctx->triggerValue[h];
        in.rawGripVal[h] = f->grab[h];
    }
    in.pressOff = PRESS_OFF;

    PalettePreGlueOut out;
    paletteGluePreStep(&ctx->palette, &ctx->paletteLatch, &in, &out);
    ctx->palettePose = out.renderPose;
    if (out.shownByRaisePulse) {
        ctx->paletteShownByRaiseOut = 1;
        LOGEV("depth3d: palette revealed by raise-to-show (hands=%d)", handTracking);
    }
    if (out.leftHandHintPulse) {
        ctx->paletteLeftHandHintOut = 1;
        LOGEV("depth3d: left-handed discovery triggered (3x mount-hand trigger in 3s)");
    }
    if (out.shouldShowControllers) {
        ctx->pointerAwake = 1;
        ctx->stillFor = 0.0f;
    }
    if (out.clearActiveDrags) {
        ctx->paletteSliderDragging = 0;
        ctx->paletteSliderHand = -1;
        ctx->paletteDragHand = -1;
    }
    if (in.barOpenRequested) {
        LOGEV("depth3d: palette opened from control bar (pinned, hands=%d)", handTracking);
    }
    if (in.summonRequested) {
        LOGEV("depth3d: palette summoned round the viewer (hands=%d)", handTracking);
    }
    if (out.hapticKind > PALETTE_HAPTIC_NONE) {
        ctx->palettePendingHaptic = paletteMergeHaptic(ctx->palettePendingHaptic, out.hapticKind);
    }
    for (int h = 0; h < HAND_COUNT; h++) {
        if (out.suppressRay[h]) {
            f->hovers[h] = HOVER_NONE;
            f->aimValid[h] = 0;
        }
        if (out.blockTrigger[h]) {
            ctx->triggerDown[h] = 0;
            ctx->triggerEdge[h] = 0;
        }
        if (out.blockGrip[h]) {
            f->grab[h] = 0.0f;
        }
    }
}

// Runs after pickPointingSource and before applyGrab / updateLocalMediaInput:
// delegates near-ray (1-Euro, 60 ms lookback, 32 px release-lock, 4 cm snap band,
// vertical centerline snap), fingertip/debug poke, ray-hand-only haptics, pin/close
// click, grip/tab-bar drag, controller slider capture, and hand-tracking 8 mm row drag
// to pure C paletteGluePostStep.
static void updateLocalPalettePost(XrCtx* ctx, InputFrame* f, int handTracking) {
    ctx->paletteClickState = 0;
    ctx->paletteRowStepOut = 0;
    ctx->paletteRowResetOut = 0;
    ctx->paletteTabStepOut = 0;
    ctx->palettePageStepOut = 0;
    ctx->paletteClickPxOut = -1.0f;
    ctx->paletteClickPyOut = -1.0f;

    PalettePostGlueIn in;
    memset(&in, 0, sizeof(in));
    in.headPose = f->headPose;
    in.handTracking = handTracking;
    in.screenAdjustActive = ctx->screenCtrl.adjustActive;
    in.grabMode = ctx->grabMode;
    in.activeRowMask = ctx->paletteActiveRowMask;
    in.dt = f->dt;
    in.nowNs = f->now;
    in.pressOn = PRESS_ON;
    in.pressOff = PRESS_OFF;
    for (int s = 0; s < SRC_COUNT; s++) {
        in.canPoint[s] = canPoint(ctx, f, s);
        in.aimValid[s] = f->aimValid[s];
        // F2: Use raw un-filtered aim pose so palette cursor has only ONE retuned 1-Euro filter
        in.aimPoses[s] = f->rawAimPoses[s];
        in.triggerDown[s] = ctx->triggerDown[s];
        in.triggerEdge[s] = ctx->triggerEdge[s];
    }
    for (int h = 0; h < HAND_COUNT; h++) {
        in.grabVal[h] = f->grab[h];
        in.grabDown[h] = ctx->grabDown[h];
        in.handDragPos[h] = gazeHandPos(ctx, f->aimPoses, h);
        in.indexTipValid[h] = ctx->indexTipValid[h];
        in.indexTipPos[h] = ctx->indexTipPos[h];
    }
    in.dragHand = ctx->paletteDragHand;
    in.sliderDragging = ctx->paletteSliderDragging;
    in.sliderHand = ctx->paletteSliderHand;
    in.renderPose = ctx->palettePose;
    // The transport dock over the palette's top edge (both flat and immersive local
    // playback) is hit as the palette's own face, as it is drawn this frame
    paletteSetDock(&ctx->palette, paletteDockShown(ctx), ctx->dockScrub);

    PalettePostGlueOut out;
    paletteGluePostStep(&ctx->palette, &in, &out);
    if (paletteGlueOutIsEdit(&out)) {
        // A press (by ray, poke or pinch) or a row step on the palette while a stick adjust
        // still glides: it lands and is saved first, this frame, and Java hears the saved size
        // and distance before the press (onVrScreenDimensionsSaved ahead of the palette frame),
        // so the edit is made to the screen where it came to rest, not the one before the adjust
        screenInputRequestGlideCommit(&ctx->screenCtrl);
    }

    ctx->paletteHit = out.hit;
    ctx->paletteNearRayActive = out.nearRayActive;
    ctx->paletteRayOnLastFrame = (out.claimed && out.claimedHover == HOVER_PALETTE) ? 1 : 0;
    ctx->paletteDragHand = out.nextDragHand;
    ctx->paletteSliderDragging = out.nextSliderDragging;
    ctx->paletteSliderHand = out.nextSliderHand;
    ctx->paletteClickState = out.clickState;
    ctx->paletteClickPxOut = out.clickPx;
    ctx->paletteClickPyOut = out.clickPy;
    ctx->paletteRowStepOut = out.rowStep;
    ctx->paletteHapticHand = out.hapticHand;
    // Q7: Only continuous value drags mark edited natively; discrete clicks mark edited from
    // LocalPlayerXR.drainPaletteOnWorker strictly when a setting value changes (never tab/pin!).
    if (out.valueEditHint) {
        paletteMarkEdited(&ctx->palette, f->now);
    }
    if (out.poseUpdated) {
        ctx->palettePose.pose = out.updatedPose;
    }
    if (out.claimed && out.claimedHand >= 0 && out.claimedHand < SRC_COUNT) {
        f->hand = out.claimedHand;
        f->hover = out.claimedHover;
        f->hitU[out.claimedHand] = out.claimedU;
        f->hitV[out.claimedHand] = out.claimedV;
    }
    if (out.swallowHand >= 0 && out.swallowHand < SRC_COUNT) {
        swallowTrigger(ctx, out.swallowHand);
    }
    if (out.hapticKind > PALETTE_HAPTIC_NONE) {
        ctx->palettePendingHaptic = paletteMergeHaptic(ctx->palettePendingHaptic, out.hapticKind);
    }
    if (out.clickSound) {
        ctx->clickPending = 1;
    }
}

// depth3d G5a: ray hit-test & direct manipulation of the off-picture danmaku zone
// (grip drag vertical gap + stick X width + stick Y rows; trigger+stick X width;
// hand-tracking 350 ms pinch hold; B undo; palette stays 100% opaque).
static void updateLocalDanmakuZoneDrag(XrCtx* ctx, InputFrame* f, int handTracking) {
    memset(&ctx->dmZoneOut, 0, sizeof(ctx->dmZoneOut));
    int modalOpen = ctx->pickerOpen || ctx->cogOpen || ctx->exitConfirmOpen
            || ctx->reportOpen || ctx->hintOpen;
    int paletteBusy = ctx->palette.dragging || ctx->paletteSliderDragging
            || f->hover == HOVER_PALETTE || f->hover == HOVER_PALETTE_DEADZONE;
    int isSurround = (ctx->danmaku.lastLayout.effectivePos == DANMAKU_POS_SURROUND) ? 1 : 0;
    int dmReady = ctx->danmaku.pipe.enabled && ctx->danmaku.lastSurfaceValid
            && ctx->danmaku.zoneActive
            && (isSurround || ctx->dmZoneDrag.active
                || ctx->danmaku.outlineRequested > DANMAKU_OUTLINE_NONE);
    int eligible = dmReady && !modalOpen && !ctx->screenCtrl.adjustActive
            && (ctx->dmZoneDrag.active || (ctx->grabMode == GRAB_NONE && !paletteBusy));

    int opH = ctx->palette.open ? paletteOpHand(&ctx->palette) : HAND_RIGHT;
    int src = (f->hand >= 0 && f->hand < SRC_COUNT) ? f->hand : opH;
    if (ctx->dmZoneDrag.active && ctx->dmZoneDrag.isSurroundDrag
            && ctx->dmZoneDrag.dragHand >= 0 && ctx->dmZoneDrag.dragHand < SRC_COUNT) {
        src = ctx->dmZoneDrag.dragHand;
    }

    // Exclude rays landing on the visible (possibly yielded/scaled) transport bar
    float videoHOverW = screenHOverW(ctx);
    float videoAspect = videoHOverW > 1e-4f ? (1.0f / videoHOverW) : (16.0f / 9.0f);
    float barScale = ctx->localMedia ? localBarScale(ctx) : 1.0f;
    int onTransportBar = immersiveTransportShown(ctx) && f->hand >= 0
            && f->hover == HOVER_SCREEN
            && screenTransportBarHitScaled(f->hitU[f->hand], f->hitV[f->hand],
                                           videoAspect, ctx->transportYieldVFrac, barScale);

    int rayHitsZone = 0;
    float zu = 0.0f, zv = 0.0f;
    Vec3 hitWorld = ctx->dmZoneHitWorld;
    if (eligible && !onTransportBar) {
        if (isSurround && !(ctx->dmZoneDrag.active && ctx->dmZoneDrag.isSurroundDrag)) {
            int cands[SRC_COUNT];
            int candCount = 0;
            if (f->hand >= 0 && f->hand < SRC_COUNT) {
                cands[candCount++] = f->hand;
            }
            else {
                cands[candCount++] = opH;
                cands[candCount++] = 1 - opH;
                cands[candCount++] = SRC_GAZE;
            }
            for (int ci = 0; ci < candCount; ci++) {
                int c = cands[ci];
                if (!canPoint(ctx, f, c) || !f->aimValid[c]) {
                    continue;
                }
                int candHover = (f->hand >= 0 && c == f->hand) ? f->hover : f->hovers[c];
                int hitsSub = (ctx->subtitleVisible && ctx->lastSubtitleSurfaceValid
                        && overlaySurfaceRayHit(f->aimPoses[c], &ctx->lastSubtitleSurface,
                                                NULL, NULL, NULL, NULL)) ? 1 : 0;
                if (overlaySurroundRayBlockedByHigherPriority(candHover, onTransportBar,
                                                              paletteBusy, hitsSub)) {
                    continue;
                }
                if (overlayDanmakuZoneRayHit(f->aimPoses[c], &ctx->danmaku.lastSurface,
                                             &ctx->danmaku.lastLayout, ctx->dmZoneDrag.hover,
                                             &zu, &zv, &hitWorld)) {
                    src = c;
                    rayHitsZone = 1;
                    break;
                }
            }
        }
        else if (!isSurround && canPoint(ctx, f, src) && f->aimValid[src]) {
            rayHitsZone = overlayDanmakuZoneRayHit(f->aimPoses[src], &ctx->danmaku.lastSurface,
                                                   &ctx->danmaku.lastLayout, ctx->dmZoneDrag.hover,
                                                   &zu, &zv, &hitWorld);
        }
    }

    DanmakuZoneDragInput in;
    memset(&in, 0, sizeof(in));
    in.nowNs = f->now;
    in.dt = f->dt;
    in.eligible = eligible;
    in.triggerAdjustEnabled = ctx->triggerScreenAdjustOn ? 1 : 0;
    int pointingHands = handTracking
            || (src >= 0 && src < HAND_COUNT && ctx->usingHands[src])
            || src == SRC_GAZE
            || (ctx->dmZoneDrag.active && ctx->dmZoneDrag.byHand);
    in.isHandTracking = pointingHands ? 1 : 0;
    in.rayHitsOffPictureZone = rayHitsZone;
    int otherTargetHovered = (f->hover != HOVER_NONE && f->hover != HOVER_DANMAKU_ZONE)
            || onTransportBar || paletteBusy;
    for (int ci = 0; ci < SRC_COUNT; ci++) {
        if (f->hovers[ci] != HOVER_NONE && f->hovers[ci] != HOVER_DANMAKU_ZONE) {
            otherTargetHovered = 1;
        }
        if (!otherTargetHovered && ctx->subtitleVisible && ctx->lastSubtitleSurfaceValid
                && canPoint(ctx, f, ci) && f->aimValid[ci]
                && overlaySurfaceRayHit(f->aimPoses[ci], &ctx->lastSubtitleSurface,
                                        NULL, NULL, NULL, NULL)) {
            otherTargetHovered = 1;
        }
    }
    in.otherTargetHovered = otherTargetHovered ? 1 : 0;

    in.gripDown = ctx->grabDown[opH]
            || (src >= 0 && src < HAND_COUNT && ctx->grabDown[src]);
    if (ctx->dmZoneDrag.active && ctx->dmZoneDrag.isSurroundDrag) {
        if (src >= 0 && src < SRC_COUNT) {
            in.triggerDown = ctx->triggerDown[src] && !ctx->triggerSwallowed[src];
        }
    }
    else if (ctx->dmZoneDrag.active && ctx->dmZoneDrag.byTrigger) {
        in.triggerDown = ctx->triggerDown[HAND_RIGHT] || ctx->triggerDown[HAND_LEFT];
    }
    else if (src >= 0 && src < SRC_COUNT) {
        in.triggerDown = ctx->triggerDown[src] && !ctx->triggerSwallowed[src];
    }
    if (ctx->profileKind[HAND_RIGHT] == PROFILE_CONTROLLER) {
        in.btnB = actionBool(ctx, ctx->middleClickAction, HAND_RIGHT);
    }

    int isCtrl[HAND_COUNT] = {
        ctx->profileKind[HAND_LEFT] == PROFILE_CONTROLLER,
        ctx->profileKind[HAND_RIGHT] == PROFILE_CONTROLLER
    };
    int unusedClick = 0;
    float unusedLx = 0.0f, unusedLy = 0.0f;
    paletteGlueMirrorSticks(&ctx->palette, isCtrl,
                            f->stick[HAND_LEFT].x, f->stick[HAND_LEFT].y, 0,
                            f->stick[HAND_RIGHT].x, f->stick[HAND_RIGHT].y, 0,
                            &in.rStickX, &in.rStickY, &unusedClick,
                            &unusedLx, &unusedLy);
    // Mirror screen-adjust A7: whichever controller hand holds trigger on surround drives stick Y
    if (isSurround && src >= 0 && src < HAND_COUNT && isCtrl[src]) {
        in.rStickX = f->stick[src].x;
        in.rStickY = f->stick[src].y;
    }

    Vec3 fwdLocal = { 0.0f, 0.0f, -1.0f };
    if (src >= 0 && src < SRC_COUNT && f->aimValid[src]) {
        in.aimPose = f->aimPoses[src];
        in.aimPoseValid = 1;
        Vec3 aimDir = quatRotate(f->aimPoses[src].orientation, fwdLocal);
        // Measure aim elevation in the screen's own frame so gap drags follow tilted/rolled
        // screens 1:1 (numerically matches world elevation when screen pitch == 0 & roll == 0).
        Vec3 aimInScreen = quatRotate(quatConj(ctx->screenPose.orientation), aimDir);
        float horiz = sqrtf(aimInScreen.x * aimInScreen.x + aimInScreen.z * aimInScreen.z);
        in.aimElevDeg = atan2f(aimInScreen.y, horiz > 1e-4f ? horiz : 1e-4f)
                * (180.0f / (float)M_PI);
    }
    if (src >= 0 && src < HAND_COUNT && pinchTracked(ctx, src)) {
        in.handPos = ctx->pinchPoint[src];
    }
    else if (src >= 0 && src < SRC_COUNT && f->aimValid[src]) {
        in.handPos.x = f->aimPoses[src].position.x;
        in.handPos.y = f->aimPoses[src].position.y;
        in.handPos.z = f->aimPoses[src].position.z;
    }

    Vec3 rightLocal = { 1.0f, 0.0f, 0.0f };
    Vec3 upLocal = { 0.0f, 1.0f, 0.0f };
    in.headUp = vecNorm(quatRotate(ctx->screenPose.orientation, upLocal));
    in.headRight = vecNorm(quatRotate(ctx->screenPose.orientation, rightLocal));
    Vec3 hFwd = f->headValid ? quatRotate(f->headPose.orientation, fwdLocal) : fwdLocal;
    hFwd.y = 0.0f;
    if (vecDot(hFwd, hFwd) < 1e-4f) {
        hFwd.x = 0.0f;
        hFwd.y = 0.0f;
        hFwd.z = -1.0f;
    }
    else {
        hFwd = vecNorm(hFwd);
    }
    in.headForward = hFwd;
    in.surroundAnchorPos = ctx->danmaku.surroundAnchor.valid
            ? ctx->danmaku.surroundAnchor.pos : (Vec3){ 0.0f, 0.0f, 0.0f };
    {
        float sdx = ctx->screenPose.position.x - in.surroundAnchorPos.x;
        float sdz = ctx->screenPose.position.z - in.surroundAnchorPos.z;
        float sYawRad = (sdx * sdx + sdz * sdz > 1e-6f)
                ? atan2f(-sdx, -sdz) : screenPoseYaw(ctx->screenPose.orientation);
        in.screenYawDeg = sYawRad * (180.0f / (float)M_PI);
    }
    in.layout = ctx->danmaku.lastLayout;
    in.curOverhangDeg = ctx->danmaku.overhangDeg;
    in.curGapDeg = ctx->danmaku.gapDeg;
    in.curRows = ctx->danmaku.rows;
    in.curSurroundManual = ctx->danmaku.surroundManual;
    in.curSurroundAzOffsetDeg = ctx->danmaku.surroundAzOffsetDeg;
    in.curSurroundElevDeg = ctx->danmaku.surroundElevDeg;
    in.curSurroundRadiusM = ctx->danmaku.surroundRadiusM;

    overlayStepDanmakuZoneDrag(&ctx->dmZoneDrag, &in, &ctx->dmZoneOut);

    if (ctx->dmZoneOut.started && ctx->dmZoneDrag.isSurroundDrag) {
        ctx->dmZoneDrag.dragHand = src;
    }
    if (ctx->dmZoneOut.active || ctx->dmZoneOut.saved || ctx->dmZoneOut.undone) {
        if (isSurround) {
            ctx->danmaku.surroundManual = ctx->dmZoneOut.surroundManual;
            ctx->danmaku.surroundAzOffsetDeg = ctx->dmZoneOut.surroundAzOffsetDeg;
            ctx->danmaku.surroundElevDeg = ctx->dmZoneOut.surroundElevDeg;
            ctx->danmaku.surroundRadiusM = ctx->dmZoneOut.surroundRadiusM;
        }
        else {
            ctx->danmaku.overhangDeg = ctx->dmZoneOut.overhangDeg;
            ctx->danmaku.gapDeg = ctx->dmZoneOut.gapDeg;
            ctx->danmaku.rows = ctx->dmZoneOut.rows;
        }
    }
    if (ctx->dmZoneOut.claimRay) {
        if (ctx->dmZoneOut.hasSurroundHitWorld) {
            ctx->dmZoneHitWorld = ctx->dmZoneOut.surroundHitWorld;
        }
        else if (rayHitsZone) {
            ctx->dmZoneHitWorld = hitWorld;
        }
        if (src >= 0 && src < SRC_COUNT && f->aimValid[src]) {
            f->hand = src;
            f->hover = HOVER_DANMAKU_ZONE;
        }
    }
    int hapticHand = (src >= 0 && src < HAND_COUNT) ? src : opH;
    if (ctx->dmZoneOut.hapticEvent != SCREEN_HAPTIC_NONE) {
        applyUiHaptic(ctx, ctx->dmZoneOut.hapticEvent, hapticHand, f->now);
    }
    else if (ctx->dmZoneOut.hoverHaptic && isSurround) {
        applyPaletteHaptic(ctx, PALETTE_HAPTIC_LAND, hapticHand, f->now);
    }
}

// Applies palette-session screen manipulation, continuous curvature, and §6.4
// input rules without disturbing Moonlight PC streaming (SESSION_KIND_MOONLIGHT).
// In Dreama Host (remote desktop) sessions, trigger/A stay mapped to host mouse
// clicks while grip moves/adjusts the screen, Menu pins/toggles the palette, and
// B unpins a pinned palette or undoes screen adjust (suppressing middle-click).
static void updateLocalMediaInput(XrCtx* ctx, InputFrame* f, XrPosef gripPose, int gripValid,
                                  int gripTracked, int handTracking,
                                  int maskTrigger, int maskGrip, int maskB, int maskY,
                                  int* outSuppressLeft, int* outSuppressMiddle) {
    *outSuppressLeft = 0;
    *outSuppressMiddle = 0;
    int isRemote = sessionIsRemoteDesktop(ctx);

    ScreenInputFrame in;
    memset(&in, 0, sizeof(in));
    in.nowNs = f->now;
    in.dt = f->dt;
    in.triggerAdjustEnabled = ctx->triggerScreenAdjustOn ? 1 : 0;
    // Round the viewer there is no screen to move: the picture is centred on
    // the head and the system's recentre turns it, so the adjust stands down
    // as it does in a room
    in.inRoom = (roomEffective(ctx) > 0 || immersiveActive(ctx)) ? 1 : 0;

    int modalOpen = ctx->pickerOpen || ctx->cogOpen || ctx->exitConfirmOpen
            || ctx->reportOpen || ctx->hintOpen;
    int palModal = ctx->cogOpen || ctx->pickerOpen || ctx->exitConfirmOpen;
    in.paletteOpen = ((ctx->palette.open && ctx->palettePose.visible) || palModal) ? 1 : 0;
    in.paletteOnHand = (ctx->palette.open && !ctx->palette.pinned && !palModal) ? 1 : 0;
    in.externalGrabActive = screenIsExternalGrabBusy(ctx->grabMode)
            || ctx->palette.dragging || ctx->paletteSliderDragging
            || ctx->dmZoneDrag.active;

    float videoHOverW = screenHOverW(ctx);
    float videoAspect = videoHOverW > 1e-4f ? (1.0f / videoHOverW) : (16.0f / 9.0f);
    float barScale = localBarScale(ctx);
    float hitU = (f->hand >= 0 && f->hand < SRC_COUNT) ? f->hitU[f->hand] : -1.0f;
    float hitV = (f->hand >= 0 && f->hand < SRC_COUNT) ? f->hitV[f->hand] : -1.0f;
    int barUp = ctx->localMedia && immersiveTransportShown(ctx) && f->hand >= 0;
    in.target = screenClassifyLocalTargetWithPaletteScaled(modalOpen, f->hover,
                                                           ctx->paletteHit.rowAdjustable,
                                                           barUp,
                                                           hitU, hitV, videoAspect,
                                                           ctx->transportYieldVFrac, barScale);

    int pointingHands = (f->hand >= 0 && f->hand < HAND_COUNT && ctx->usingHands[f->hand])
            || f->hand == SRC_GAZE
            || (ctx->screenCtrl.adjustActive && ctx->screenCtrl.adjustByHand);
    in.isHandTracking = pointingHands ? 1 : 0;

    int opH = ctx->palette.open ? paletteOpHand(&ctx->palette) : HAND_RIGHT;

    if (ctx->screenCtrl.adjustActive && !ctx->screenCtrl.adjustByGrip) {
        in.triggerDown = ctx->triggerDown[HAND_RIGHT] || ctx->triggerDown[HAND_LEFT];
    }
    else if (f->hand >= 0 && f->hand < SRC_COUNT) {
        in.triggerDown = ctx->triggerDown[f->hand] && !ctx->triggerSwallowed[f->hand];
    }
    else if (!isRemote) {
        in.triggerDown = (ctx->triggerDown[HAND_RIGHT] && !ctx->triggerSwallowed[HAND_RIGHT])
                || (ctx->triggerDown[HAND_LEFT] && !ctx->triggerSwallowed[HAND_LEFT]);
    }
    else {
        in.triggerDown = 0;
    }
    // On remote desktop, hand-tracking pinch on screen is a mouse click, not 350ms hold-adjust.
    if (isRemote && in.isHandTracking) {
        in.triggerDown = 0;
    }
    in.gripDown = ctx->grabDown[opH]
            || (f->hand >= 0 && f->hand < HAND_COUNT && ctx->grabDown[f->hand]);
    if (maskTrigger) {
        in.triggerDown = 0;
    }
    if (maskGrip) {
        in.gripDown = 0;
    }

    // Mirror operating vs palette-hand sticks when palette is on right hand (§6.3)
    int isCtrl[HAND_COUNT] = {
        ctx->profileKind[HAND_LEFT] == PROFILE_CONTROLLER,
        ctx->profileKind[HAND_RIGHT] == PROFILE_CONTROLLER
    };
    int lClick = isCtrl[HAND_LEFT] ? actionBool(ctx, ctx->toggleAction, HAND_LEFT) : 0;
    int rClick = isCtrl[HAND_RIGHT] ? actionBool(ctx, ctx->toggleAction, HAND_RIGHT) : 0;
    paletteGlueMirrorSticks(&ctx->palette, isCtrl,
                            f->stick[HAND_LEFT].x, f->stick[HAND_LEFT].y, lClick,
                            f->stick[HAND_RIGHT].x, f->stick[HAND_RIGHT].y, rClick,
                            &in.rStickX, &in.rStickY, &in.rStickClick,
                            &in.lStickX, &in.lStickY);
    // A7: Whichever controller hand holds trigger/grip on the picture also drives the
    // screen-adjust stick and carries the stick badge (and receives adjust haptics).
    int adjustCtrlHand = screenResolveAdjustControllerHand(
            ctx->screenAdjustHand, opH,
            ctx->screenCtrl.adjustActive, ctx->screenCtrl.adjustByGrip,
            ctx->screenCtrl.adjustByHand, ctx->screenCtrl.gripState, in.target,
            isCtrl, ctx->triggerDown, ctx->triggerSwallowed, ctx->grabDown, f->hand);
    ctx->screenAdjustHand = adjustCtrlHand;
    if (adjustCtrlHand >= 0 && adjustCtrlHand < HAND_COUNT && isCtrl[adjustCtrlHand]) {
        in.rStickX = f->stick[adjustCtrlHand].x;
        in.rStickY = f->stick[adjustCtrlHand].y;
    }
    // Physical face & system buttons remain on their native Quest/Pico controllers
    if (ctx->profileKind[HAND_RIGHT] == PROFILE_CONTROLLER) {
        in.btnA = isRemote ? 0 : actionBool(ctx, ctx->rightClickAction, HAND_RIGHT);
        in.btnB = (ctx->dmZoneOut.consumeB || maskB)
                ? 0 : actionBool(ctx, ctx->middleClickAction, HAND_RIGHT);
    }
    if (ctx->profileKind[HAND_LEFT] == PROFILE_CONTROLLER) {
        in.btnY = (isRemote || maskY) ? 0 : actionBool(ctx, ctx->middleClickAction, HAND_LEFT);
        in.btnMenu = actionBool(ctx, ctx->menuAction, HAND_LEFT);
    }

    int aimHand = (f->hand >= 0 && f->hand < SRC_COUNT) ? f->hand : opH;
    Vec3 fwdLocal = { 0.0f, 0.0f, -1.0f };
    in.aimDir = f->aimValid[aimHand]
            ? quatRotate(f->aimPoses[aimHand].orientation, fwdLocal) : fwdLocal;
    if (aimHand < HAND_COUNT && pinchTracked(ctx, aimHand)) {
        in.handPos = ctx->pinchPoint[aimHand];
    }
    else if (aimHand < SRC_COUNT && f->aimValid[aimHand]) {
        in.handPos.x = f->aimPoses[aimHand].position.x;
        in.handPos.y = f->aimPoses[aimHand].position.y;
        in.handPos.z = f->aimPoses[aimHand].position.z;
    }

    // Horizontal right and forward vectors from the head for hand-tracking adjust
    Vec3 hFwd = f->headValid ? quatRotate(f->headPose.orientation, fwdLocal) : fwdLocal;
    hFwd.y = 0.0f;
    if (vecDot(hFwd, hFwd) < 1e-4f) {
        hFwd.x = 0.0f;
        hFwd.y = 0.0f;
        hFwd.z = -1.0f;
    }
    else {
        hFwd = vecNorm(hFwd);
    }
    Vec3 worldUp = { 0.0f, 1.0f, 0.0f };
    in.headForward = hFwd;
    in.headRight = vecNorm(vecCross(hFwd, worldUp));

    Vec3 head = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
    // Determine which screen (0 = primary, >= 1 = extra) this step operates on:
    // keep the active screen locked while adjusting/gliding/sphere-dragging so only
    // one screen is ever adjusted at a time.
    int screenHolding = screenInputAdjustHoldsScreen(&ctx->screenCtrl)
            || ctx->grabMode == GRAB_SPHERE;
    int hoveredScreenId = (isRemote && f->hand >= 0 && f->hand < SRC_COUNT
            && f->hover == HOVER_SCREEN && f->hitScreen[f->hand] > 0)
            ? f->hitScreen[f->hand] : 0;
    int targetScreenId = screenHolding ? ctx->activeScreenId : hoveredScreenId;

    XrPosef targetPose;
    float targetW = ctx->screenWidth;
    float targetH = f->height;
    float targetR = ctx->screenRadius;
    int targetCurved = f->curved;
    readInputScreenGeom(ctx, f, targetScreenId, &targetPose, &targetW, &targetH,
                        &targetR, &targetCurved);
    // Hold the head position snapshotted at adjust start so leaning does not fight distance D
    // (through the glide after the release too: it places from the same head)
    Vec3 distRef = screenInputAdjustHoldsScreen(&ctx->screenCtrl) ? ctx->adjustRefHeadPos : head;
    float dist = screenDistanceFrom(targetPose, distRef);
    in.curDistM = dist;
    in.curFovDeg = screenFovFromPlacement(targetW, dist, targetR, targetCurved);
    if (targetScreenId == 0 && ctx->screenNominalCheckPending && ctx->placementValid
            && ctx->screenWidth > 1e-3f && !in.inRoom && ctx->grabMode == GRAB_NONE
            && !ctx->screenCtrl.adjustActive && !ctx->screenCtrl.adjustGliding) {
        ctx->screenNominalCheckPending = 0;
        float setDist = screenSetDistRead(screenSetDistInForce(ctx), ctx->screenPose);
        float placed = setDist >= 0.25f ? setDist : dist;
        ctx->screenNominalW = screenNominalWidthForPlacement(ctx->screenNominalW,
                                                             ctx->screenWidth, placed,
                                                             ctx->screenRadius, f->curved);
    }
    if (targetScreenId == 0) {
        in.curNominalWidthM = ctx->screenNominalW;
    }
    else {
        const XrMultiScreenOverride* ov = xrMultiScreenStoreFind(&ctx->extraPlacements,
                                                                 targetScreenId);
        in.curNominalWidthM = (ov != NULL && ov->placed && ov->nominalWidthM > 0.0f)
                ? ov->nominalWidthM
                : screenKeptNominalWidth(0.0f, in.curFovDeg, dist);
    }

    ScreenInputResult res;
    screenInputStep(&ctx->screenCtrl, &in, &res);

    // If a new adjust or sphere drag just started, lock activeScreenId and promote any
    // extra screen to world-locked placed state (preserving whether it was previously auto
    // so B-undo can return it cleanly to the auto arc).
    if (res.adjustStarted) {
        if (ctx->screenLevel.active && ctx->activeScreenId != targetScreenId) {
            ScreenManipTarget prevT;
            if (resolveScreenTarget(ctx, f->extraLayout, f->extraLayoutCount,
                                    ctx->activeScreenId, 0, &prevT)) {
                screenLevelSnap(&ctx->screenLevel, prevT.pose, head);
                *prevT.poseDirtyFlag = 1;
            }
        }
        ctx->activeScreenId = targetScreenId;
        ctx->adjustSnapWasPlaced = (targetScreenId > 0)
                ? xrMultiScreenStoreIsPlaced(&ctx->extraPlacements, targetScreenId) : 1;
        ScreenManipTarget startT;
        if (resolveScreenTarget(ctx, f->extraLayout, f->extraLayoutCount,
                                ctx->activeScreenId, 1, &startT)) {
            XrPosef undoPose = screenLevelLandedPose(&ctx->screenLevel, *startT.pose, head);
            screenAdjustSnapshotCapture(&ctx->adjustSnap, undoPose, *startT.width,
                                        *startT.radius, *startT.placedDistM);
            ctx->adjustRefHeadPos = head;
            Vec3 tPos = { startT.pose->position.x, startT.pose->position.y,
                          startT.pose->position.z };
            Vec3 diff = vecSub(tPos, head);
            ctx->adjustDirVec = vecDot(diff, diff) > 1e-4f ? vecNorm(diff) : fwdLocal;
            if (ctx->grabMode == GRAB_SPHERE) {
                screenLevelRelease(&ctx->screenLevel, *startT.pose, head);
                ctx->grabMode = GRAB_NONE;
            }
        }
        LOGEV("depth3d: screen adjust started (screen %d, fov %.1f deg, dist %.2f m, %s)",
              ctx->activeScreenId, res.fovDeg, res.distM, ctx->screenCtrl.adjustByHand ? "hand"
              : (ctx->screenCtrl.adjustByGrip ? "grip" : "trigger"));
    }

    ScreenManipTarget activeT;
    int hasActiveT = resolveScreenTarget(ctx, f->extraLayout, f->extraLayoutCount,
                                         ctx->activeScreenId, 0, &activeT);
    if (hasActiveT && (res.adjustActive || res.adjustGliding || res.adjustSaved
                       || res.adjustUndone || res.adjustSavedInPlace)) {
        *activeT.nominalW = res.nominalWidthM;
    }

    int screenHapticHand = (adjustCtrlHand >= 0 && adjustCtrlHand < HAND_COUNT)
            ? adjustCtrlHand : opH;
    applyUiHaptic(ctx, res.hapticEvent, screenHapticHand, f->now);
    if (ctx->palettePendingHaptic != PALETTE_HAPTIC_NONE) {
        // Map distinct SCREEN_HAPTIC_* and PALETTE_HAPTIC_* enums onto one unified priority scale
        int screenPrio = res.hapticEvent == SCREEN_HAPTIC_LIMIT ? 4
                : (res.hapticEvent == SCREEN_HAPTIC_DETENT ? 3
                   : (res.hapticEvent == SCREEN_HAPTIC_HINT ? 2 : 0));
        int palettePrio = ctx->palettePendingHaptic == PALETTE_HAPTIC_LIMIT ? 4
                : ((ctx->palettePendingHaptic == PALETTE_HAPTIC_DETENT
                    || ctx->palettePendingHaptic == PALETTE_HAPTIC_CLICK) ? 3
                   : ((ctx->palettePendingHaptic == PALETTE_HAPTIC_TICK
                       || ctx->palettePendingHaptic == PALETTE_HAPTIC_ROW) ? 2 : 1));
        int hapticTargetHand = ctx->paletteHapticHand >= 0 && ctx->paletteHapticHand < HAND_COUNT
                ? ctx->paletteHapticHand : opH;
        if (palettePrio > screenPrio) {
            applyPaletteHaptic(ctx, ctx->palettePendingHaptic, hapticTargetHand, f->now);
        }
        ctx->palettePendingHaptic = PALETTE_HAPTIC_NONE;
    }

    if (res.adjustUndone && hasActiveT
            && screenAdjustSnapshotRestore(&ctx->adjustSnap, activeT.pose,
                                           activeT.width, activeT.radius,
                                           activeT.placedDistM)) {
        if (activeT.screenId == 0) {
            f->screenPose = ctx->screenPose;
            f->width = ctx->screenWidth;
            f->height = ctx->screenWidth * videoHOverW;
            f->radius = ctx->screenRadius;
            f->bar = barFrame(ctx);
        }
        else {
            if (!ctx->adjustSnapWasPlaced) {
                xrMultiScreenStoreClear(&ctx->extraPlacements, activeT.screenId);
            }
            ctx->extraPosesDirty = 1;
            if (hasActiveExtraScreens(ctx)) {
                ctx->arrangeDirty = 1;
            }
        }
        LOGEV("depth3d: screen adjust undone by B (screen %d)", activeT.screenId);
    }
    else if (hasActiveT && (res.adjustActive || res.adjustGliding || res.adjustSaved)) {
        activeT.pose->position.x = ctx->adjustRefHeadPos.x + ctx->adjustDirVec.x * res.distM;
        activeT.pose->position.y = ctx->adjustRefHeadPos.y + ctx->adjustDirVec.y * res.distM;
        activeT.pose->position.z = ctx->adjustRefHeadPos.z + ctx->adjustDirVec.z * res.distM;
        *activeT.placedDistM = screenPlacedDistanceFromOrigin(*activeT.pose);
        screenSetDistStamp(activeT.setDist, *activeT.pose, res.distM);
        float curve = roomHangsPicture(ctx) ? 0.0f : effectiveCurvature(ctx);
        screenPlacementForLocal(res.fovDeg, res.distM, curve, ctx->cylinderSupported,
                                activeT.width, activeT.radius);
        if (activeT.panelCurve != NULL) {
            *activeT.panelCurve = curve;
        }
        if (activeT.screenId == 0) {
            f->screenPose = ctx->screenPose;
            f->width = ctx->screenWidth;
            f->height = ctx->screenWidth * videoHOverW;
            f->radius = ctx->screenRadius;
            f->bar = barFrame(ctx);
        }
        if (res.adjustSaved) {
            *activeT.poseDirtyFlag = 1;
            ctx->adjustSnap.valid = 0;
            if (activeT.screenId == 0) {
                f->out[IN_ADJUST_SAVED] = 1.0f;
            }
            if (hasActiveExtraScreens(ctx)) {
                ctx->arrangeDirty = 1;
            }
            LOGEV("depth3d: screen adjust saved (screen %d, fov %.1f deg, dist %.2f m, %d in)",
                  activeT.screenId, res.fovDeg, res.distM, res.diagonalInches);
        }
    }

    // Grip-on-screen sphere drag (preserves distance from snapshotted viewer head)
    if (res.sphereDragActive && (ctx->grabMode == GRAB_NONE || ctx->grabMode == GRAB_SPHERE)) {
        int gh = ctx->grabDown[HAND_RIGHT] ? HAND_RIGHT : HAND_LEFT;
        if (ctx->grabMode == GRAB_SPHERE && !f->aimValid[ctx->grabHand]) {
            ScreenManipTarget dragT;
            if (resolveScreenTarget(ctx, f->extraLayout, f->extraLayoutCount,
                                    ctx->activeScreenId, 0, &dragT)
                    && ctx->screenLevel.active && !ctx->screenLevel.released) {
                *dragT.pose = screenLevelHoldPose(&ctx->screenLevel, *dragT.pose, head,
                                                  ctx->lastInputNs);
                *dragT.faceRef = screenFaceRefAfterDrag(&ctx->screenLevel,
                                                        *dragT.faceRef, head);
                *dragT.placedDistM = screenPlacedDistanceFromOrigin(*dragT.pose);
                if (dragT.screenId == 0) {
                    f->screenPose = ctx->screenPose;
                    f->bar = barFrame(ctx);
                }
            }
        }
        else if (f->aimValid[gh]) {
            if (ctx->grabMode != GRAB_SPHERE) {
                if (ctx->screenLevel.active && ctx->activeScreenId != targetScreenId) {
                    ScreenManipTarget prevT;
                    if (resolveScreenTarget(ctx, f->extraLayout, f->extraLayoutCount,
                                            ctx->activeScreenId, 0, &prevT)) {
                        screenLevelSnap(&ctx->screenLevel, prevT.pose, head);
                        *prevT.poseDirtyFlag = 1;
                    }
                }
                ctx->activeScreenId = targetScreenId;
                ScreenManipTarget startDragT;
                if (resolveScreenTarget(ctx, f->extraLayout, f->extraLayoutCount,
                                        ctx->activeScreenId, 1, &startDragT)) {
                    ctx->grabMode = GRAB_SPHERE;
                    ctx->grabHand = gh;
                    ctx->grabAim = f->aimPoses[gh];
                    ctx->grabScreen = *startDragT.pose;
                    ctx->grabHeadPos = head;
                    ctx->grabPitch = screenPosePitch(startDragT.pose->orientation);
                    ctx->grabRoll = screenPoseRoll(startDragT.pose->orientation);
                    startScreenLevel(ctx);
                }
            }
            ScreenManipTarget dragT;
            if (ctx->grabMode == GRAB_SPHERE
                    && resolveScreenTarget(ctx, f->extraLayout, f->extraLayoutCount,
                                           ctx->activeScreenId, 0, &dragT)) {
                if (ctx->screenLevel.active && !ctx->screenLevel.released) {
                    *dragT.pose = screenSphereDragLevel(&ctx->screenLevel, ctx->grabScreen,
                                                        ctx->grabAim, f->aimPoses[ctx->grabHand],
                                                        ctx->grabHeadPos, head, ctx->lastInputNs);
                    *dragT.faceRef = screenFaceRefAfterDrag(&ctx->screenLevel,
                                                            *dragT.faceRef, head);
                }
                else {
                    *dragT.pose = screenSphereDrag(ctx->grabScreen, ctx->grabAim,
                                                   f->aimPoses[ctx->grabHand], ctx->grabHeadPos,
                                                   ctx->grabPitch, ctx->grabRoll);
                }
                *dragT.placedDistM = screenPlacedDistanceFromOrigin(*dragT.pose);
                if (dragT.screenId == 0) {
                    f->screenPose = ctx->screenPose;
                    f->bar = barFrame(ctx);
                }
            }
        }
    }
    else if (ctx->grabMode == GRAB_SPHERE) {
        ScreenManipTarget endDragT;
        int hasEndT = resolveScreenTarget(ctx, f->extraLayout, f->extraLayoutCount,
                                          ctx->activeScreenId, 0, &endDragT);
        grabMoveFinished(ctx);
        if (hasEndT) {
            screenLevelRelease(&ctx->screenLevel, *endDragT.pose, head);
        }
        ctx->grabMode = GRAB_NONE;
        if (hasEndT && !res.adjustStarted && !res.adjustActive && !res.adjustUndone) {
            *endDragT.poseDirtyFlag = 1;
            if (hasActiveExtraScreens(ctx)) {
                ctx->arrangeDirty = 1;
            }
        }
    }

    if (res.showHintToast) {
        noticePush(&ctx->notices, TOAST_SCREEN_HINT, 0);
    }
    int paletteToggled = 0;
    if (res.bAction == SCREEN_B_CLOSE_PALETTE) {
        ctx->cogOpen = 0;
        ctx->pickerOpen = 0;
        ctx->exitConfirmOpen = 0;
        int clearDrags = 0;
        int untrackedToast = 0;
        if (paletteGlueApplyCloseOnB(&ctx->palette, 1, head,
                                     (gripValid && gripTracked) ? 1 : 0,
                                     handTracking, f->now, &clearDrags, &untrackedToast)) {
            if (untrackedToast) {
                ctx->paletteUntrackedToastOut = 1;
            }
            else {
                if (clearDrags) {
                    ctx->paletteSliderDragging = 0;
                    ctx->paletteSliderHand = -1;
                    ctx->paletteDragHand = -1;
                }
                paletteToggled = 1;
            }
            LOGEV("depth3d: palette B action (pinned=%d, open=%d, untracked=%d)",
                  ctx->palette.pinned, ctx->palette.open, untrackedToast);
        }
        f->out[IN_LOCAL_B_ACTION] = 2.0f;
    }
    else if (res.bAction == SCREEN_B_CLOSE_CARD) {
        f->out[IN_LOCAL_B_ACTION] = 1.0f;
    }
    else if (!isRemote && res.bAction == SCREEN_B_EXIT_PROMPT) {
        noticePush(&ctx->notices, TOAST_EXIT_AGAIN, 0);
    }
    else if (!isRemote && res.bAction == SCREEN_B_EXIT_CONFIRM) {
        f->out[IN_EXIT] = 1.0f;
    }

    if (!isRemote && res.playPause) {
        f->out[IN_LOCAL_PLAY_PAUSE] = 1.0f;
    }
    if (!isRemote && res.seekDeltaSec != 0) {
        f->out[IN_LOCAL_SEEK_SEC] = (float)res.seekDeltaSec;
    }
    if (!isRemote && res.yToggleDanmaku) {
        f->out[IN_LOCAL_Y_DANMAKU] = 1.0f;
    }
    if (res.menuLongPress) {
        int nowOn = paletteHandleMenuLongPress(&ctx->palette, f->now);
        if (nowOn && !handTracking && gripValid && gripTracked && !ctx->palette.open) {
            PaletteRaiseIn rin;
            memset(&rin, 0, sizeof(rin));
            rin.headPose = f->headPose;
            rin.gripPose = gripPose;
            rin.gripValid = gripValid;
            rin.gripTracked = gripTracked;
            rin.handTracking = 0;
            rin.systemOverlayActive = ctx->sessionState != XR_SESSION_STATE_FOCUSED ? 1 : 0;
            rin.nowNs = f->now;
            paletteRaiseStep(&ctx->palette, &rin);
        }
        ctx->paletteSliderDragging = 0;
        ctx->paletteSliderHand = -1;
        ctx->paletteDragHand = -1;
        ctx->paletteRaiseToggledOut = 1;
        paletteToggled = 1;
        applyPaletteHaptic(ctx, PALETTE_HAPTIC_TICK, paletteOpHand(&ctx->palette), f->now);
        LOGEV("depth3d: palette visibility toggled %s by long-press menu", nowOn ? "on" : "off");
    }
    if (res.menuTogglePalette) {
        int handVis = paletteIsHandLogicallyShown(&ctx->palette);
        int unhid = 0;
        int untrackedToast = 0;
        paletteHandleMenuShortPress(&ctx->palette, f->headPose, gripPose,
                                    (gripValid && gripTracked) ? 1 : 0,
                                    handVis, handTracking, f->now,
                                    &unhid, &untrackedToast);
        if (unhid) {
            // Silent persist of enabled=true (2 = persist without showing long-press toggle toast)
            ctx->paletteRaiseToggledOut = 2;
        }
        if (untrackedToast) {
            ctx->paletteUntrackedToastOut = 1;
        }
        else {
            ctx->paletteSliderDragging = 0;
            ctx->paletteSliderHand = -1;
            ctx->paletteDragHand = -1;
            applyPaletteHaptic(ctx, PALETTE_HAPTIC_TICK, paletteOpHand(&ctx->palette), f->now);
            paletteToggled = 1;
            f->out[IN_LOCAL_MENU] = 1.0f;
        }
        LOGEV("depth3d: palette menu short-press (open=%d, pinned=%d, unhid=%d, untracked=%d)",
              ctx->palette.open, ctx->palette.pinned, unhid, untrackedToast);
    }

    ctx->paletteRowStepOut += res.paletteRowStep;
    ctx->paletteRowResetOut = res.paletteRowReset ? 1 : 0;
    ctx->paletteTabStepOut = res.paletteTabStep;
    ctx->palettePageStepOut = res.palettePageStep;

    int prevAdjust = ctx->screenAdjustActive;
    ctx->screenAdjustActive = res.adjustActive || res.adjustGliding;
    if (paletteToggled || prevAdjust != ctx->screenAdjustActive) {
        // Re-evaluate pose/dimming immediately on the same frame (zero 1-frame lag)
        paletteStepPoseAndFade(&ctx->palette, f->headPose, gripPose, gripValid, gripTracked,
                               handTracking, ctx->screenAdjustActive, 0.0f, f->now,
                               ctx->colorScaleSupported, &ctx->palettePose);
    }
    // The readout and the hidden transport bar last through the glide after the release: the
    // screen is still moving, and IN_ADJUST_SAVED comes on the frame it comes to rest
    f->out[IN_ADJUST_ACTIVE] = (res.adjustActive || res.adjustGliding) ? 1.0f : 0.0f;
    f->out[IN_ADJUST_AXIS] = (float)res.adjustAxis;
    f->out[IN_ADJUST_FOV_TENTHS] = roundf(res.fovDeg * 10.0f);
    f->out[IN_ADJUST_DIST_CM] = roundf(res.distM * 100.0f);
    // The screen's, set by the adjust above on its frames; 0 until one is (Java writes none then)
    f->out[IN_ADJUST_NOMINAL_W_MM] = roundf(ctx->screenNominalW * 1000.0f);
    f->out[IN_ADJUST_INCHES] = (float)res.diagonalInches;
    f->out[IN_ADJUST_PRESET] = (float)res.sizePresetIdx;
    if (res.adjustSavedInPlace && !res.adjustActive && !res.adjustGliding && !res.adjustUndone) {
        // A glide a recentre cut short: saved where it stopped, which is what this frame reads
        // off the screen
        if (ctx->activeScreenId == 0) {
            ctx->poseDirty = 1;
            f->out[IN_ADJUST_SAVED] = 1.0f;
        }
        else {
            ctx->extraPosesDirty = 1;
        }
        if (hasActiveExtraScreens(ctx)) {
            ctx->arrangeDirty = 1;
        }
    }

    // G1/A7: Put stick badge on the exact same controller whose stick adjusts the screen.
    // On remote desktop, avoid flashing the badge during normal mouse left-click drags:
    // arm it on grip-hold or once screen adjust actively engages.
    int badgeArmed = res.stickBadgeArmed;
    if (isRemote && badgeArmed && !res.adjustActive
            && ctx->screenCtrl.gripState != SCREEN_GRIP_SPHERE) {
        badgeArmed = 0;
    }
    if (badgeArmed) {
        ctx->stickBadgeHand = (adjustCtrlHand >= 0 && adjustCtrlHand < HAND_COUNT)
                ? adjustCtrlHand : opH;
    }
    ScreenStickBadgeOut badgeOut;
    screenStickBadgeStep(&ctx->stickBadge, badgeArmed,
                         res.stickBadgeStickX, res.stickBadgeStickY,
                         res.stickBadgeLimits, f->now, ctx->colorScaleSupported, &badgeOut);
    ctx->stickBadgeVisible = badgeOut.visible;
    ctx->stickBadgeAlpha = badgeOut.alpha;
    f->out[IN_STICK_BADGE_VISIBLE] = badgeOut.visible ? 1.0f : 0.0f;
    f->out[IN_STICK_BADGE_STICK_X] = badgeOut.stickX;
    f->out[IN_STICK_BADGE_STICK_Y] = badgeOut.stickY;
    f->out[IN_STICK_BADGE_LIMITS] = (float)badgeOut.limitMask;

    emitResizeSave(ctx, f->out, in.inRoom, res.adjustActive || res.adjustGliding);

    if (isRemote) {
        *outSuppressLeft = (ctx->screenCtrl.adjustActive || ctx->screenCtrl.adjustGliding
                            || ctx->grabMode != GRAB_NONE) ? 1 : 0;
        *outSuppressMiddle = (res.bAction == SCREEN_B_UNDO_ADJUST
                              || res.bAction == SCREEN_B_CLOSE_PALETTE) ? 1 : 0;
    }
    else {
        // Only clicks that began on a control (e.g. visible TransportBar) pass
        // VR_BUTTON_LEFT to Java; screen clicks use IN_LOCAL_PLAY_PAUSE instead.
        *outSuppressLeft = screenShouldSuppressLeft(&ctx->screenCtrl, in.externalGrabActive);
        *outSuppressMiddle = 0;
    }
}

// G1/A7: Computes controller-attached stick badge world pose after final beam/cursor hit is known
// so the badge shifts outward by its diameter whenever its disc would cover the eye->cursor line
// (with 2 cm hysteresis in ctx->stickBadge.occludedShifted).
static void updateStickBadgePose(XrCtx* ctx, const InputFrame* f) {
    if (!sessionHasPalette(ctx) || !ctx->stickBadgeVisible) {
        return;
    }
    int h = ctx->stickBadgeHand;
    if (h < 0 || h >= HAND_COUNT) {
        h = HAND_RIGHT;
    }
    if (!f->aimValid[h] || !f->headValid) {
        ctx->stickBadgeVisible = 0;
        return;
    }
    Vec3 head = { f->headPose.position.x, f->headPose.position.y, f->headPose.position.z };
    Vec3 cursor = { ctx->beamEnd.x, ctx->beamEnd.y, ctx->beamEnd.z };
    int cursorValid = (ctx->beamVisible && !ctx->beamFree) ? 1 : 0;
    screenComputeStickBadgePose(f->rawAimPoses[h], head, cursor, cursorValid,
                                h == HAND_LEFT ? 1 : 0, &ctx->stickBadgePose,
                                &ctx->stickBadge.occludedShifted);
}

// The parts of a chord as the log names them
static const char* chordPartNames(int parts, char* buf, size_t size) {
    static const char* names[PAD_PART_COUNT] = { "L3", "R3", "LT", "RT", "left grip",
                                                 "right grip" };
    size_t used = 0;
    buf[0] = '\0';
    for (int i = 0; i < PAD_PART_COUNT && used < size; i++) {
        if (parts & (1 << i)) {
            used += snprintf(buf + used, size - used, "%s%s", used > 0 ? ", " : "", names[i]);
        }
    }
    return parts != 0 ? buf : "nothing";
}

// The chord shortcuts in the log, so a held back press can be told from one
// that never came
static void logChord(XrCtx* ctx, int event, const PadState* rawPad) {
    char held[64], tapped[64];
    const PadChord* c = &ctx->padChord;
    if (event == PAD_CHORD_FORMING) {
        LOGI("gamepad shortcut: holding back %s while it may be %s (%s mode)",
             chordPartNames(c->held, held, sizeof(held)), padShortcutName(ctx->padShortcut),
             ctx->padMode ? "gamepad" : "pointer");
    }
    else if (event == PAD_CHORD_ABANDONED) {
        LOGI("gamepad shortcut given up after %ld ms: %s goes through now, %s as a tap; "
             "the pad as read 0x%04x, triggers %d %d",
             (long)((nowNs() - c->startNs) / 1000000L),
             chordPartNames(c->stirred, held, sizeof(held)),
             chordPartNames(c->replay, tapped, sizeof(tapped)), rawPad->buttons,
             rawPad->leftTrigger, rawPad->rightTrigger);
    }
    else if (event == PAD_CHORD_FIRED) {
        LOGI("gamepad shortcut held %ld ms, %s kept back until let go",
             (long)(PAD_CHORD_HOLD_NS / 1000000L), chordPartNames(c->taken, held, sizeof(held)));
    }
}

// Gamepad mode's pass, after the actions are synced and before anything
// points. The shortcut chosen switches modes in either one, and only that one:
// the left menu button held with the left grip, or a chord, whose parts are
// held back from the pad and the pointer while it forms. In gamepad mode both
// controllers become the pad, which rests while a panel is up: the
// controllers cannot reach one, and whatever reaches it must not land in the
// game.
static void updatePad(XrCtx* ctx) {
    PadHand* raw = ctx->padRead;
    for (int h = 0; h < HAND_COUNT; h++) {
        readPadHand(ctx, h, &raw[h]);
    }
    // A chord needs a controller in each hand, and holds nothing back without
    int parts = ctx->profileKind[HAND_LEFT] == PROFILE_CONTROLLER
            && ctx->profileKind[HAND_RIGHT] == PROFILE_CONTROLLER
            ? padChordParts(ctx->padShortcut) : 0;
    if (parts != ctx->padChord.parts) {
        padChordReset(&ctx->padChord, parts);
    }
    int64_t now = nowNs();
    int chord = padChordStep(&ctx->padChord, &raw[HAND_LEFT], &raw[HAND_RIGHT], now);
    PadHand seen[HAND_COUNT];
    padChordApply(&ctx->padChord, &raw[HAND_LEFT], &raw[HAND_RIGHT], &seen[HAND_LEFT],
                  &seen[HAND_RIGHT]);
    for (int h = 0; h < HAND_COUNT; h++) {
        ctx->padGrip[h] = padGripDown(seen[h].grip, ctx->padGrip[h]);
    }
    if (chord != PAD_CHORD_NOTHING) {
        PadState rawPad;
        int rawGrips[HAND_COUNT] = { raw[HAND_LEFT].grip >= PAD_GRIP_ON,
                                     raw[HAND_RIGHT].grip >= PAD_GRIP_ON };
        padMap(&raw[HAND_LEFT], &raw[HAND_RIGHT], rawGrips, 1, ctx->padDeadzone, &rawPad);
        logChord(ctx, chord, &rawPad);
    }

    // The menu button is Start unless its own shortcut is the one chosen and
    // has it
    int startOk = 1;
    int menuGrip = ctx->padShortcut == PAD_SHORTCUT_MENU_GRIP
            && padToggleStep(&ctx->padToggle, raw[HAND_LEFT].menu, ctx->padGrip[HAND_LEFT], now,
                             &startOk);
    if (menuGrip || chord == PAD_CHORD_FIRED) {
        setPadMode(ctx, !ctx->padMode, padShortcutName(ctx->padShortcut));
    }

    PadState s;
    padMap(&seen[HAND_LEFT], &seen[HAND_RIGHT], ctx->padGrip, startOk, ctx->padDeadzone, &s);
    int plugged = padPlugged(ctx);
    settlePad(ctx, plugged, plugged && !panelUp(ctx), &s, "a panel is up");
}

// The panels go when the controllers go to the pad, since nothing on them can
// reach a panel any more, and whatever the pointer was holding is let go
static void padPutPanelsAway(XrCtx* ctx, float* out) {
    if (!ctx->padPutAway) {
        return;
    }
    ctx->padPutAway = 0;
    if (ctx->cogDragSlider >= 0) {
        cogDragEnded(ctx, out);
    }
    if (ctx->grabMode != GRAB_NONE) {
        ScreenManipTarget t;
        int hasT = resolveScreenTarget(ctx, NULL, 0, ctx->activeScreenId, 0, &t);
        if (ctx->grabMode == GRAB_MOVE || ctx->grabMode == GRAB_SPHERE) {
            grabMoveFinished(ctx);
            Vec3 headNow = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
            if (hasT) {
                screenLevelRelease(&ctx->screenLevel, *t.pose, headNow);
            }
        }
        ctx->grabMode = GRAB_NONE;
        ctx->grabByGaze = 0;
        if (hasT) {
            *t.poseDirtyFlag = 1;
        }
    }
    if (panelUp(ctx)) {
        LOGI("gamepad mode put the panels away");
    }
    ctx->cogOpen = 0;
    ctx->pickerOpen = 0;
    ctx->kbOpen = 0;
    ctx->exitConfirmOpen = 0;
    ctx->reportOpen = 0;
    ctx->hintOpen = 0;
    ctx->buttonsDown = 0;
}

// A room's size left by a corner goes to the preference once the grab is over,
// however it ended, on the first frame with the setting slot free. A room gone
// from under it in the meantime leaves nothing to write it to.
static void emitRoomScreen(XrCtx* ctx, float* out) {
    int style = ctx->roomScreenUnsaved;
    if (style == 0 || ctx->grabMode == GRAB_RESIZE || out[IN_SETTING] >= 0.0f) {
        return;
    }
    ctx->roomScreenUnsaved = 0;
    if (style != roomEffective(ctx)) {
        return;
    }
    out[IN_SETTING] = (float)SETTING_ROOM_SCREEN;
    out[IN_SETTING_VALUE] = (float)roomScreenPercent(ctx, style);
    LOGEV("room %d screen percent %d from a corner", style, roomScreenPercent(ctx, style));
}

// The slots read off state rather than written as things happen, filled last
// so they say what this frame left, then the lot to Java
static void handBack(JNIEnv* env, XrCtx* ctx, float* out, jfloatArray outArr) {
    int readouts[READOUT_VALUES];
    for (int i = 0; i < READOUT_VALUES; i++) {
        readouts[i] = -1;
    }
    out[IN_SETTING_ROOM] = -1.0f;
    out[IN_STEREO] = 0.0f;
    out[IN_TOAST] = -1.0f;
    out[IN_TOAST_ARG] = 0.0f;
    out[IN_CLICK] = 0.0f;
    out[IN_MARKS] = -1.0f;
    out[IN_COG_OPEN] = 0.0f;
    out[IN_KB_MODS] = 0.0f;
    out[IN_KB_SHEET] = -1.0f;
    out[IN_REPORT_ZONE] = -1.0f;
    if (ctx != NULL) {
        out[IN_PAD] = ctx->padAttached ? 1.0f : 0.0f;
        out[IN_PAD_BUTTONS] = (float)ctx->pad.buttons;
        out[IN_PAD_LT] = (float)ctx->pad.leftTrigger;
        out[IN_PAD_RT] = (float)ctx->pad.rightTrigger;
        out[IN_PAD_LX] = (float)ctx->pad.leftX;
        out[IN_PAD_LY] = (float)ctx->pad.leftY;
        out[IN_PAD_RX] = (float)ctx->pad.rightX;
        out[IN_PAD_RY] = (float)ctx->pad.rightY;
        out[IN_REPORT_ZONE] = ctx->reportOpen ? (float)ctx->reportHoverZone : -1.0f;
        // However the keyboard went away, it lets go of what it held
        if (!ctx->kbOpen && ctx->kbMods != 0) {
            LOGI("keyboard modifiers %d -> 0, keyboard closed", ctx->kbMods);
            ctx->kbMods = 0;
        }
        out[IN_KB_MODS] = (float)ctx->kbMods;
        out[IN_KB_SHEET] = ctx->kbOpen ? (float)ctx->kbState : -1.0f;
        out[IN_CLICK] = ctx->clickPending ? 1.0f : 0.0f;
        ctx->clickPending = 0;
        // The display tab's choices while it is up, fading out included
        int showing = ctx->cogOpen || ctx->panelFades[FADE_COG].level > 0.0f;
        out[IN_COG_OPEN] = showing ? 1.0f : 0.0f;
        if (showing && cogFace(ctx) == COG_TAB_DISPLAY) {
            for (int m = 0; m < COG_OPTION_COUNT; m++) {
                // A greyed row has nothing in force to ring
                out[IN_MARKS + m] = cogRowLive(ctx, COG_TAB_DISPLAY, m)
                        ? (float)cogOptionValue(ctx, m, ctx->headLockedPref) : -1.0f;
            }
        }
        // The next notice goes up once its turn comes and the splash has
        // gone, and Java draws it the same frame
        Notice up;
        if (noticeAdvance(&ctx->notices, nowNs(), ctx->splash.phase != SPLASH_GONE, &up)) {
            out[IN_TOAST] = (float)up.kind;
            out[IN_TOAST_ARG] = (float)up.arg;
        }
        emitRoomScreen(ctx, out);
        // Every room keeps its own values, so a room setting says whose it is
        out[IN_SETTING_ROOM] = (float)roomCellForStyle(roomEffective(ctx));
        cogReadouts(ctx, readouts);
        out[IN_STEREO] = paletteNeedsDepthInference(
                ctx->stereoMode, ctx->stereoLive, ctx->stereoSourceFormat,
                atomic_load_explicit(&ctx->depthGaveUp, memory_order_relaxed)) ? 1.0f : 0.0f;

        // depth3d G2/G5b/A3: quick palette state & one-shot input events.
        // Report live hand-tracking input mode even while palette is closed so TransportBar
        // can show 「调整」 strictly when hand tracking is the active input (no controllers).
        out[IN_PALETTE_OPEN] = ctx->palette.open ? 1.0f : 0.0f;
        out[IN_PALETTE_PINNED] = ctx->palette.pinned ? 1.0f : 0.0f;
        out[IN_PALETTE_HAND_MODE] = isPaletteHandTracking(ctx) ? 1.0f : 0.0f;
        int palHoverValid = ctx->paletteHit.zone != PALETTE_HIT_NONE
                && ctx->paletteHit.zone != PALETTE_HIT_DEADZONE;
        // A click's py is above 0 on the dock over the top edge round the viewer, so only
        // its px says whether there is one (-1 when not)
        if (ctx->paletteClickState == 1 && ctx->paletteClickPxOut >= 0.0f) {
            out[IN_PALETTE_HOVER_X] = ctx->paletteClickPxOut;
            out[IN_PALETTE_HOVER_Y] = ctx->paletteClickPyOut;
        }
        else {
            out[IN_PALETTE_HOVER_X] = palHoverValid ? ctx->paletteHit.px : -1.0f;
            out[IN_PALETTE_HOVER_Y] = palHoverValid ? ctx->paletteHit.py : -1.0f;
        }
        out[IN_PALETTE_CLICK] = (float)ctx->paletteClickState;
        out[IN_PALETTE_ROW_STEP] = (float)ctx->paletteRowStepOut;
        out[IN_PALETTE_ROW_RESET] = ctx->paletteRowResetOut ? 1.0f : 0.0f;
        out[IN_PALETTE_TAB_STEP] = (float)ctx->paletteTabStepOut;
        out[IN_PALETTE_PAGE_STEP] = (float)ctx->palettePageStepOut;
        out[IN_PALETTE_DIM_FALLBACK] = ctx->palettePose.dimFallback ? 1.0f : 0.0f;
        out[IN_CONTENT_PHI_CENTI] = roundf(ctx->danmakuContentPhiSmoothed * 100.0f);
        int unavailMask = 0;
        if (ctx->depthModelGlFailed
                || atomic_load_explicit(&ctx->depthGaveUp, memory_order_relaxed)) {
            unavailMask |= STEREO_UNAVAIL_DEPTH;
        }
        if (ctx->swapchainUpgradeFailed) {
            unavailMask |= STEREO_UNAVAIL_SWAPCHAIN;
        }
        out[IN_STEREO_UNAVAILABLE] = (float)unavailMask;
        out[IN_DANMAKU_UNAVAILABLE] = atomic_load_explicit(
                &ctx->danmaku.glFailed, memory_order_relaxed) ? 1.0f : 0.0f;
        out[IN_SUBTITLE_UNAVAILABLE] = atomic_load_explicit(
                &ctx->subtitleSwapchainFailed, memory_order_relaxed) ? 1.0f : 0.0f;
        // depth3d G5a: danmaku zone direct drag & effective resolved layout telemetry
        out[IN_DMZONE_ACTIVE] = ctx->dmZoneOut.active ? 1.0f : 0.0f;
        out[IN_DMZONE_AXIS] = (float)ctx->dmZoneOut.axis;
        out[IN_DMZONE_OVERHANG_TENTHS] = roundf(ctx->dmZoneOut.overhangDeg * 10.0f);
        out[IN_DMZONE_GAP_TENTHS] = roundf(ctx->dmZoneOut.gapDeg * 10.0f);
        out[IN_DMZONE_ROWS] = (float)ctx->dmZoneOut.rows;
        out[IN_DMZONE_SAVED] = ctx->dmZoneOut.saved ? 1.0f : 0.0f;
        out[IN_DMZONE_UNDONE] = ctx->dmZoneOut.undone ? 1.0f : 0.0f;
        out[IN_DMZONE_HOVER] = ctx->dmZoneOut.hover ? 1.0f : 0.0f;
        out[IN_DMZONE_EFFECTIVE_POS] = (float)ctx->danmaku.lastLayout.effectivePos;
        out[IN_DMZONE_CLAMP_MASK] = (float)ctx->danmaku.lastLayout.clampMask;
        out[IN_DMZONE_EFF_OVERHANG_TENTHS] = roundf(ctx->danmaku.lastLayout.overhangDeg * 10.0f);
        out[IN_DMZONE_EFF_GAP_TENTHS] = roundf(ctx->danmaku.lastLayout.gapDeg * 10.0f);
        out[IN_DMZONE_EFF_ROWS] = (float)ctx->danmaku.lastLayout.rows;
        out[IN_DMZONE_EFF_WIDTH_TENTHS] = roundf(ctx->danmaku.lastLayout.widthDeg * 10.0f);
        out[IN_DMZONE_MIN_WIDTH_TENTHS] = roundf(ctx->danmaku.lastLayout.minWidthDeg * 10.0f);
        out[IN_DMZONE_MAX_WIDTH_TENTHS] = roundf(ctx->danmaku.lastLayout.maxWidthDeg * 10.0f);
        out[IN_DMZONE_SURROUND_MANUAL] = ctx->danmaku.surroundManual ? 1.0f : 0.0f;
        out[IN_DMZONE_SURROUND_AZ_TENTHS] = roundf(ctx->danmaku.surroundAzOffsetDeg * 10.0f);
        float effSurroundElev = ctx->danmaku.surroundManual
                ? ctx->danmaku.surroundElevDeg
                : 0.5f * (ctx->danmaku.lastLayout.topElevDeg + ctx->danmaku.lastLayout.botElevDeg);
        float effSurroundRadius = ctx->danmaku.surroundManual
                ? ctx->danmaku.surroundRadiusM
                : (ctx->danmaku.lastLayout.surroundRadiusM > 0.1f
                        ? ctx->danmaku.lastLayout.surroundRadiusM : OVERLAY_SURROUND_RADIUS_MAX_M);
        out[IN_DMZONE_SURROUND_ELEV_TENTHS] = roundf(effSurroundElev * 10.0f);
        out[IN_DMZONE_SURROUND_RADIUS_CM] = roundf(effSurroundRadius * 100.0f);
        out[IN_DMZONE_SURROUND_RESET] = ctx->dmSurroundResetOut ? 1.0f : 0.0f;
        ctx->dmSurroundResetOut = 0;
        out[IN_TRANSPORT_YIELD_V] = ctx->transportYieldVFrac;
        // depth3d G5b / F1 / F3: palette visibility toggle, untracked toast & screen elevation telemetry
        out[IN_PALETTE_RAISE_ENABLED] = ctx->palette.raiseToShowEnabled ? 1.0f : 0.0f;
        out[IN_PALETTE_RAISE_TOGGLED] = (float)ctx->paletteRaiseToggledOut;
        out[IN_PALETTE_SHOWN_BY_RAISE] = ctx->paletteShownByRaiseOut ? 1.0f : 0.0f;
        out[IN_PALETTE_LEFT_HAND_HINT] = ctx->paletteLeftHandHintOut ? 1.0f : 0.0f;
        out[IN_PALETTE_NEAR_RAY] = ctx->paletteNearRayActive ? 1.0f : 0.0f;
        out[IN_PALETTE_UNTRACKED_TOAST] = ctx->paletteUntrackedToastOut ? 1.0f : 0.0f;
        out[IN_SCREEN_CENTER_ELEV_TENTHS] = roundf(ctx->danmaku.drawnScreenCenterElevDeg * 10.0f);
        out[IN_SCREEN_PITCH_TENTHS] = roundf(ctx->danmaku.drawnScreenPitchDeg * 10.0f);
        out[IN_SUBTITLE_BELOW_RESERVE_TENTHS] = roundf(ctx->danmaku.drawnSubtitleBelowReserveDeg * 10.0f);
        ctx->paletteRaiseToggledOut = 0;
        ctx->paletteShownByRaiseOut = 0;
        ctx->paletteLeftHandHintOut = 0;
        ctx->paletteUntrackedToastOut = 0;
        ctx->dmZoneOut.saved = 0;
        ctx->dmZoneOut.undone = 0;
        ctx->paletteClickState = 0;
        ctx->paletteRowStepOut = 0;
        ctx->paletteRowResetOut = 0;
        ctx->paletteTabStepOut = 0;
        ctx->palettePageStepOut = 0;

        // World-locked passthrough window ("透视键盘区") state, command sequence
        // acknowledgment (L3/L4), and one-shot pulses handed back to Java.
        // Under L1 (session-only temp LOCAL while STAGE is unavailable), UI state
        // reflects live ctx->ptWin while IN_PT_WIN_DIRTY stays 0 so saved STAGE
        // prefs are never overwritten.
        const PtWinRect* reportRect = ctx->ptWinTempLocalActive ? &ctx->ptWin : &ctx->ptWinCanonical;
        out[IN_PT_WIN_ACTIVE] = ptWinShowsCutout(ctx) ? 1.0f : 0.0f;
        out[IN_PT_WIN_EDITING] = (ctx->ptWinEdit.mode != PT_EDIT_OFF) ? 1.0f : 0.0f;
        out[IN_PT_WIN_DIRTY] = (!ctx->ptWinTempLocalActive && ctx->ptWinDirtyOut) ? 1.0f : 0.0f;
        out[IN_PT_WIN_COMMIT_TOAST] = ctx->ptWinCommitToastOut ? 1.0f : 0.0f;
        out[IN_PT_WIN_PICKER_ACTION] = (float)ctx->ptWinPickerActionOut;
        out[IN_PT_WIN_ENABLED] = reportRect->enabled ? 1.0f : 0.0f;
        out[IN_PT_WIN_HAS_REGION] = reportRect->hasRegion ? 1.0f : 0.0f;
        out[IN_PT_WIN_CX] = reportRect->center.x;
        out[IN_PT_WIN_CY] = reportRect->center.y;
        out[IN_PT_WIN_CZ] = reportRect->center.z;
        out[IN_PT_WIN_W] = reportRect->width;
        out[IN_PT_WIN_D] = reportRect->depth;
        out[IN_PT_WIN_H] = reportRect->boxHeight;
        out[IN_PT_WIN_YAW] = reportRect->yaw;
        out[IN_PT_WIN_FRAME] = (float)reportRect->frameKind;
        out[IN_PT_WIN_APPLIED_SEQ] = (float)ctx->ptWinAppliedSeq;
        ctx->ptWinDirtyOut = 0;
        ctx->ptWinCommitToastOut = 0;
        ctx->ptWinPickerActionOut = PT_WIN_PICKER_ACT_NONE;
    }
    else {
        out[IN_PALETTE_HOVER_X] = -1.0f;
        out[IN_PALETTE_HOVER_Y] = -1.0f;
    }
    for (int i = 0; i < READOUT_VALUES; i++) {
        out[IN_READOUT + i] = (float)readouts[i];
    }
    (*env)->SetFloatArrayRegion(env, outArr, 0, IN_SLOTS, out);
}

// Keeps the physical desk passthrough window locked to the real desk across
// recentres, out-of-app recentres, and reboots (B1 + M2):
// - When STAGE space is available, canonical coordinates live in STAGE and are
//   converted STAGE -> LOCAL every frame (and legacy LOCAL configs are promoted
//   to STAGE once and persisted).
// - When STAGE is unavailable, LOCAL coordinates are kept and re-anchored only
//   after the 100 ms recentre hold without clearing pending on stale identity.
static void tickPassthroughWindowPose(XrCtx* ctx) {
    int stageValid = 0;
    XrPosef stagePose;
    memset(&stagePose, 0, sizeof(stagePose));
    stagePose.orientation.w = 1.0f;
    if (ctx->stageSpace != XR_NULL_HANDLE) {
        XrSpaceLocation loc = { XR_TYPE_SPACE_LOCATION };
        XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT
                | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
        if (XR_SUCCEEDED(xrLocateSpace(ctx->stageSpace, ctx->localSpace,
                                       ctx->predictedDisplayTime, &loc))
                && (loc.locationFlags & need) == need) {
            stagePose = loc.pose;
            stageValid = 1;
        }
    }

    if (stageValid) {
        int hadPrevStage = ctx->ptWinStageValid;
        XrPosef prevStage = ctx->ptWinLastStageInLocal;
        ctx->ptWinLastStageInLocal = stagePose;
        ctx->ptWinStageValid = 1;
        // STAGE-canonical projection supersedes the no-STAGE recentre fallback clock.
        ctx->ptWinRecentre.pending = 0;

        if (ctx->ptWinTempLocalActive) {
            // L1: Session is working in a temporary LOCAL rect while preserving
            // saved STAGE; keep temp LOCAL anchored on recentres without touching
            // canonical STAGE or dirty flags.
            if (hadPrevStage && ctx->ptWin.hasRegion) {
                XrPosef delta = ptWinComposePoseDeltaFromStage(prevStage, stagePose);
                if (!ptWinPoseIsNearIdentity(delta, PT_WIN_STAGE_CHANGE_POS_M,
                                             PT_WIN_STAGE_CHANGE_YAW_RAD)) {
                    ptWinReanchorOnRecentre(&ctx->ptWin, delta);
                    if (ctx->ptWinEdit.mode != PT_EDIT_OFF) {
                        ptWinEditReanchorOnRecentre(&ctx->ptWinEdit, delta);
                    }
                    ctx->ptWinStateGen++;
                }
            }
            return;
        }

        if (ctx->ptWinCanonical.hasRegion) {
            if (ctx->ptWinCanonical.frameKind == PT_WIN_FRAME_STAGE) {
                PtWinRect liveLocal;
                ptWinStageToLocal(&ctx->ptWinCanonical, stagePose, &liveLocal);
                // L2: Use 1 mm and 0.1 deg thresholds so tracking jitter never bumps ptWinStateGen.
                if (ptWinRectPoseDiffers(&liveLocal, &ctx->ptWin,
                                         PT_WIN_STAGE_CHANGE_POS_M,
                                         PT_WIN_STAGE_CHANGE_YAW_RAD)) {
                    ctx->ptWin = liveLocal;
                    if (hadPrevStage && ctx->ptWinEdit.mode != PT_EDIT_OFF) {
                        XrPosef delta = ptWinComposePoseDeltaFromStage(prevStage, stagePose);
                        if (!ptWinPoseIsNearIdentity(delta, PT_WIN_STAGE_CHANGE_POS_M,
                                                     PT_WIN_STAGE_CHANGE_YAW_RAD)) {
                            ptWinEditReanchorOnRecentre(&ctx->ptWinEdit, delta);
                        }
                    }
                    ctx->ptWinStateGen++;
                }
            } else {
                // Legacy LOCAL config loaded on a STAGE-capable headset: promote to STAGE.
                ptWinLocalToStage(&ctx->ptWin, stagePose, &ctx->ptWinCanonical);
                ctx->ptWinDirtyOut = 1;
                LOGEV("ptwin: promoted legacy LOCAL rect to STAGE center=(%.2f,%.2f,%.2f) yaw=%.2f",
                      ctx->ptWinCanonical.center.x, ctx->ptWinCanonical.center.y,
                      ctx->ptWinCanonical.center.z, ctx->ptWinCanonical.yaw);
            }
        }
        return;
    }

    // No valid STAGE space: keep LOCAL and re-anchor via the 100 ms recentre hold.
    if (ctx->ptWinRecentre.pending) {
        if (ptWinRecentreTick(&ctx->ptWinRecentre, ctx->predictedDisplayTime,
                              0, stagePose, &ctx->ptWin, &ctx->ptWinEdit)) {
            if (ctx->ptWin.hasRegion) {
                if (ptWinSyncCanonicalFromLocal(ctx)) {
                    ctx->ptWinDirtyOut = 1;
                }
                ctx->ptWinStateGen++;
                LOGEV("ptwin: re-anchored LOCAL on recentre -> center=(%.2f,%.2f,%.2f) yaw=%.2f (tempLocal=%d)",
                      ctx->ptWin.center.x, ctx->ptWin.center.y, ctx->ptWin.center.z,
                      ctx->ptWin.yaw, ctx->ptWinTempLocalActive);
            }
        }
    }
}

// Drives interactive passthrough window editing (two-corner placement,
// controller-on-desk drag, grip-move, corner-resize, and B-button commit).
// Returns 1 while edit mode owns desk input (suppressing screen grab / host clicks).
static int updatePassthroughWindowEdit(XrCtx* ctx, InputFrame* f,
                                       int* suppressLeftButton, int* suppressMiddleButton) {
    if (ctx->ptWinEdit.mode == PT_EDIT_OFF) {
        ctx->ptWinBPrev = 0;
        ctx->ptWinEditHandActive = -1;
        return 0;
    }
    if (!ctx->alphaBlendSupported || immersiveActive(ctx)) {
        ptWinEditStop(&ctx->ptWinEdit, &ctx->ptWin, 1);
        if (ptWinSyncCanonicalFromLocal(ctx)) {
            ctx->ptWinDirtyOut = 1;
        }
        ctx->ptWinStateGen++;
        ctx->ptWinBPrev = 0;
        ctx->ptWinEditHandActive = -1;
        return 0;
    }

    int modalOpen = ctx->pickerOpen || ctx->cogOpen || ctx->exitConfirmOpen
            || ctx->reportOpen || ctx->hintOpen;
    int onPalette = sessionHasPalette(ctx) && (f->hover == HOVER_PALETTE
            || f->hover == HOVER_PALETTE_DEADZONE
            || ctx->palette.dragging || ctx->paletteSliderDragging);
    int uiBlocked = modalOpen || onPalette;

    // Prefer right controller / right hand per spec; fall back to left when right is untracked.
    int h = HAND_RIGHT;
    if (!f->aimValid[HAND_RIGHT] && f->aimValid[HAND_LEFT]) {
        h = HAND_LEFT;
    }
    // Keep the hand that began a drag/resize until it releases.
    if ((ctx->ptWinEdit.mode == PT_EDIT_GRAB_MOVE
            || ctx->ptWinEdit.mode == PT_EDIT_RESIZE_CORNER
            || ctx->ptWinEdit.mode == PT_EDIT_PLACE_DRAG)
            && ctx->ptWinEditHandActive >= 0 && ctx->ptWinEditHandActive < HAND_COUNT
            && f->aimValid[ctx->ptWinEditHandActive]) {
        h = ctx->ptWinEditHandActive;
    }
    ctx->ptWinEditHandActive = h;

    int bNow = !ctx->padMode && actionBool(ctx, ctx->middleClickAction, -1);
    int bEdge = bNow && !ctx->ptWinBPrev;
    ctx->ptWinBPrev = bNow;

    PtWinEditInput in;
    memset(&in, 0, sizeof(in));
    // Always feed LOCAL-space poses into passthrough-window editing even when
    // the video screen is head-locked (f->xform.toHead == 1).
    if (ctx->headWorldPoseValid) {
        in.headValid = 1;
        in.headPose = ctx->headWorldPose;
    } else if (!f->xform.toHead && f->headValid) {
        in.headValid = 1;
        in.headPose = f->headPose;
    }

    XrPosef localAimPose = f->aimPoses[h];
    int localAimValid = f->aimValid[h];
    if (localAimValid && f->xform.toHead) {
        if (ctx->headWorldPoseValid) {
            XrQuaternionf hq = quatNorm(ctx->headWorldPose.orientation);
            Vec3 rotPos = quatRotate(hq, (Vec3){
                localAimPose.position.x, localAimPose.position.y, localAimPose.position.z
            });
            localAimPose.position.x = ctx->headWorldPose.position.x + rotPos.x;
            localAimPose.position.y = ctx->headWorldPose.position.y + rotPos.y;
            localAimPose.position.z = ctx->headWorldPose.position.z + rotPos.z;
            localAimPose.orientation = quatNorm(quatMul(hq, localAimPose.orientation));
        } else {
            localAimValid = 0;
        }
    }
    in.aimValid = localAimValid;
    in.aimPose = localAimPose;

    int isCtrl = (ctx->profileKind[h] == PROFILE_CONTROLLER) ? 1 : 0;
    in.isController = isCtrl;
    in.leftHand = (h == HAND_LEFT) ? 1 : 0;
    in.controllerBounds = &ctx->controllerBounds;
    in.stickY = (isCtrl && !ctx->padMode && !chordHasStickClick(ctx)) ? f->stick[h].y : 0.0f;
    in.dt = f->dt;

    if (isCtrl) {
        int gripOk = 0;
        if (ctx->gripSpaces[h] != XR_NULL_HANDLE) {
            XrSpaceLocation gripLoc = { XR_TYPE_SPACE_LOCATION };
            const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT
                    | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
            if (XR_SUCCEEDED(xrLocateSpace(ctx->gripSpaces[h], ctx->localSpace,
                                           ctx->predictedDisplayTime, &gripLoc))
                    && (gripLoc.locationFlags & need) == need) {
                in.gripValid = 1;
                in.gripPose = gripLoc.pose;
                gripOk = 1;
                if (localAimValid) {
                    ctx->lastGripInAim[h] = poseInFrame(localAimPose, gripLoc.pose);
                    ctx->hasLastGripInAim[h] = 1;
                }
            }
        }
        if (!gripOk && localAimValid && ctx->hasLastGripInAim[h]) {
            in.gripPose = paletteResolveGripFallbackFromAim(localAimPose,
                                                            &ctx->lastGripInAim[h], 1);
            in.gripValid = 1;
        }
    } else {
        in.gripValid = localAimValid;
        in.gripPose = localAimPose;
    }

    // Once a trigger drag/resize has started in edit mode, track the raw trigger level
    // until release; ignore triggers swallowed by a preceding palette/picker click.
    int holdingEditTrigger = (ctx->ptWinEdit.mode == PT_EDIT_PLACE_DRAG
                              || ctx->ptWinEdit.mode == PT_EDIT_RESIZE_CORNER);
    in.triggerDown = holdingEditTrigger ? ctx->triggerDown[h]
            : (ctx->triggerDown[h] && !ctx->triggerSwallowed[h]);
    in.triggerEdge = ctx->triggerEdge[h] && !ctx->triggerSwallowed[h];
    in.gripDown = ctx->grabDown[h];
    in.gripEdge = ctx->gripEdge[h];
    in.commitEdge = bEdge;
    in.uiBlocked = uiBlocked;

    PtWinEditMode modeBefore = ctx->ptWinEdit.mode;
    int wasHeightAdjusting = ctx->ptWinEdit.heightAdjusting;
    PtWinEditResult res;
    ptWinEditStep(&ctx->ptWinEdit, &ctx->ptWin, &in, &res);

    int shouldPersist = 0;
    if (res.rectChanged || res.committed || res.cancelled) {
        shouldPersist = ptWinSyncCanonicalFromLocal(ctx);
        ctx->ptWinStateGen++;
    } else if (wasHeightAdjusting && !ctx->ptWinEdit.heightAdjusting) {
        // Thumbstick returned to neutral after height adjustment: persist cleanly.
        if (ptWinSyncCanonicalFromLocal(ctx)) {
            ctx->ptWinDirtyOut = 1;
        }
    }

    if (bEdge || bNow) {
        *suppressMiddleButton = 1;
    }
    if (!uiBlocked) {
        *suppressLeftButton = 1;
    }
    if (res.hapticKind > 0) {
        int hk = res.hapticKind >= 2 ? PALETTE_HAPTIC_CLICK : PALETTE_HAPTIC_TICK;
        ctx->palettePendingHaptic = paletteMergeHaptic(ctx->palettePendingHaptic, hk);
        ctx->paletteHapticHand = h;
    }
    if (res.committed) {
        if (ctx->triggerDown[h]) {
            swallowTrigger(ctx, h);
        }
        if (shouldPersist) {
            ctx->ptWinDirtyOut = 1;
        }
        ctx->ptWinCommitToastOut = 1;
        ctx->clickPending = 1;
        LOGEV("ptwin: committed frame=%d tempLocal=%d center=(%.2f,%.2f,%.2f) size=%.2fx%.2f h=%.2f yaw=%.2f",
              ctx->ptWinTempLocalActive ? PT_WIN_FRAME_LOCAL : ctx->ptWinCanonical.frameKind,
              ctx->ptWinTempLocalActive,
              ctx->ptWin.center.x, ctx->ptWin.center.y, ctx->ptWin.center.z,
              ctx->ptWin.width, ctx->ptWin.depth, ctx->ptWin.boxHeight, ctx->ptWin.yaw);
    } else if (res.cancelled) {
        if (shouldPersist) {
            ctx->ptWinDirtyOut = 1;
        }
    } else if (res.rectChanged && modeBefore != PT_EDIT_READY && ctx->ptWinEdit.mode == PT_EDIT_READY) {
        // Persist intermediate grip-move / corner-resize releases cleanly (unless L1 temp-local).
        if (shouldPersist) {
            ctx->ptWinDirtyOut = 1;
        }
    }

    return uiBlocked ? 0 : 1;
}

// Round the viewer, whether something is up to point at (immersiveUiStep):
// the ray and its dot are drawn only then, since a laser across the far
// scene the eyes rest on pulls them in for nothing, and the dim over the
// picture follows the same word. With nothing up a trigger or a pinch is
// spent bringing the palette in front, the bar's controls on its dock, not
// on the picture behind it, and from its first frame the ray is back to
// point with. f is NULL on a frame the
// controllers are not read on, which goes by what is open alone and asks for
// nothing. Out of local playback or with the picture flat it is all as ever.
_Static_assert((int)IMMERSIVE_PALETTE_HELD_LOOK_DEG == (int)PALETTE_CULL_ANGLE_DEG,
               "a palette held in view counts out to the angle it is culled at");
static void updateImmersiveUi(XrCtx* ctx, InputFrame* f, int handTracking) {
    XrImmersive* im = &ctx->imm;
    if (!ctx->localMedia || !immersiveActive(ctx)) {
        immersiveUiReset(&im->ui);
        im->uiShown = 0;
        im->uiShownSaid = 0;
        return;
    }
    ImmersiveUiIn in;
    memset(&in, 0, sizeof(in));
    // The bar is not up round the viewer, its controls being on the palette's
    // dock, so Java's word that it is brings no ray and no dim
    in.transportShown = immersiveTransportShown(ctx);
    in.modalOpen = ctx->pickerOpen || ctx->cogOpen || ctx->kbOpen || ctx->exitConfirmOpen
            || ctx->reportOpen || ctx->hintOpen;
    in.grabbing = ctx->grabMode != GRAB_NONE;
    in.paletteShown = ctx->palette.open && ctx->palettePose.visible;
    in.palettePinned = ctx->palette.pinned;
    in.paletteDragging = ctx->palette.dragging || ctx->paletteSliderDragging;
    in.paletteHandMode = handTracking;
    in.paletteGazeDeg = -1.0f;
    if (f != NULL) {
        in.paletteHovered = f->hover == HOVER_PALETTE || f->hover == HOVER_PALETTE_DEADZONE;
        if (f->headValid) {
            in.paletteGazeDeg = paletteGazeAngleDeg(ctx->palettePose.pose, f->headPose);
        }
    }
    im->uiShown = immersiveUiStep(&im->ui, &in);
    if (f != NULL) {
        int asked = 0;
        for (int s = 0; s < SRC_COUNT; s++) {
            if (immersiveSummonPress(im->uiShown, ctx->triggerEdge[s], ctx->triggerSwallowed[s])) {
                swallowTrigger(ctx, s);
                asked = 1;
            }
        }
        if (asked) {
            f->out[IN_LOCAL_SUMMON] = 1.0f;
            if (ctx->dockSwapchainFailed) {
                LOGI("immersive: a press with nothing up brings the bar");
            }
            else {
                // The bar's controls are on the palette's dock: it comes in front
                ctx->paletteSummonRequested = 1;
                LOGI("immersive: a press with nothing up brings the palette and its dock");
            }
        }
    }
    int said = im->uiShown ? 2 : 1;
    if (said != im->uiShownSaid) {
        LOGI("immersive: %s", im->uiShown
             ? "something is up over the picture, the ray is drawn"
             : "nothing is up over the picture, the ray is not drawn");
        im->uiShownSaid = said;
    }
}

// Whether the ray, the dot and the pointer stand down this frame: round the
// viewer with nothing up to point at
static int immersiveRayHidden(const XrCtx* ctx) {
    return ctx->localMedia && immersiveActive(ctx) && !ctx->imm.uiShown;
}

// Reads the controllers and works out where they are pointing on the screen.
// Java turns the result into host mouse events, so nothing here knows about
// the connection.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUpdateInput(JNIEnv* env, jobject thiz,
                                                              jlong handle, jfloat distance,
                                                              jfloat quadWidth, jfloat curvature,
                                                              jboolean headLocked,
                                                              jboolean pointerEnabled,
                                                              jboolean gazeEnabled,
                                                              jboolean pointerSleep,
                                                              jfloatArray outArr) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    float out[IN_SLOTS];
    memset(out, 0, sizeof(out));
    if (ctx != NULL) {
        applyPendingLocalCmds(ctx, ctx->placementValid);
        ctx->gazeEnabled = gazeEnabled;
        ctx->pointerSleepOn = pointerSleep;
        ctx->headLockedPref = headLocked;
        // Before anything asks who is pointing, off the last frame's clocks and
        // gaze, which are the only ones there are until the sources are read
        updateControllerAwake(ctx);
        updateGazeBridge(ctx);
        ctx->prefCurvature = curvature;
        // Ahead of every early return below, none of which clear it, so the
        // sound follows the head with the pointer off or focus lost too
        updateAudioYaw(ctx, headLocked);
        out[IN_HEAD_YAW] = ctx->audioYaw;
        // The same for head aim, which turns the game with the pointer off
        ctx->inputFrames++;
        updateHeadAim(ctx, headLocked, out);
        // Ahead of the early returns too, so the dock never drops out for a frame
        out[IN_IMMERSIVE_DOCK] = (ctx->localMedia && immersiveActive(ctx)
                                  && !ctx->dockSwapchainFailed) ? 1.0f : 0.0f;
        out[IN_PALETTE_DOCK] = (sessionHasPalette(ctx) && !ctx->dockSwapchainFailed) ? 1.0f : 0.0f;
    }
    // Zero is a real cell, so "nothing picked" has to be said explicitly. Every
    // early return below would otherwise read as a press on the first one. Same
    // for the setting id, and nothing clears it again once a row has written
    // one, so the early returns carry it out too.
    out[IN_PICKER_PICK] = -1.0f;
    out[IN_SETTING] = -1.0f;
    // Backspace is 8, so a zeroed slot would type one every frame
    out[IN_KEY] = -1.0f;
    out[IN_REPORT] = -1.0f;
    out[IN_BAR_SCREEN] = -1.0f;

    // Anything held has to come back up when pointing stops, or the host is
    // left with a stuck button. Nothing is pointed at under the splash either:
    // it hides everything a press could land on. The pad lets go the same way.
    if (ctx == NULL || !ctx->inputReady || !ctx->placementValid
            || ctx->sessionState != XR_SESSION_STATE_FOCUSED
            || ctx->splash.phase != SPLASH_GONE) {
        if (ctx != NULL) {
            releaseInput(ctx, out);
            restPad(ctx, "the session is not focused");
            updateRumble(ctx, 0);
            updateImmersiveUi(ctx, NULL, 0);
        }
        handBack(env, ctx, out, outArr);
        return;
    }

    XrActiveActionSet active;
    active.actionSet = ctx->actionSet;
    active.subactionPath = XR_NULL_PATH;

    XrActionsSyncInfo sync = { XR_TYPE_ACTIONS_SYNC_INFO };
    sync.countActiveActionSets = 1;
    sync.activeActionSets = &active;
    if (XR_FAILED(xrSyncActions(ctx->session, &sync))) {
        ctx->buttonsDown = 0;
        restPad(ctx, "the controllers could not be read");
        updateRumble(ctx, 0);
        handBack(env, ctx, out, outArr);
        return;
    }
    // The controller models read their grips off this sync
    ctx->actionsSynced = 1;

    // The pad before anything points, so a switch between the two lands
    // before the controllers are read for the pointer. Palette sessions
    // (local playback and Dreama Host) never enter Xbox gamepad mode
    // (left menu button is reserved for the palette).
    if (sessionHasLegacyBar(ctx)) {
        updatePad(ctx);
        updateRumble(ctx, 1);
    }
    else {
        restPad(ctx, ctx->localMedia ? "local playback" : "dreama host");
    }
    if (!pointerEnabled) {
        // The pointer is switched off in the settings, so only the pad and
        // the switch to it are read
        releaseInput(ctx, out);
        padPutPanelsAway(ctx, out);
        updateImmersiveUi(ctx, NULL, 0);
        handBack(env, ctx, out, outArr);
        return;
    }

    // In gamepad mode the stick clicks are the pad's, and while the gamepad
    // shortcut has one each hand is read as the shortcut leaves it. In palette
    // sessions right stick click resets palette rows instead of hiding pointer.
    int toggle = chordHasStickClick(ctx)
            ? seenStickClick(ctx, HAND_LEFT) || seenStickClick(ctx, HAND_RIGHT)
            : actionBool(ctx, ctx->toggleAction, -1);
    if (toggle && !ctx->togglePrev && !ctx->padMode && sessionHasLegacyBar(ctx)) {
        ctx->pointerOn = !ctx->pointerOn;
        LOGI("pointer %s", ctx->pointerOn ? "on" : "off");
    }
    ctx->togglePrev = toggle;
    out[IN_POINTER] = ctx->pointerOn ? 1.0f : 0.0f;

    InputFrame f;
    memset(&f, 0, sizeof(f));
    f.out = out;
    // Both of these have to agree with what endFrame submits, or the ray lands
    // somewhere other than where the picture is drawn. A room world locks it
    // and flattens it whatever the preference and the panel say.
    f.roomOn = roomHangsPicture(ctx);
    f.xform.toHead = headLocked && !f.roomOn;
    // What the palette shows in front of the face stays in front of a near picture:
    // the viewing distance the layers settled last frame, kept only where the picture
    // can come that near (local playback, world locked, out of a room)
    ctx->palette.screenViewDistM = ctx->screenViewDist.valid ? ctx->screenViewDist.heldM : 0.0f;
    // Round the viewer, a palette pinned in front for a controller goes out
    // to 2 m, nearer the far picture the eyes are on than half a metre, and
    // the flat screen it would stay in front of is not drawn: the panel is
    int immPalette = ctx->localMedia && immersiveActive(ctx);
    ctx->palette.farPinDistM = immPalette ? IMMERSIVE_PALETTE_PIN_DIST_M : 0.0f;
    if (immPalette) {
        ctx->palette.screenViewDistM = immersiveUiDistM(ctx);
    }
    float videoHOverW = screenHOverW(ctx);
    f.width = ctx->screenWidth;
    f.height = ctx->screenWidth * videoHOverW;
    f.curved = !f.roomOn && effectiveCurvature(ctx) > SCREEN_CURVE_EPS && ctx->cylinderSupported;
    f.radius = ctx->screenRadius;
    f.cornerSide = cornerSide(ctx);
    f.screenPose = ctx->screenPose;
    // Round the viewer the ray goes against the panel the subtitles and the
    // bar hang from, at its fixed distance and size, as endFrame draws them
    if (immersiveActive(ctx)) {
        f.screenPose = immersivePanelPose(ctx, f.xform.toHead);
        f.width = immersiveUiPanelWidthM(ctx);
        f.height = f.width * videoHOverW;
        f.curved = 0;
    }
    f.bar = barFrame(ctx);
    computeExtraScreenLayoutForInput(ctx, &f);

    f.now = nowNs();
    f.dt = ctx->lastInputNs != 0 ? (f.now - ctx->lastInputNs) / 1e9f : 0.0f;
    ctx->lastInputNs = f.now;
    if (f.dt > 0.1f) {
        f.dt = 0.1f;
    }

    // The head in the local space, the one locate every frame makes whether
    // the screen is head locked or not
    XrSpaceLocation head = { XR_TYPE_SPACE_LOCATION };
    int headOk = XR_SUCCEEDED(xrLocateSpace(ctx->viewSpace, ctx->localSpace,
                                            ctx->predictedDisplayTime, &head));
    const XrSpaceLocationFlags placed = XR_SPACE_LOCATION_POSITION_VALID_BIT
            | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    f.xform.ok = headOk && (head.locationFlags & placed) == placed;
    f.xform.head = head.pose;
    if (f.xform.ok) {
        ctx->headWorldPose = head.pose;
        ctx->headWorldPoseValid = 1;
    } else {
        ctx->headWorldPoseValid = 0;
    }
    if (headOk && (head.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0) {
        ctx->headWorldOri = head.pose.orientation;
        ctx->headWorldOriValid = 1;
    }
    if (f.xform.toHead) {
        // In its own frame the head is always at the origin looking down -z
        memset(&f.headPose, 0, sizeof(f.headPose));
        f.headPose.orientation.w = 1.0f;
        f.headValid = f.xform.ok;
    }
    else {
        f.headPose = head.pose;
        f.headValid = headOk && (head.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
    }
    if (f.headValid) {
        ctx->headPos = f.headPose.position;
    }
    tickPassthroughWindowPose(ctx);
    updateHeadTurn(ctx, &f);

    readSources(ctx, &f);
    gazeBridgeTrack(&ctx->gazeBridge, f.gazeAsked, f.gazeUsable, f.now);
    updateLockGesture(ctx, &f);
    applyHandLock(ctx, &f);
    updatePointerWake(ctx, &f);
    XrPosef paletteGrip;
    memset(&paletteGrip, 0, sizeof(paletteGrip));
    paletteGrip.orientation.w = 1.0f;
    int paletteGripValid = 0;
    int paletteGripTracked = 0;
    int paletteHandTracking = 0;
    if (sessionHasPalette(ctx)) {
        updateLocalPalettePre(ctx, &f, &paletteGrip, &paletteGripValid, &paletteGripTracked,
                              &paletteHandTracking);
    }
    pickPointingSource(ctx, &f);
    clearHotState(ctx);
    updateHintOpening(ctx, &f);
    if (ctx->pickerOpen) {
        updatePicker(ctx, &f);
    }
    else if (ctx->cogOpen) {
        updateCogPanel(ctx, &f);
    }
    else if (ctx->exitConfirmOpen) {
        updateExitPrompt(ctx, &f);
    }
    else if (ctx->reportOpen) {
        updateReport(ctx, &f);
    }
    else if (ctx->hintOpen) {
        updateHandHint(ctx, &f);
    }
    else if (!(sessionHasPalette(ctx) && ctx->screenCtrl.adjustActive)) {
        updateFurniture(ctx, &f);
    }
    dismissKeyboard(ctx, &f);
    // Gamepad mode just came on, from the switch, the bar or the Display tab
    padPutPanelsAway(ctx, out);
    logInputSnapshot(ctx, &f);

    if (sessionHasPalette(ctx)) {
        updateLocalPalettePost(ctx, &f, paletteHandTracking);
        if (ctx->localMedia) {
            updateLocalDanmakuZoneDrag(ctx, &f, paletteHandTracking);
        }
    }
    // After the palette has had its presses and before the picture has its
    // own, so a press with nothing up round the viewer goes on the bar alone
    updateImmersiveUi(ctx, &f, paletteHandTracking);
    int rayHidden = immersiveRayHidden(ctx);

    int suppressLeftButton = 0;
    int suppressMiddleButton = 0;
    int ptWinWasEditing = (ctx->ptWinEdit.mode != PT_EDIT_OFF) ? 1 : 0;
    int ptWinEditClaim = updatePassthroughWindowEdit(ctx, &f, &suppressLeftButton,
                                                     &suppressMiddleButton);
    int ptWinEditingNow = (ctx->ptWinEdit.mode != PT_EDIT_OFF) ? 1 : 0;
    int ptWinJustEnded = ((ptWinWasEditing && !ptWinEditingNow) || ctx->ptWinEditEndedCmd) ? 1 : 0;
    ctx->ptWinEditEndedCmd = 0;

    // B3 + L5: Sync screenCtrl prevB/prevY/prevGrip/prevTrigger during editing
    // and on the commit/cancel frame, and latch held B, left Y, grip, and trigger
    // until released so an edit commit never closes the palette, toggles danmaku,
    // arms exit, starts screen adjust/grab, or sends host clicks.
    int rawPtTrig = (ctx->triggerDown[HAND_RIGHT] || ctx->triggerDown[HAND_LEFT]) ? 1 : 0;
    int rawPtGrip = (ctx->grabDown[HAND_RIGHT] || ctx->grabDown[HAND_LEFT]) ? 1 : 0;
    int rawPtB = (!ctx->padMode && actionBool(ctx, ctx->middleClickAction, HAND_RIGHT)) ? 1 : 0;
    int rawPtY = (!ctx->padMode && actionBool(ctx, ctx->middleClickAction, HAND_LEFT)) ? 1 : 0;
    int maskPtTrig = 0;
    int maskPtGrip = 0;
    int maskPtB = 0;
    int maskPtY = 0;
    if (ptWinEditingNow || ptWinJustEnded) {
        if (ptWinJustEnded) {
            ptWinSwallowLatch(&ctx->ptWinSwallow, rawPtTrig, rawPtGrip, rawPtB, rawPtY);
            if (ctx->triggerDown[HAND_RIGHT]) swallowTrigger(ctx, HAND_RIGHT);
            if (ctx->triggerDown[HAND_LEFT]) swallowTrigger(ctx, HAND_LEFT);
        }
        screenCtrlSyncButtons(&ctx->screenCtrl, rawPtTrig, rawPtGrip, rawPtB, rawPtY);
        if (rawPtB || rawPtY || ptWinJustEnded) {
            suppressMiddleButton = 1;
        }
        if (ptWinJustEnded && rawPtTrig) {
            suppressLeftButton = 1;
        }
        // Flush edit/palette haptics even while updateLocalMediaInput is bypassed.
        if (ctx->palettePendingHaptic != PALETTE_HAPTIC_NONE) {
            int hh = (ctx->paletteHapticHand >= 0 && ctx->paletteHapticHand < HAND_COUNT)
                    ? ctx->paletteHapticHand : HAND_RIGHT;
            applyPaletteHaptic(ctx, ctx->palettePendingHaptic, hh, f.now);
            ctx->palettePendingHaptic = PALETTE_HAPTIC_NONE;
        }
    } else {
        int mTrig = rawPtTrig, mGrip = rawPtGrip, mB = rawPtB, mY = rawPtY;
        ptWinSwallowStep(&ctx->ptWinSwallow, rawPtTrig, rawPtGrip, rawPtB, rawPtY,
                         &mTrig, &mGrip, &mB, &mY);
        maskPtTrig = (rawPtTrig && !mTrig) ? 1 : 0;
        maskPtGrip = (rawPtGrip && !mGrip) ? 1 : 0;
        maskPtB = (rawPtB && !mB) ? 1 : 0;
        maskPtY = (rawPtY && !mY) ? 1 : 0;
        if (maskPtTrig) suppressLeftButton = 1;
        if (maskPtB || maskPtY) suppressMiddleButton = 1;
    }

    // Where the handle is clear of the picture, so a trigger press there cannot
    // have been meant as a click
    int offPicture = f.hand >= 0 && (f.hitU[f.hand] < 0.0f || f.hitU[f.hand] > 1.0f
                                     || f.hitV[f.hand] < 0.0f || f.hitV[f.hand] > 1.0f);
    int hoverScreen = (f.hand >= 0 && f.hand < SRC_COUNT) ? f.hitScreen[f.hand] : 0;
    int hoverForGrab = (ctx->sessionKind != SESSION_KIND_DREAMA_HOST && hoverScreen > 0)
            ? HOVER_NONE : f.hover;
    if (!ptWinEditClaim && !ptWinEditingNow && !ptWinJustEnded && !maskPtGrip
            && !(sessionHasPalette(ctx) && (ctx->palette.dragging || ctx->dmZoneDrag.active
                                            || ctx->dmZoneOut.claimRay))) {
        applyGrab(ctx, f.aimPoses, f.aimValid, f.grab, f.hand, hoverForGrab, hoverScreen,
                  ctx->hoverCorner, offPicture, f.extraLayout, f.extraLayoutCount,
                  f.height, f.curved);
    }
    // A local drag let go before its ease square finished lands it here, and
    // the pose it lands on is the one worth keeping. A new move restarts the
    // ease; anything else that turns the screen meanwhile ends it.
    if (ctx->screenLevel.active) {
        ScreenManipTarget settleT;
        if (resolveScreenTarget(ctx, f.extraLayout, f.extraLayoutCount,
                                ctx->activeScreenId, 0, &settleT)
                && screenLevelSettle(&ctx->screenLevel, settleT.pose, ctx->lastInputNs)) {
            *settleT.poseDirtyFlag = 1;
            if (hasActiveExtraScreens(ctx)) {
                ctx->arrangeDirty = 1;
            }
        }
    }
    f.screenPose = ctx->screenPose;
    f.height = ctx->screenWidth * videoHOverW;
    f.radius = ctx->screenRadius;
    f.bar = barFrame(ctx);
    computeExtraScreenLayoutForInput(ctx, &f);

    if (sessionHasPalette(ctx) && !ptWinEditingNow && !ptWinJustEnded && !ptWinEditClaim) {
        updateLocalMediaInput(ctx, &f, paletteGrip, paletteGripValid, paletteGripTracked,
                              paletteHandTracking, maskPtTrig, maskPtGrip, maskPtB, maskPtY,
                              &suppressLeftButton, &suppressMiddleButton);
    }
    computeExtraScreenLayoutForInput(ctx, &f);

    // A handle stays lit while it is being dragged, however far the ray has
    // wandered from it in the meantime
    if (ctx->grabMode == GRAB_MOVE) {
        ctx->hoverKind = HOVER_BAR;
        ctx->hoverHandleScreen = ctx->activeScreenId;
    }
    else if (ctx->grabMode == GRAB_RESIZE) {
        ctx->hoverKind = HOVER_CORNER;
        ctx->hoverHandleScreen = ctx->activeScreenId;
    }
    else if (ctx->grabMode == GRAB_SPHERE) {
        ctx->hoverKind = HOVER_SCREEN;
        ctx->hoverHandleScreen = ctx->activeScreenId;
    }
    else {
        ctx->hoverKind = f.hover;
        ctx->hoverHandleScreen = (f.hand >= 0 && f.hand < SRC_COUNT) ? f.hitScreen[f.hand] : 0;
    }

    // Dreama Host per-screen move bar visibility & visual state (shows screen name
    // when hovering any screen, highlights when hovering the bar, glows while dragging).
    if (ctx->sessionKind == SESSION_KIND_DREAMA_HOST && !f.roomOn && !immersiveActive(ctx)
            && !ptWinEditClaim && !ptWinEditingNow && !ctx->screenAdjustActive
            && !ctx->pickerOpen && !ctx->cogOpen && !ctx->kbOpen
            && !ctx->exitConfirmOpen && !ctx->reportOpen && !ctx->hintOpen) {
        if (ctx->grabMode == GRAB_MOVE) {
            ctx->barScreenShown = ctx->activeScreenId;
            ctx->barStateShown = HOST_BAR_STATE_DRAG;
        }
        else if (ctx->grabMode == GRAB_NONE && f.hand >= 0 && !rayHidden) {
            if (f.hover == HOVER_BAR) {
                ctx->barScreenShown = f.hitScreen[f.hand];
                ctx->barStateShown = HOST_BAR_STATE_HOVER;
            }
            else if (f.hover == HOVER_SCREEN) {
                ctx->barScreenShown = f.hitScreen[f.hand];
                ctx->barStateShown = HOST_BAR_STATE_REST;
            }
            else {
                ctx->barScreenShown = -1;
                ctx->barStateShown = HOST_BAR_STATE_REST;
            }
        }
        else {
            ctx->barScreenShown = -1;
            ctx->barStateShown = HOST_BAR_STATE_REST;
        }
    }
    else {
        ctx->barScreenShown = -1;
        ctx->barStateShown = HOST_BAR_STATE_REST;
    }

    ctx->screenOrientation = f.screenPose.orientation;
    ctx->beamVisible = 0;
    ctx->beamFree = 0;
    ctx->beamDotOnly = 0;
    // Eyes aim by looking, so a ray out of the face would be nonsense, and a
    // cursor riding on them shakes too much to be anything but a distraction.
    // Gaze draws nothing: the handle lighting up is the feedback.
    // A grab the eyes started counts as theirs though a hand carries it
    ctx->beamGaze = ctx->grabMode != GRAB_NONE
            ? (ctx->grabByGaze || ctx->grabHand == SRC_GAZE) : f.hand == SRC_GAZE;

    if (ctx->grabMode != GRAB_NONE) {
        ctx->hoverScreenIndex = -1;
        beamToHandle(ctx, &f);
        updateStickBadgePose(ctx, &f);
        writeInputPose(ctx, out);
        handBack(env, ctx, out, outArr);
        return;
    }

    if (!ctx->pointerOn) {
        ctx->hoverScreenIndex = -1;
        // The ray still shows on the handles, the grid, and during passthrough-window editing
        if (ptWinEditClaim && ctx->ptWinEdit.hasBeamHit && f.headValid
                && ctx->ptWinEditHandActive >= 0 && ctx->ptWinEditHandActive < HAND_COUNT
                && f.aimValid[ctx->ptWinEditHandActive]) {
            int eh = ctx->ptWinEditHandActive;
            Vec3 hitFrame = ctx->ptWinEdit.beamHit;
            if (f.xform.toHead && f.xform.ok) {
                XrPosef hp = { { 0.0f, 0.0f, 0.0f, 1.0f }, { hitFrame.x, hitFrame.y, hitFrame.z } };
                XrPosef inView = poseInFrame(f.xform.head, hp);
                hitFrame = (Vec3){ inView.position.x, inView.position.y, inView.position.z };
            }
            ctx->beamStart = f.aimPoses[eh].position;
            ctx->beamEnd.x = hitFrame.x;
            ctx->beamEnd.y = hitFrame.y;
            ctx->beamEnd.z = hitFrame.z;
            ctx->beamVisible = 1;
            ctx->beamFree = 0;
            ctx->beamDotOnly = !beamEndAhead(f.aimPoses[eh], hitFrame);
        } else if (f.hand >= 0 && f.hover != HOVER_NONE && f.hover != HOVER_SCREEN && !rayHidden) {
            beamToFurniture(ctx, &f);
        }
        updateStickBadgePose(ctx, &f);
        ctx->buttonsDown = 0;
        writeInputPose(ctx, out);
        handBack(env, ctx, out, outArr);
        return;
    }

    // The bar, the button, the picker and the palette all sit off the picture,
    // so pointing at them must not drag the host cursor to the edge or click
    // through onto the Mac desktop.
    int hasPal = sessionHasPalette(ctx);
    int paletteBusy = hasPal
            && (ctx->palette.dragging || ctx->paletteSliderDragging);
    int hit = ptWinEditClaim ? 0 : screenRemoteDesktopMouseAllowed(
            hasPal, f.hover, f.hand, rayHidden, paletteBusy,
            hasPal && ctx->screenCtrl.adjustActive,
            hasPal ? ctx->grabMode : 0);
    if (!rayHidden && (f.hover == HOVER_BAR || f.hover == HOVER_ENVBUTTON || f.hover == HOVER_PICKER
            || f.hover == HOVER_HINT || f.hover == HOVER_HALO || f.hover == HOVER_COGBUTTON
            || f.hover == HOVER_COGPANEL || f.hover == HOVER_KBBUTTON
            || f.hover == HOVER_KBPANEL || f.hover == HOVER_EXITBUTTON
            || f.hover == HOVER_EXITPROMPT || f.hover == HOVER_STEREOBUTTON
            || f.hover == HOVER_RAYBUTTON || f.hover == HOVER_AIMBUTTON
            || f.hover == HOVER_PADBUTTON || f.hover == HOVER_REPORT
            || f.hover == HOVER_PALETTE || f.hover == HOVER_PALETTE_DEADZONE
            || f.hover == HOVER_DANMAKU_ZONE)
            && f.headValid && f.hand >= 0) {
        beamToFurniture(ctx, &f);
    }
    sendPointer(ctx, &f, hit);
    // While editing the passthrough window and not hovering UI panels, end the
    // laser beam cleanly on the desk hit point so the user sees exact aim on the desk.
    if (ptWinEditClaim && ctx->ptWinEdit.hasBeamHit && f.headValid
            && ctx->ptWinEditHandActive >= 0 && ctx->ptWinEditHandActive < HAND_COUNT
            && f.aimValid[ctx->ptWinEditHandActive]) {
        int eh = ctx->ptWinEditHandActive;
        Vec3 hitFrame = ctx->ptWinEdit.beamHit;
        if (f.xform.toHead && f.xform.ok) {
            XrPosef hp = { { 0.0f, 0.0f, 0.0f, 1.0f }, { hitFrame.x, hitFrame.y, hitFrame.z } };
            XrPosef inView = poseInFrame(f.xform.head, hp);
            hitFrame = (Vec3){ inView.position.x, inView.position.y, inView.position.z };
        }
        ctx->beamStart = f.aimPoses[eh].position;
        ctx->beamEnd.x = hitFrame.x;
        ctx->beamEnd.y = hitFrame.y;
        ctx->beamEnd.z = hitFrame.z;
        ctx->beamVisible = 1;
        ctx->beamFree = 0;
        ctx->beamDotOnly = !beamEndAhead(f.aimPoses[eh], hitFrame);
    }
    // Round the viewer the picture's panel is only where the subtitles hang,
    // and not drawn: a ray ended on it ran 8 m out to a dot on nothing. Java
    // still has the point; the ray runs free as aimed at nothing, unless the
    // bar is on that panel (no dock could be made).
    if (hit && ctx->beamVisible
            && !pointerEndsOnPanel(ctx->localMedia && immersiveActive(ctx),
                                   immersiveTransportShown(ctx))) {
        ctx->beamVisible = 0;
        ctx->beamDotOnly = 0;
    }
    // C5: While adjusting screen distance/size with controller, keep the laser ray visibly
    // ending on the screen at its live distance (re-projected against the updated screenPose),
    // where the ray meets the screen: pointing off it, at its nearest edge; pointing away from
    // it (before, at its centre, whichever way that was), the ray runs into the room. The hit
    // behind the hand (it has gone through a near screen's plane) is the cursor alone: drawn
    // from the hand the ray ran back to it.
    if (sessionHasPalette(ctx) && ctx->screenCtrl.adjustActive && !ctx->screenCtrl.adjustByHand
            && f.headValid) {
        int ah = (ctx->screenAdjustHand >= 0 && ctx->screenAdjustHand < HAND_COUNT
                  && f.aimValid[ctx->screenAdjustHand])
                ? ctx->screenAdjustHand
                : ((f.hand >= 0 && f.hand < HAND_COUNT && f.aimValid[f.hand]) ? f.hand : -1);
        XrPosef aPose;
        float aW, aH, aR;
        int aCurved;
        readInputScreenGeom(ctx, &f, ctx->activeScreenId, &aPose, &aW, &aH, &aR, &aCurved);
        float au = 0.5f, av = 0.5f;
        if (ah >= 0 && screenPick(f.aimPoses[ah], aPose, aW, aH, aR, aCurved, &au, &av)) {
            if (au < 0.0f) au = 0.0f;
            if (au > 1.0f) au = 1.0f;
            if (av < 0.0f) av = 0.0f;
            if (av > 1.0f) av = 1.0f;
            Vec3 endPt = screenPoint(au, av, aPose, aW, aH, aR, aCurved);
            ctx->beamStart = f.aimPoses[ah].position;
            ctx->beamEnd.x = endPt.x;
            ctx->beamEnd.y = endPt.y;
            ctx->beamEnd.z = endPt.z;
            ctx->beamVisible = 1;
            ctx->beamFree = 0;
            ctx->beamDotOnly = !beamEndAhead(f.aimPoses[ah], endPt);
        }
    }
    updateButtons(ctx, &f, hit, suppressLeftButton, suppressMiddleButton);
    if (sessionIsRemoteDesktop(ctx)) {
        updateScroll(ctx, &f, hit);
    }
    beamIntoRoom(ctx, &f);
    if (rayHidden) {
        ctx->beamVisible = 0;
        ctx->beamFree = 0;
        ctx->beamDotOnly = 0;
    }
    updateStickBadgePose(ctx, &f);

    writeInputPose(ctx, out);
    out[IN_PICKER_PICK] = (float)ctx->pickerPick;
    handBack(env, ctx, out, outArr);
}

// The host's rumble on gamepad mode's pad, the two motors as the host sent
// them, each word arming a pulse on the next input pass. Frame loop only.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetRumble(JNIEnv* env, jobject thiz,
                                                            jlong handle, jint lowMotor,
                                                            jint highMotor) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    padRumbleAsk(&ctx->rumble, lowMotor, highMotor);
    int on = ctx->rumble.want[HAND_LEFT] > 0.0f || ctx->rumble.want[HAND_RIGHT] > 0.0f;
    if (on && !ctx->rumbleOn) {
        ctx->rumblePulses = 0;
        for (int h = 0; h < HAND_COUNT; h++) {
            ctx->rumbleResultSaid[h] = 0;
        }
        LOGI("rumble from the host: low %.2f on the left, high %.2f on the right%s",
             ctx->rumble.want[HAND_LEFT], ctx->rumble.want[HAND_RIGHT],
             !ctx->hapticBound ? ", but no vibration is bound"
                               : (ctx->padAttached ? "" : ", the pad not plugged in"));
    }
    else if (!on && ctx->rumbleOn) {
        LOGI("rumble from the host stopped after %ld pulses", ctx->rumblePulses);
    }
    ctx->rumbleOn = on;
}

// Puts back a placement saved from a previous session. Marking the sliders as
// already seen stops the first frame taking the screen straight back off it.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetScreenPose(JNIEnv* env, jobject thiz,
                                                                jlong handle, jfloatArray poseArr,
                                                                jboolean hasExplicitPitch,
                                                                jfloatArray faceRefArr,
                                                                jfloatArray nearArr) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || poseArr == NULL) {
        return;
    }
    float p[POSE_VALUES];
    if ((*env)->GetArrayLength(env, poseArr) < POSE_VALUES) {
        return;
    }
    (*env)->GetFloatArrayRegion(env, poseArr, 0, POSE_VALUES, p);

    float maxW = sessionHasPalette(ctx) ? SCREEN_LOCAL_MAX_WIDTH : SCREEN_STREAM_MAX_WIDTH;
    if (p[7] < SCREEN_MIN_WIDTH || p[7] > maxW || p[8] <= 0.0f) {
        LOGW("stored screen placement out of range, ignoring it");
        return;
    }
    // Anything below zero means the panel never set a curve, and anything else
    // out of range is not worth trusting either
    ctx->panelCurve = (p[9] >= 0.0f && p[9] <= 1.0f) ? p[9] : -1.0f;

    ctx->screenPose.position.x = p[0];
    ctx->screenPose.position.y = p[1];
    ctx->screenPose.position.z = p[2];
    ctx->screenPose.orientation.x = p[3];
    ctx->screenPose.orientation.y = p[4];
    ctx->screenPose.orientation.z = p[5];
    ctx->screenPose.orientation.w = p[6];
    ctx->screenPose.orientation = quatNorm(ctx->screenPose.orientation);
    {
        // The pose comes back exactly as it was last seen. The cog Tilt offset is read against
        // the point it was squared to, saved with it, so the first Height or Tilt nudge after a
        // restart does not swing it. A pose saved without that point (by an earlier build) is
        // restored exactly as those did: re-aimed at the origin.
        int faceActive = screenFaceViewerActive(sessionHasPalette(ctx), roomEffective(ctx) > 0,
                                                ctx->screenFaceViewer);
        float ref[FACE_REF_VALUES] = { 0.0f, 0.0f, 0.0f };
        int hasFaceRef = faceRefArr != NULL
                && (*env)->GetArrayLength(env, faceRefArr) >= FACE_REF_VALUES;
        if (hasFaceRef) {
            (*env)->GetFloatArrayRegion(env, faceRefArr, 0, FACE_REF_VALUES, ref);
        }
        Vec3 savedRef = { ref[0], ref[1], ref[2] };
        screenRestoreSavedPose(&ctx->screenPose, faceActive, hasExplicitPitch ? 1 : 0,
                               hasFaceRef, savedRef, COG_TILT_MAX, &ctx->screenTiltOffset,
                               &ctx->screenFaceRef);
    }
    ctx->screenWidth = p[7];
    ctx->screenRadius = p[8];
    ctx->screenPlacedDistM = screenPlacedDistanceFromOrigin(ctx->screenPose);
    {
        // Where it was put and the near-screen state it was in, saved with it: the latch goes
        // on reading the distance the user set rather than the origin's, from the state it was
        // left in, so a screen at 1.15 m comes back as the band or the strip it went as
        float nv[NEAR_VALUES] = { 0.0f, 0.0f };
        int hasNear = nearArr != NULL && (*env)->GetArrayLength(env, nearArr) >= NEAR_VALUES;
        if (hasNear) {
            (*env)->GetFloatArrayRegion(env, nearArr, 0, NEAR_VALUES, nv);
        }
        overlaySurroundNearRestore(hasNear ? nv : NULL, ctx->screenPose, &ctx->screenSetDist,
                                   &ctx->danmaku.screenNear, &ctx->danmaku.screenNearSeeded);
    }
    ctx->danmaku.surroundReanchorPending = 1;
    ctx->placementValid = 1;
    ctx->poseNeedsCurveMigration = 1;
    ctx->sliderSeen = 0;
    LOGI("restored screen placement %.2f %.2f %.2f, %.2f m wide",
         p[0], p[1], p[2], p[7]);
}

// Whether this session may show the hand lock hint: hands on, and the hint not
// put away for good in an earlier one. Handed down before the first frame.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetHandHint(JNIEnv* env, jobject thiz,
                                                              jlong handle, jboolean wanted) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    ctx->hintWanted = wanted && ctx->handsEnabled;
    LOGI("hand lock hint %s", ctx->hintWanted ? "shows the first time a hand points"
                              : ctx->handsEnabled ? "put away for good in an earlier session"
                                                  : "not wanted, hands are off");
}

// Whether trigger+stick enters screen adjustment in local playback (§3.8, §6.4 Rule 12)
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetTriggerScreenAdjust(JNIEnv* env, jobject thiz,
                                                                         jlong handle,
                                                                         jboolean enabled) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    ctx->triggerScreenAdjustOn = enabled ? 1 : 0;
    LOGI("depth3d: trigger screen adjust %s", enabled ? "on" : "off");
}

// G2/A1/A2: Whether the screen tilts in pitch + yaw to face the viewer (local playback only).
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetScreenFaceViewer(JNIEnv* env, jobject thiz,
                                                                      jlong handle,
                                                                      jboolean enabled) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    int next = enabled ? 1 : 0;
    int prev = ctx->screenFaceViewer;
    ctx->screenFaceViewer = next;
    if (sessionHasPalette(ctx) && ctx->placementValid && !roomHangsPicture(ctx) && next != prev) {
        // Off: the offset is read against, and the yaw kept toward, the point the screen faces
        // now. On: it faces the viewer where they are, as the next drag would.
        Vec3 refPos = ctx->screenFaceRef;
        if (!next) {
            // Turning OFF: capture current cog tilt offset (if any) before removing auto-pitch
            ctx->screenTiltOffset = screenCogReadTiltRad(ctx->screenPose, refPos, 1, COG_TILT_MAX);
        }
        else {
            refPos = (Vec3){ ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
            ctx->screenFaceRef = refPos;
        }
        screenToggleFaceViewerPose(&ctx->screenPose, refPos, ctx->screenTiltOffset, next);
    }
    LOGI("depth3d: screen face viewer %s", enabled ? "on" : "off");
}

// Thread-safe passthrough window ("透视键盘区") full configuration setter from Java/UI.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetPassthroughWindow(JNIEnv* env, jobject thiz,
                                                                       jlong handle,
                                                                       jboolean enabled,
                                                                       jboolean hasRegion,
                                                                       jfloat cx, jfloat cy,
                                                                       jfloat cz, jfloat width,
                                                                       jfloat depth,
                                                                       jfloat boxHeight,
                                                                       jfloat yaw,
                                                                       jint frameKind,
                                                                       jint cmdSeq) {
    (void)env;
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || !ctx->localCmdLockReady) {
        return;
    }
    PtWinRect cfg;
    ptWinInitDefault(&cfg);
    cfg.enabled = enabled ? 1 : 0;
    cfg.hasRegion = hasRegion ? 1 : 0;
    cfg.frameKind = (frameKind == PT_WIN_FRAME_STAGE) ? PT_WIN_FRAME_STAGE : PT_WIN_FRAME_LOCAL;
    cfg.center.x = cx;
    cfg.center.y = cy;
    cfg.center.z = cz;
    cfg.width = width;
    cfg.depth = depth;
    cfg.boxHeight = boxHeight;
    cfg.yaw = yaw;
    ptWinClampRect(&cfg);

    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.hasPtWinConfig = 1;
    ctx->localPending.ptWinConfig = cfg;
    ctx->localPending.hasPtWinEnabled = 0;
    ctx->localPending.hasPtWinCmdSeq = 1;
    ctx->localPending.ptWinCmdSeq = (int)cmdSeq;
    pthread_mutex_unlock(&ctx->localCmdLock);
}

// Thread-safe lightweight toggle setter (L3): updates enabled state without
// overwriting live edited native geometry with a stale Java cache.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetPassthroughWindowEnabled(JNIEnv* env,
                                                                              jobject thiz,
                                                                              jlong handle,
                                                                              jboolean enabled,
                                                                              jint cmdSeq) {
    (void)env;
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || !ctx->localCmdLockReady) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.hasPtWinEnabled = 1;
    ctx->localPending.ptWinEnabledVal = enabled ? 1 : 0;
    ctx->localPending.hasPtWinCmdSeq = 1;
    ctx->localPending.ptWinCmdSeq = (int)cmdSeq;
    pthread_mutex_unlock(&ctx->localCmdLock);
}

// Thread-safe passthrough window edit mode command (PT_WIN_EDIT_CMD_*).
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetPassthroughWindowEdit(JNIEnv* env,
                                                                           jobject thiz,
                                                                           jlong handle,
                                                                           jint cmd,
                                                                           jint cmdSeq) {
    (void)env;
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || !ctx->localCmdLockReady) {
        return;
    }
    pthread_mutex_lock(&ctx->localCmdLock);
    ctx->localPending.ptWinEditCmd = (int)cmd;
    ctx->localPending.hasPtWinCmdSeq = 1;
    ctx->localPending.ptWinCmdSeq = (int)cmdSeq;
    pthread_mutex_unlock(&ctx->localCmdLock);
}
