// The OpenXR instance, session and swapchains, the session state machine,
// and the JNI entry points that bring the renderer up and take it down.
#include "xr_renderer.h"
#include "xr_depthmap.h"

#include <openxr/openxr_reflection.h>

// Every XrResult by its name, which is what a log should carry and what
// anyone reading it will search for
const char* xrResultName(XrResult res) {
    switch (res) {
#define XR_RESULT_NAME_CASE(name, value) case name: return #name;
        XR_LIST_ENUM_XrResult(XR_RESULT_NAME_CASE)
#undef XR_RESULT_NAME_CASE
        default:
            return "unknown XrResult";
    }
}

// The last call checkXr saw fail on this thread, which a start that stops
// goes on to name
static __thread XrResult lastFailedResult;
static __thread const char* lastFailedCall;

static void forgetLastFailure(void) {
    lastFailedResult = XR_SUCCESS;
    lastFailedCall = NULL;
}

int checkXr(XrResult res, const char* what) {
    if (XR_FAILED(res)) {
        LOGE("%s failed: %d %s", what, res, xrResultName(res));
        lastFailedResult = res;
        lastFailedCall = what;
        return 0;
    }
    return 1;
}

// Room for every extension a runtime has been seen to offer, about a hundred,
// with plenty over
#define START_EXTS_MAX 8192

// What a start got through and where it stopped. Filled in as init goes and
// only kept if it fails, so a report from a headset nobody here has can say
// which step it was, what the runtime answered and what it offered.
struct StartReport {
    char step[16];
    char call[64];
    XrResult result;
    char detail[192];
    char runtime[XR_MAX_RUNTIME_NAME_SIZE + 32];
    // Space separated, as the runtime offered them and as the instance asked
    char offered[START_EXTS_MAX];
    char requested[1024];
};

// The last start that stopped, for Java to take once nativeInit has returned.
// Locked, since a start Java gave up waiting for can still be finishing.
static struct StartReport failedStart;
static int failedStartSet;
static pthread_mutex_t failedStartLock = PTHREAD_MUTEX_INITIALIZER;

// Process-wide OpenXR loader initialization. On Android the Khronos loader
// stores the context passed to xrInitializeLoaderKHR in a process singleton
// and forwards the call to the runtime; initializing once with a single
// global ref to the Application context avoids pinning Activity instances.
static pthread_mutex_t loaderInitLock = PTHREAD_MUTEX_INITIALIZER;
static int loaderInitialized;
static jobject loaderAppContext;

// Notes the step a start stopped at, the call there and its answer. The first
// stop is the one that counts: anything after it is the start unwinding.
static void startStopped(XrCtx* ctx, const char* step, const char* call, XrResult result) {
    struct StartReport* r = ctx->start;
    if (r == NULL || r->step[0] != '\0') {
        return;
    }
    snprintf(r->step, sizeof(r->step), "%s", step);
    snprintf(r->call, sizeof(r->call), "%s", call != NULL ? call : "");
    r->result = result;
}

// The same, for a call checkXr has just seen fail
static void startStoppedAtLast(XrCtx* ctx, const char* step) {
    startStopped(ctx, step, lastFailedCall, lastFailedResult);
}

// A few words more about the stop just noted, where the answer alone does not
// say enough
static void startDetail(XrCtx* ctx, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static void startDetail(XrCtx* ctx, const char* fmt, ...) {
    struct StartReport* r = ctx->start;
    if (r == NULL || r->detail[0] != '\0') {
        return;
    }
    va_list args;
    va_start(args, fmt);
    vsnprintf(r->detail, sizeof(r->detail), fmt, args);
    va_end(args);
}

// Adds a name to a space separated list, leaving it whole if it will not fit
static void appendName(char* list, size_t size, const char* name) {
    size_t used = strlen(list);
    size_t need = strlen(name) + (used > 0 ? 1 : 0);
    if (used + need >= size) {
        return;
    }
    snprintf(list + used, size - used, "%s%s", used > 0 ? " " : "", name);
}

// Hands the report of a start that stopped to where Java can take it, with a
// line in the log saying where that was. Java logs the whole of it as a block.
static void publishStartFailure(XrCtx* ctx) {
    struct StartReport* r = ctx->start;
    if (r == NULL) {
        return;
    }
    if (r->step[0] == '\0') {
        startStoppedAtLast(ctx, "unknown");
    }
    snprintf(r->runtime, sizeof(r->runtime), "%s", ctx->runtimeLabel);
    LOGE("VR start stopped at %s: %s %s%s%s", r->step, r->call,
         r->result != XR_SUCCESS ? xrResultName(r->result) : "",
         r->detail[0] != '\0' ? ", " : "", r->detail);

    pthread_mutex_lock(&failedStartLock);
    failedStart = *r;
    failedStartSet = 1;
    pthread_mutex_unlock(&failedStartLock);
}

// An EGL call that failed, with its error, which a later EGL call would reset
static int eglFailed(XrCtx* ctx, const char* call, const char* why) {
    EGLint error = eglGetError();
    LOGE("%s failed: 0x%x%s%s", call, error, why != NULL ? ", " : "", why != NULL ? why : "");
    startStopped(ctx, "egl", call, XR_SUCCESS);
    if (why != NULL) {
        startDetail(ctx, "%s", why);
    }
    else {
        startDetail(ctx, "EGL error 0x%x", error);
    }
    return 0;
}

static int initEgl(XrCtx* ctx) {
    ctx->eglDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (ctx->eglDisplay == EGL_NO_DISPLAY) {
        return eglFailed(ctx, "eglGetDisplay", NULL);
    }
    if (!eglInitialize(ctx->eglDisplay, NULL, NULL)) {
        return eglFailed(ctx, "eglInitialize", NULL);
    }

    const EGLint configAttribs[] = {
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_NONE
    };
    EGLint numConfigs = 0;
    if (!eglChooseConfig(ctx->eglDisplay, configAttribs, &ctx->eglConfig, 1, &numConfigs)) {
        return eglFailed(ctx, "eglChooseConfig", NULL);
    }
    if (numConfigs < 1) {
        return eglFailed(ctx, "eglChooseConfig", "no RGBA8 ES3 pbuffer config");
    }

    const EGLint contextAttribs[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    ctx->eglContext = eglCreateContext(ctx->eglDisplay, ctx->eglConfig, EGL_NO_CONTEXT, contextAttribs);
    if (ctx->eglContext == EGL_NO_CONTEXT) {
        return eglFailed(ctx, "eglCreateContext", NULL);
    }

    // The context needs a surface current but everything renders to FBOs
    const EGLint pbufferAttribs[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
    ctx->eglPbuffer = eglCreatePbufferSurface(ctx->eglDisplay, ctx->eglConfig, pbufferAttribs);
    if (ctx->eglPbuffer == EGL_NO_SURFACE) {
        return eglFailed(ctx, "eglCreatePbufferSurface", NULL);
    }

    if (!eglMakeCurrent(ctx->eglDisplay, ctx->eglPbuffer, ctx->eglPbuffer, ctx->eglContext)) {
        return eglFailed(ctx, "eglMakeCurrent", NULL);
    }

    return 1;
}

// Room for every extension this renderer knows how to ask for, with a little
// to spare
#define MAX_ENABLED_EXTS 20

// Adds an extension to the list handed to xrCreateInstance, within the list's
// own bound rather than past it
static void enableExt(const char** list, uint32_t* count, const char* name) {
    if (*count >= MAX_ENABLED_EXTS) {
        LOGW("no room to enable %s, leaving it out", name);
        return;
    }
    list[(*count)++] = name;
}

// The few results a user's log is likely to carry, spelled out
static const char* xrResultMeaning(XrResult res) {
    switch (res) {
        case XR_ERROR_RUNTIME_UNAVAILABLE:
            return "no OpenXR runtime answered the loader";
        case XR_ERROR_RUNTIME_FAILURE:
            return "the OpenXR runtime failed";
        case XR_ERROR_INITIALIZATION_FAILED:
            return "initialization failed";
        case XR_ERROR_API_VERSION_UNSUPPORTED:
            return "API version unsupported";
        case XR_ERROR_FORM_FACTOR_UNAVAILABLE:
            return "headset not available";
        default:
            return "see XrResult in openxr.h";
    }
}

static XrResult initXrLoaderOnce(JNIEnv* env, JavaVM* vm, jobject appContext,
                                 int* outHasInitLoader) {
    pthread_mutex_lock(&loaderInitLock);
    if (loaderInitialized) {
        if (outHasInitLoader != NULL) {
            *outHasInitLoader = 1;
        }
        pthread_mutex_unlock(&loaderInitLock);
        return XR_SUCCESS;
    }

    PFN_xrInitializeLoaderKHR initLoader = NULL;
    xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR",
                          (PFN_xrVoidFunction*)&initLoader);
    if (outHasInitLoader != NULL) {
        *outHasInitLoader = initLoader != NULL;
    }
    if (initLoader == NULL) {
        pthread_mutex_unlock(&loaderInitLock);
        return XR_SUCCESS;
    }

    if (loaderAppContext == NULL && appContext != NULL) {
        loaderAppContext = (*env)->NewGlobalRef(env, appContext);
    }
    if (loaderAppContext == NULL) {
        LOGE("xrInitializeLoaderKHR: missing Application context");
        pthread_mutex_unlock(&loaderInitLock);
        return XR_ERROR_VALIDATION_FAILURE;
    }

    XrLoaderInitInfoAndroidKHR loaderInfo = { XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR };
    loaderInfo.applicationVM = vm;
    loaderInfo.applicationContext = loaderAppContext;
    XrResult loaderResult = initLoader((XrLoaderInitInfoBaseHeaderKHR*)&loaderInfo);
    if (checkXr(loaderResult, "xrInitializeLoaderKHR")) {
        loaderInitialized = 1;
        LOGEV("OpenXR loader initialized once with Application context");
    }
    pthread_mutex_unlock(&loaderInitLock);
    return loaderResult;
}

static int initXrInstance(JNIEnv* env, XrCtx* ctx, jobject appContext) {
    forgetLastFailure();
    int hasInitLoader = 0;
    XrResult loaderResult = initXrLoaderOnce(env, ctx->vm, appContext, &hasInitLoader);

    // The failure a user is most likely to meet is here: on Android the loader
    // finds the runtime through the OS's OpenXR runtime broker, and a headset
    // without one, or one that refuses this app, answers with no runtime at
    // all. Nothing further along can work without it, so it is said plainly.
    uint32_t extCount = 0;
    XrResult listed = xrEnumerateInstanceExtensionProperties(NULL, 0, &extCount, NULL);
    if (XR_FAILED(listed)) {
        LOGE("xrEnumerateInstanceExtensionProperties failed: %d %s, %s", listed,
             xrResultName(listed), xrResultMeaning(listed));
        // A loader that could not start itself is the more likely cause
        if (!hasInitLoader) {
            startStopped(ctx, "loader", "xrInitializeLoaderKHR", XR_SUCCESS);
            startDetail(ctx, "the loader has no xrInitializeLoaderKHR");
        }
        else if (XR_FAILED(loaderResult)) {
            startStopped(ctx, "loader", "xrInitializeLoaderKHR", loaderResult);
        }
        else {
            startStopped(ctx, "runtime", "xrEnumerateInstanceExtensionProperties", listed);
        }
        return 0;
    }
    XrExtensionProperties* exts = calloc(extCount, sizeof(XrExtensionProperties));
    if (extCount > 0 && exts == NULL) {
        LOGE("no memory for %u extension properties", extCount);
        return 0;
    }
    for (uint32_t i = 0; i < extCount; i++) {
        exts[i].type = XR_TYPE_EXTENSION_PROPERTIES;
    }
    xrEnumerateInstanceExtensionProperties(NULL, extCount, &extCount, exts);

    int haveGles = 0, haveAndroidCreate = 0;
    LOGEV("runtime offers %u OpenXR extensions", extCount);
    for (uint32_t i = 0; i < extCount; i++) {
        LOGI("  extension %s", exts[i].extensionName);
        if (ctx->start != NULL) {
            appendName(ctx->start->offered, sizeof(ctx->start->offered), exts[i].extensionName);
        }
        if (!strcmp(exts[i].extensionName, XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME)) haveGles = 1;
        if (!strcmp(exts[i].extensionName, XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME)) haveAndroidCreate = 1;
        if (!strcmp(exts[i].extensionName, XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME)) ctx->cylinderSupported = 1;
        if (!strcmp(exts[i].extensionName, XR_KHR_COMPOSITION_LAYER_EQUIRECT2_EXTENSION_NAME)) ctx->equirect2Supported = 1;
        if (!strcmp(exts[i].extensionName, XR_BD_CONTROLLER_INTERACTION_EXTENSION_NAME)) ctx->picoInteraction = 1;
        if (!strcmp(exts[i].extensionName, XR_EXT_HAND_INTERACTION_EXTENSION_NAME)) ctx->handInteraction = 1;
        if (!strcmp(exts[i].extensionName, XR_MSFT_HAND_INTERACTION_EXTENSION_NAME)) ctx->msftHandInteraction = 1;
        if (!strcmp(exts[i].extensionName, XR_EXT_HAND_TRACKING_EXTENSION_NAME)) ctx->handTracking = 1;
        if (!strcmp(exts[i].extensionName, XR_FB_HAND_TRACKING_AIM_EXTENSION_NAME)) ctx->handAimOffered = 1;
        if (!strcmp(exts[i].extensionName, XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME)) ctx->eyeGaze = 1;
        if (!strcmp(exts[i].extensionName, XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME)) ctx->layerSettingsSupported = 1;
        if (!strcmp(exts[i].extensionName, XR_META_VIRTUAL_KEYBOARD_EXTENSION_NAME)) ctx->virtualKeyboardSupported = 1;
        if (!strcmp(exts[i].extensionName, XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME)) ctx->refreshRateSupported = 1;
        if (!strcmp(exts[i].extensionName, XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME)) ctx->perfSettingsSupported = 1;
        if (!strcmp(exts[i].extensionName, XR_KHR_COMPOSITION_LAYER_COLOR_SCALE_BIAS_EXTENSION_NAME)) ctx->colorScaleSupported = 1;
        if (!strcmp(exts[i].extensionName, XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME)) ctx->convertTimespecSupported = 1;
    }
    free(exts);

    // One gate for the whole feature. With it off none of the hand extensions
    // are enabled, so no hand profile is ever current and everything
    // downstream sees a headset with only controllers.
    if (!ctx->handsEnabled) {
        ctx->handInteraction = 0;
        ctx->msftHandInteraction = 0;
        ctx->handTracking = 0;
        ctx->handAimOffered = 0;
        LOGI("hand tracking off by preference");
    }

    if (!haveGles || !haveAndroidCreate) {
        LOGE("required OpenXR extensions missing (gles=%d androidCreate=%d)", haveGles, haveAndroidCreate);
        if (extCount == 0) {
            // Answered, but with nothing, which is no runtime to speak of
            startStopped(ctx, "runtime", "xrEnumerateInstanceExtensionProperties", listed);
            startDetail(ctx, "the runtime offered no extensions");
        }
        else {
            startStopped(ctx, "extensions", "", XR_SUCCESS);
            startDetail(ctx, "missing%s%s",
                        haveGles ? "" : " " XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME,
                        haveAndroidCreate ? "" : " " XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME);
        }
        return 0;
    }

    const char* enabledExts[MAX_ENABLED_EXTS];
    uint32_t enabledCount = 0;
    enableExt(enabledExts, &enabledCount, XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME);
    enableExt(enabledExts, &enabledCount, XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME);
    if (ctx->cylinderSupported) {
        enableExt(enabledExts, &enabledCount, XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME);
    }
    // The sphere a VR180 or VR360 goes up on, where the runtime has one
    LOGEV("equirect2 layer %s", ctx->equirect2Supported ? "offered, enabling" : "not offered");
    if (ctx->equirect2Supported) {
        enableExt(enabledExts, &enabledCount, XR_KHR_COMPOSITION_LAYER_EQUIRECT2_EXTENSION_NAME);
    }
    if (ctx->picoInteraction) {
        enableExt(enabledExts, &enabledCount, XR_BD_CONTROLLER_INTERACTION_EXTENSION_NAME);
    }
    if (ctx->handInteraction) {
        enableExt(enabledExts, &enabledCount, XR_EXT_HAND_INTERACTION_EXTENSION_NAME);
    }
    // Some runtimes will not honour the hand interaction profile unless the
    // tracking extension is enabled next to it
    if (ctx->handTracking) {
        enableExt(enabledExts, &enabledCount, XR_EXT_HAND_TRACKING_EXTENSION_NAME);
    }
    // A pinch flag beside the joints, for runtimes with no hand profile to
    // bind one through. It extends the joint locate, so it needs the above.
    ctx->handAimOffered = ctx->handAimOffered && ctx->handTracking;
    if (ctx->handAimOffered) {
        enableExt(enabledExts, &enabledCount, XR_FB_HAND_TRACKING_AIM_EXTENSION_NAME);
    }
    if (ctx->eyeGaze) {
        enableExt(enabledExts, &enabledCount, XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME);
    }
    if (ctx->msftHandInteraction) {
        enableExt(enabledExts, &enabledCount, XR_MSFT_HAND_INTERACTION_EXTENSION_NAME);
    }
    if (ctx->layerSettingsSupported) {
        enableExt(enabledExts, &enabledCount, XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME);
    }
    if (ctx->refreshRateSupported) {
        enableExt(enabledExts, &enabledCount, XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    }
    if (ctx->perfSettingsSupported) {
        enableExt(enabledExts, &enabledCount, XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
    }
    if (ctx->colorScaleSupported) {
        enableExt(enabledExts, &enabledCount, XR_KHR_COMPOSITION_LAYER_COLOR_SCALE_BIAS_EXTENSION_NAME);
    }
    if (ctx->convertTimespecSupported) {
        enableExt(enabledExts, &enabledCount, XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME);
    }
    if (startFailKnob("instance")) {
        enableExt(enabledExts, &enabledCount, "XR_MOONLIGHT_no_such_extension");
    }
    if (ctx->start != NULL) {
        for (uint32_t i = 0; i < enabledCount; i++) {
            appendName(ctx->start->requested, sizeof(ctx->start->requested), enabledExts[i]);
        }
    }

    XrInstanceCreateInfoAndroidKHR androidInfo = { XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR };
    androidInfo.applicationVM = ctx->vm;
    androidInfo.applicationActivity = ctx->activity;

    XrInstanceCreateInfo createInfo = { XR_TYPE_INSTANCE_CREATE_INFO };
    createInfo.next = &androidInfo;
    strncpy(createInfo.applicationInfo.applicationName, "Moonlight", XR_MAX_APPLICATION_NAME_SIZE - 1);
    createInfo.applicationInfo.applicationVersion = 1;
    strncpy(createInfo.applicationInfo.engineName, "Moonlight", XR_MAX_ENGINE_NAME_SIZE - 1);
    createInfo.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    createInfo.enabledExtensionCount = enabledCount;
    createInfo.enabledExtensionNames = enabledExts;

    XrResult created = xrCreateInstance(&createInfo, &ctx->instance);
    if (XR_FAILED(created)) {
        LOGE("xrCreateInstance failed: %d %s, %s", created, xrResultName(created),
             xrResultMeaning(created));
        startStopped(ctx, "instance", "xrCreateInstance", created);
        return 0;
    }
    probeDisplayExtensions(ctx);
    if (ctx->convertTimespecSupported) {
        XrResult tr = xrGetInstanceProcAddr(ctx->instance, "xrConvertTimeToTimespecTimeKHR",
                                            (PFN_xrVoidFunction*)&ctx->pfnConvertTimeToTimespecTime);
        if (XR_FAILED(tr) || ctx->pfnConvertTimeToTimespecTime == NULL) {
            ctx->convertTimespecSupported = 0;
            ctx->pfnConvertTimeToTimespecTime = NULL;
        }
    }

    // Which runtime we ended up on, since a report from a headset we do not
    // have starts with knowing what answered
    XrInstanceProperties instanceProps = { XR_TYPE_INSTANCE_PROPERTIES };
    if (XR_SUCCEEDED(xrGetInstanceProperties(ctx->instance, &instanceProps))) {
        // Kept as the line gives it, for a report made later to carry
        snprintf(ctx->runtimeLabel, sizeof(ctx->runtimeLabel), "%s %u.%u.%u",
                 instanceProps.runtimeName,
                 (unsigned)XR_VERSION_MAJOR(instanceProps.runtimeVersion),
                 (unsigned)XR_VERSION_MINOR(instanceProps.runtimeVersion),
                 (unsigned)XR_VERSION_PATCH(instanceProps.runtimeVersion));
        LOGEV("runtime %s", ctx->runtimeLabel);
    }

    XrSystemGetInfo systemInfo = { XR_TYPE_SYSTEM_GET_INFO };
    // A handheld is what the knob asks for, which a headset's runtime refuses
    systemInfo.formFactor = startFailKnob("system") ? XR_FORM_FACTOR_HANDHELD_DISPLAY
                                                    : XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (!checkXr(xrGetSystem(ctx->instance, &systemInfo, &ctx->systemId), "xrGetSystem")) {
        startStoppedAtLast(ctx, "system");
        return 0;
    }

    uint32_t blendModeCount = 0;
    xrEnumerateEnvironmentBlendModes(ctx->instance, ctx->systemId,
                                     XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                     0, &blendModeCount, NULL);
    XrEnvironmentBlendMode* modes = blendModeCount > 0
            ? calloc(blendModeCount, sizeof(XrEnvironmentBlendMode)) : NULL;
    if (modes != NULL) {
        xrEnumerateEnvironmentBlendModes(ctx->instance, ctx->systemId,
                                         XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                         blendModeCount, &blendModeCount, modes);
        for (uint32_t i = 0; i < blendModeCount; i++) {
            LOGEV("environment blend mode %u available", modes[i]);
            if (modes[i] == XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND) {
                ctx->alphaBlendSupported = 1;
            }
        }
        free(modes);
    }
    LOGEV("passthrough %s", ctx->alphaBlendSupported ? "available" : "not offered by this runtime");
    LOGEV("compositor sharpening %s", ctx->layerSettingsSupported
          ? "available (XR_FB_composition_layer_settings)" : "not offered by this runtime");
    LOGEV("virtual keyboard extension %s", ctx->virtualKeyboardSupported
          ? "available (XR_META_virtual_keyboard)" : "not offered by this runtime");
    LOGEV("layer colour scale %s", ctx->colorScaleSupported
          ? "available (XR_KHR_composition_layer_color_scale_bias), the panels and the splash fade"
          : "not offered by this runtime, the panels and the splash cut");

    // How many layers a frame may carry. The furniture, the panel and the glow
    // all come and go on their own, so the ceiling is worth knowing rather than
    // guessing at. A runtime that will not say gets the spec's minimum.
    ctx->maxLayerCount = XR_MIN_COMPOSITION_LAYERS_SUPPORTED;
    XrSystemProperties layerProps = { XR_TYPE_SYSTEM_PROPERTIES };
    if (!XR_FAILED(xrGetSystemProperties(ctx->instance, ctx->systemId, &layerProps))) {
        if (layerProps.graphicsProperties.maxLayerCount > 0) {
            ctx->maxLayerCount = (int)layerProps.graphicsProperties.maxLayerCount;
        }
        // The Quest 3 says 32, yet its compositor refuses a frame of more than
        // 16 once it has merged what it can, and the whole frame is lost. So
        // the spec's 16, the Pico's own limit, is the ceiling everywhere.
        if (ctx->maxLayerCount > XR_MIN_COMPOSITION_LAYERS_SUPPORTED) {
            LOGI("runtime reports %d composition layers, %d used", ctx->maxLayerCount,
                 XR_MIN_COMPOSITION_LAYERS_SUPPORTED);
            ctx->maxLayerCount = XR_MIN_COMPOSITION_LAYERS_SUPPORTED;
        }
        // What the sphere's chain may grow to
        ctx->maxChainW = (int)layerProps.graphicsProperties.maxSwapchainImageWidth;
        ctx->maxChainH = (int)layerProps.graphicsProperties.maxSwapchainImageHeight;
        // Worth having in a user's log, it is the one place an unknown headset
        // names itself
        LOGEV("system %s (vendor 0x%x)", layerProps.systemName, layerProps.vendorId);
    }

    // What the runtime would like a rendered view to be. Asked once, and the
    // 3d room is the only thing that renders one, so nothing else looks at
    // it. Worth a line either way: it says what a headset's own idea of full
    // resolution is.
    uint32_t configViewCount = 0;
    xrEnumerateViewConfigurationViews(ctx->instance, ctx->systemId,
                                      XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                      0, &configViewCount, NULL);
    XrViewConfigurationView* configViews = configViewCount > 0
            ? calloc(configViewCount, sizeof(XrViewConfigurationView)) : NULL;
    if (configViews != NULL) {
        for (uint32_t i = 0; i < configViewCount; i++) {
            configViews[i].type = XR_TYPE_VIEW_CONFIGURATION_VIEW;
        }
        if (XR_SUCCEEDED(xrEnumerateViewConfigurationViews(
                ctx->instance, ctx->systemId, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                configViewCount, &configViewCount, configViews))) {
            ctx->recommendedEyeWidth = (int)configViews[0].recommendedImageRectWidth;
            ctx->recommendedEyeHeight = (int)configViews[0].recommendedImageRectHeight;
            ctx->maxEyeWidth = (int)configViews[0].maxImageRectWidth;
            ctx->maxEyeHeight = (int)configViews[0].maxImageRectHeight;
            LOGI("recommended render size %dx%d per eye (max %dx%d), %u views",
                 ctx->recommendedEyeWidth, ctx->recommendedEyeHeight,
                 ctx->maxEyeWidth, ctx->maxEyeHeight, configViewCount);
        }
        free(configViews);
    }

    // Offering the extension is not the same as having the hardware, so the
    // system is asked directly before anything is bound to a gaze
    if (ctx->eyeGaze) {
        XrSystemEyeGazeInteractionPropertiesEXT gazeProps = {
            XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT
        };
        XrSystemProperties props = { XR_TYPE_SYSTEM_PROPERTIES };
        props.next = &gazeProps;
        if (XR_FAILED(xrGetSystemProperties(ctx->instance, ctx->systemId, &props))
                || !gazeProps.supportsEyeGazeInteraction) {
            ctx->eyeGaze = 0;
        }
        LOGEV("eye gaze %s", ctx->eyeGaze ? "available" : "offered but not supported by this system");
    }

    if (ctx->handTracking) {
        XrSystemHandTrackingPropertiesEXT handProps = {
            XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT
        };
        XrSystemProperties props = { XR_TYPE_SYSTEM_PROPERTIES };
        props.next = &handProps;
        if (XR_FAILED(xrGetSystemProperties(ctx->instance, ctx->systemId, &props))
                || !handProps.supportsHandTracking) {
            ctx->handTracking = 0;
        }
        LOGEV("hand joints %s", ctx->handTracking ? "available" : "not supported by this system");
    }

    XrResult found = xrGetInstanceProcAddr(ctx->instance, "xrGetOpenGLESGraphicsRequirementsKHR",
                                           (PFN_xrVoidFunction*)&ctx->pfnGetGlesReqs);
    if (ctx->pfnGetGlesReqs == NULL) {
        LOGE("xrGetOpenGLESGraphicsRequirementsKHR not found");
        startStopped(ctx, "graphics", "xrGetOpenGLESGraphicsRequirementsKHR", found);
        startDetail(ctx, "the entry point is missing");
        return 0;
    }

    return 1;
}

static int initXrSession(XrCtx* ctx) {
    forgetLastFailure();
    // Spec requires this call before session creation
    XrGraphicsRequirementsOpenGLESKHR reqs = { XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR };
    if (!checkXr(ctx->pfnGetGlesReqs(ctx->instance, ctx->systemId, &reqs), "get gles requirements")) {
        startStoppedAtLast(ctx, "graphics");
        return 0;
    }

    XrGraphicsBindingOpenGLESAndroidKHR binding = { XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR };
    binding.display = ctx->eglDisplay;
    binding.config = ctx->eglConfig;
    binding.context = ctx->eglContext;

    XrSessionCreateInfo sessionInfo = { XR_TYPE_SESSION_CREATE_INFO };
    sessionInfo.next = &binding;
    // A system that does not exist is what the knob asks for
    sessionInfo.systemId = startFailKnob("session") ? XR_NULL_SYSTEM_ID : ctx->systemId;
    if (!checkXr(xrCreateSession(ctx->instance, &sessionInfo, &ctx->session), "xrCreateSession")) {
        startStoppedAtLast(ctx, "session");
        return 0;
    }

    XrReferenceSpaceCreateInfo spaceInfo = { XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
    spaceInfo.poseInReferenceSpace.orientation.w = 1.0f;
    spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    if (!checkXr(xrCreateReferenceSpace(ctx->session, &spaceInfo, &ctx->localSpace), "create local space")) {
        startStoppedAtLast(ctx, "space");
        return 0;
    }
    spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    if (!checkXr(xrCreateReferenceSpace(ctx->session, &spaceInfo, &ctx->viewSpace), "create view space")) {
        startStoppedAtLast(ctx, "space");
        return 0;
    }
    // Optional stage space for C3 floor height; unsupported runtimes fall back to headY - 1.2 m.
    spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    if (XR_FAILED(xrCreateReferenceSpace(ctx->session, &spaceInfo, &ctx->stageSpace))) {
        ctx->stageSpace = XR_NULL_HANDLE;
    }

    readStartKnobs(ctx);
    startDisplay(ctx);
    startPerfLevels(ctx);
    return 1;
}

static int initSwapchain(XrCtx* ctx) {
    forgetLastFailure();
    uint32_t formatCount = 0;
    XrResult listed = xrEnumerateSwapchainFormats(ctx->session, 0, &formatCount, NULL);
    int64_t* formats = calloc(formatCount, sizeof(int64_t));
    if (formatCount == 0 || formats == NULL) {
        LOGE("no swapchain formats to choose from");
        startStopped(ctx, "swapchain", "xrEnumerateSwapchainFormats", listed);
        startDetail(ctx, "no formats offered");
        free(formats);
        return 0;
    }
    xrEnumerateSwapchainFormats(ctx->session, formatCount, &formatCount, formats);

    ctx->swapchainFormat = 0;
    for (uint32_t i = 0; i < formatCount; i++) {
        if (formats[i] == GL_SRGB8_ALPHA8) {
            ctx->swapchainFormat = GL_SRGB8_ALPHA8;
            break;
        }
    }
    if (ctx->swapchainFormat == 0) {
        ctx->swapchainFormat = formats[0];
        LOGW("no SRGB8_ALPHA8 swapchain format, using %lld", (long long)ctx->swapchainFormat);
    }
    free(formats);

    // Stereo renders left and right eye views side by side in one swapchain.
    // Local 2D playback starts single-wide to halve video VRAM and upgrades
    // lazily via ensureVideoSwapchainStereo() if 3D or SBS/OU is enabled later.
    ctx->swapchainStereo = paletteNeedStereoSwapchain(
            sessionHasPalette(ctx), ctx->stereoMode, ctx->stereoLive, ctx->stereoSourceFormat, 0);
    ctx->swapchainUpgradeFailed = 0;
    ctx->swapchainHasFrame = 0;
    ctx->chainEyeW = ctx->videoWidth;
    ctx->chainEyeH = ctx->videoHeight;
    ctx->chainFailW = 0;
    ctx->chainFailH = 0;
    ctx->chainFailStereo = 0;
    int chainWidth = ctx->swapchainStereo ? ctx->videoWidth * 2 : ctx->videoWidth;
    if (!createArtSwapchain(ctx, chainWidth, ctx->videoHeight, "xrCreateSwapchain",
                            &ctx->swapchain, &ctx->swapchainImages, &ctx->swapchainImageCount)) {
        startStoppedAtLast(ctx, "swapchain");
        startDetail(ctx, "%dx%d, format 0x%llx", chainWidth, ctx->videoHeight,
                    (unsigned long long)ctx->swapchainFormat);
        return 0;
    }

    LOGEV("swapchain %dx%d format %lld, %u images (stereo mode %d, stereoChain %d)",
          chainWidth, ctx->videoHeight, (long long)ctx->swapchainFormat,
          ctx->swapchainImageCount, ctx->stereoMode, ctx->swapchainStereo);

    // Stats overlay swapchain is created lazily on first upload (nativeUploadOverlay).
    // Transport bar swapchain is only used in local file playback.
    if (xrSwapchainWantTransport(ctx->sessionKind)) {
        createArtSwapchain(ctx, TRANSPORT_WIDTH, TRANSPORT_HEIGHT, "create transport swapchain",
                           &ctx->transportSwapchain, &ctx->transportImages,
                           &ctx->transportImageCount);
    }
    // Launch splash swapchain; released immediately once SPLASH_GONE in stepSplash.
    createArtSwapchain(ctx, SPLASH_TEX_W, SPLASH_TEX_H, "create splash swapchain",
                       &ctx->splashSwapchain, &ctx->splashImages, &ctx->splashImageCount);
    // Toast swapchain
    createArtSwapchain(ctx, TOAST_TEX_W, TOAST_TEX_H, "create toast swapchain",
                       &ctx->toastSwapchain, &ctx->toastImages, &ctx->toastImageCount);

    return 1;
}

// The frame loop ends for a reason of the runtime's, which Java hands on to
// the activity so the stream ends with it. The first reason is the one kept.
static void runtimeEnded(XrCtx* ctx, const char* what, XrResult res) {
    ctx->exitRequested = 1;
    if (ctx->exitReason[0] != '\0') {
        return;
    }
    if (res != XR_SUCCESS) {
        snprintf(ctx->exitReason, sizeof(ctx->exitReason), "%s, %s", what, xrResultName(res));
    }
    else {
        snprintf(ctx->exitReason, sizeof(ctx->exitReason), "%s", what);
    }
    LOGEV("frame loop ending: %s", ctx->exitReason);
}

static void handleSessionStateChange(XrCtx* ctx, XrSessionState newState) {
    LOGI("session state %d -> %d", ctx->sessionState, newState);
    ctx->sessionState = newState;

    switch (newState) {
        case XR_SESSION_STATE_READY: {
            XrSessionBeginInfo beginInfo = { XR_TYPE_SESSION_BEGIN_INFO };
            beginInfo.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            if (checkXr(xrBeginSession(ctx->session, &beginInfo), "xrBeginSession")) {
                ctx->sessionRunning = 1;
                ctx->sessionBegins++;
                LOGEV("session begun (%d begun, %d ended)", ctx->sessionBegins, ctx->sessionEnds);
                displaySessionBegun(ctx);
            }
            break;
        }
        case XR_SESSION_STATE_FOCUSED:
            if (!ctx->everFocused) {
                LOGEV("session focused for the first time");
                if (sessionHasPalette(ctx)) {
                    paletteOnPlaybackStartOrRecenter(&ctx->palette, nowNs());
                }
            }
            ctx->everFocused = 1;
            displayFocused(ctx);
            break;
        case XR_SESSION_STATE_VISIBLE:
        case XR_SESSION_STATE_SYNCHRONIZED:
            if (sessionHasPalette(ctx)) {
                paletteOnSystemOverlay(&ctx->palette, nowNs());
            }
            break;
        case XR_SESSION_STATE_STOPPING:
            if (sessionHasPalette(ctx)) {
                paletteOnSystemOverlay(&ctx->palette, nowNs());
            }
            checkXr(xrEndSession(ctx->session), "xrEndSession");
            ctx->sessionRunning = 0;
            ctx->sessionEnds++;
            LOGEV("session ended for the runtime (%d begun, %d ended)", ctx->sessionBegins,
                  ctx->sessionEnds);
            break;
        case XR_SESSION_STATE_EXITING:
        case XR_SESSION_STATE_LOSS_PENDING:
            ctx->sessionRunning = 0;
            runtimeEnded(ctx, newState == XR_SESSION_STATE_EXITING ? "session exiting"
                                                                   : "session loss pending",
                         XR_SUCCESS);
            break;
        default:
            break;
    }
}

static void pollEvents(XrCtx* ctx) {
    XrEventDataBuffer event;
    for (;;) {
        event.type = XR_TYPE_EVENT_DATA_BUFFER;
        event.next = NULL;
        XrResult res = xrPollEvent(ctx->instance, &event);
        if (res != XR_SUCCESS) {
            break;
        }
        switch (event.type) {
            case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
                XrEventDataSessionStateChanged* sc = (XrEventDataSessionStateChanged*)&event;
                handleSessionStateChange(ctx, sc->state);
                break;
            }
            case XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING: {
                XrEventDataReferenceSpaceChangePending* change =
                        (XrEventDataReferenceSpaceChangePending*)&event;
                if (change->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL) {
                    recentreScreen(ctx);
                    if (sessionHasPalette(ctx)) {
                        paletteOnPlaybackStartOrRecenter(&ctx->palette, nowNs());
                    }
                    // The head jumps in the space when the change lands, which
                    // head aim must not read as a turn. The change time can
                    // come back as 0 or ahead of when it really lands, so a
                    // tenth of a second past the last frame is waited out too.
                    XrTime hold = ctx->predictedDisplayTime + HEAD_AIM_RECENTRE_HOLD_NS;
                    ctx->headAimRecentring = 1;
                    ctx->headAimRecentreAt = change->changeTime > hold ? change->changeTime : hold;
                    // And a picture round the viewer is centred again where
                    // the head faces once it has landed
                    immersiveRecentre(ctx, change->changeTime, hold, change->poseValid,
                                      change->poseInPreviousSpace);
                    // Keep the physical desk passthrough window anchored to the real desk
                    // across LOCAL reference-space recentres (STAGE-canonical headsets
                    // re-project automatically every frame; no-STAGE runtimes apply this
                    // clock after the same 100 ms hold head aim uses).
                    ptWinRecentreSchedule(&ctx->ptWinRecentre, change->changeTime, hold,
                                          change->poseValid ? 1 : 0,
                                          change->poseInPreviousSpace,
                                          ctx->ptWinStageValid,
                                          ctx->ptWinLastStageInLocal);
                }
                break;
            }
            case XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED:
                // Picking a controller up or putting it down swaps the profile
                // on that hand, and the pointer wakes differently for each
                refreshInputSource(ctx);
                break;
            case XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB: {
                XrEventDataDisplayRefreshRateChangedFB* rate =
                        (XrEventDataDisplayRefreshRateChangedFB*)&event;
                displayRateChanged(ctx, rate->fromDisplayRefreshRate, rate->toDisplayRefreshRate);
                break;
            }
            case XR_TYPE_EVENT_DATA_PERF_SETTINGS_EXT:
                perfNotice(ctx, (XrEventDataPerfSettingsEXT*)&event);
                break;
            case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
                runtimeEnded(ctx, "instance loss pending", XR_SUCCESS);
                break;
            default:
                break;
        }
    }
}

static void destroyCtxInternal(JNIEnv* env, XrCtx* ctx, int depthStillRunning) {
    destroyXrInput(ctx);

    if (!depthStillRunning) {
        // The depth threads have been joined by now, but a slot published after
        // the frame loop last sampled it still carries a fence nothing waited on,
        // and so does a capture the stage thread never got to. A worker still
        // running keeps these, and the last one out deletes them.
        depthDeleteSharedGl(ctx);
    }
    // The bar detector is the frame loop's alone, so it goes either way
    if (ctx->depthBarFence != NULL) {
        glDeleteSync(ctx->depthBarFence);
        ctx->depthBarFence = NULL;
    }
    if (ctx->depthBarFbo != 0) {
        glDeleteFramebuffers(1, &ctx->depthBarFbo);
        ctx->depthBarFbo = 0;
    }
    if (ctx->depthBarTexture != 0) {
        glDeleteTextures(1, &ctx->depthBarTexture);
        ctx->depthBarTexture = 0;
    }
    if (ctx->depthBarPbo != 0) {
        glDeleteBuffers(1, &ctx->depthBarPbo);
        ctx->depthBarPbo = 0;
    }

    // Clean up render-thread-owned aligned-ring GL resources
    for (int i = 0; i < DEPTH_ALIGN_RING_SLOTS; i++) {
        if (ctx->alignCopyFbo[i] != 0) glDeleteFramebuffers(1, &ctx->alignCopyFbo[i]);
        if (ctx->alignColorTex[i] != 0) glDeleteTextures(1, &ctx->alignColorTex[i]);
    }
    if (ctx->alignBlendFbo != 0) glDeleteFramebuffers(1, &ctx->alignBlendFbo);
    if (ctx->alignBlendDepthTex != 0) glDeleteTextures(1, &ctx->alignBlendDepthTex);
    if (ctx->copyOesProgram != 0) glDeleteProgram(ctx->copyOesProgram);
    if (ctx->extraScreenProgram != 0) {
        glDeleteProgram(ctx->extraScreenProgram);
        ctx->extraScreenProgram = 0;
    }
    if (ctx->depthBlendProgram != 0) glDeleteProgram(ctx->depthBlendProgram);
    if (ctx->program2d != 0) glDeleteProgram(ctx->program2d);
    if (ctx->upsampleProgram2d != 0) glDeleteProgram(ctx->upsampleProgram2d);
    if (ctx->ambiProgram2d != 0) glDeleteProgram(ctx->ambiProgram2d);
    glDeleteBuffers(1, &ctx->ambiDetectPbo);

    if (!depthStillRunning) {
        depthFreeHeap(ctx);
    }

    // Destroying the context below would take these anyway. Said explicitly so
    // the glow's resources go together with the swapchain it draws into.
    glDeleteFramebuffers(1, &ctx->ambiFbo);
    glDeleteFramebuffers(1, &ctx->ambiDetectFbo);
    glDeleteFramebuffers(1, &ctx->glowFbo);
    glDeleteFramebuffers(1, &ctx->glowEdgeFbo);
    glDeleteTextures(1, &ctx->ambiTexture);
    glDeleteTextures(1, &ctx->ambiDetectTexture);
    glDeleteTextures(1, &ctx->glowEdgeTexture);
    if (ctx->ambiProgram != 0) {
        glDeleteProgram(ctx->ambiProgram);
    }
    if (ctx->glowProgram != 0) {
        glDeleteProgram(ctx->glowProgram);
    }
    if (ctx->glowEdgeProgram != 0) {
        glDeleteProgram(ctx->glowEdgeProgram);
    }

    // Same for the room, whose resources only exist at all if a frame ever ran
    // with it on
    glDeleteFramebuffers(1, &ctx->roomFbo);
    glDeleteRenderbuffers(1, &ctx->roomDepthBuffer);
    glDeleteBuffers(1, &ctx->roomVertexBuffer);
    glDeleteBuffers(1, &ctx->roomIndexBuffer);
    glDeleteTextures(ROOM_MESH_ATLASES_MAX, ctx->roomTextures);
    // And any atlas still on its way up when the session ended
    glDeleteTextures(ROOM_MESH_ATLASES_MAX, ctx->roomPendingTextures);
    glDeleteTextures(1, &ctx->roomWhiteTexture);
    if (ctx->roomProgram != 0) {
        glDeleteProgram(ctx->roomProgram);
    }
    destroyPassthroughWindowGl(ctx);
    // And the controller models', which exist once one has shown
    glDeleteBuffers(1, &ctx->modelVertexBuffer);
    glDeleteBuffers(1, &ctx->modelIndexBuffer);
    glDeleteFramebuffers(1, &ctx->modelFbo);
    glDeleteRenderbuffers(1, &ctx->modelDepthBuffer);
    if (ctx->modelProgram != 0) {
        glDeleteProgram(ctx->modelProgram);
    }
    // And the hands drawn in their place, which exist once one has shown
    glDeleteBuffers(1, &ctx->handVertexBuffer);
    glDeleteBuffers(1, &ctx->handIndexBuffer);
    if (ctx->handProgram != 0) {
        glDeleteProgram(ctx->handProgram);
    }
    // And the ray's, drawn with them
    if (ctx->pointerProgram != 0) {
        glDeleteProgram(ctx->pointerProgram);
    }
    free(ctx->roomModelVerts);
    free(ctx->roomModelIndices);
    freeComingRoom(ctx);

    immersiveDestroy(ctx);
    destroyAllExtraScreens(ctx);
    destroyArtSwapchain(ctx, &ctx->swapchain, &ctx->swapchainImages);
    destroyArtSwapchain(ctx, &ctx->overlaySwapchain, &ctx->overlayImages);
    destroyArtSwapchain(ctx, &ctx->transportSwapchain, &ctx->transportImages);
    destroyArtSwapchain(ctx, &ctx->paletteSwapchain, &ctx->paletteImages);
    destroyArtSwapchain(ctx, &ctx->dockSwapchain, &ctx->dockImages);
    destroyArtSwapchain(ctx, &ctx->dimmerSwapchain, &ctx->dimmerImages);
    destroyArtSwapchain(ctx, &ctx->groundSwapchain, &ctx->groundImages);
    destroyArtSwapchain(ctx, &ctx->subtitleSwapchain, &ctx->subtitleImages);
    destroyArtSwapchain(ctx, &ctx->stickBadgeSwapchain, &ctx->stickBadgeImages);
    danmakuDestroy(ctx);
    destroyArtSwapchain(ctx, &ctx->pointerSwapchain, &ctx->pointerImages);
    destroyArtSwapchain(ctx, &ctx->barSwapchain, &ctx->barImages);
    destroyArtSwapchain(ctx, &ctx->cornerSwapchain, &ctx->cornerImages);
    destroyArtSwapchain(ctx, &ctx->pickerSwapchain, &ctx->pickerImages);
    destroyArtSwapchain(ctx, &ctx->cogPanelSwapchain, &ctx->cogPanelImages);
    destroyArtSwapchain(ctx, &ctx->cogThumbSwapchain, &ctx->cogThumbImages);
    destroyArtSwapchain(ctx, &ctx->cogReadoutSwapchain, &ctx->cogReadoutImages);
    destroyArtSwapchain(ctx, &ctx->cogMarksSwapchain, &ctx->cogMarksImages);
    destroyArtSwapchain(ctx, &ctx->cogClockSwapchain, &ctx->cogClockImages);
    destroyArtSwapchain(ctx, &ctx->kbPanelSwapchain, &ctx->kbPanelImages);
    destroyArtSwapchain(ctx, &ctx->exitPromptSwapchain, &ctx->exitPromptImages);
    destroyArtSwapchain(ctx, &ctx->reportSwapchain, &ctx->reportImages);
    destroyArtSwapchain(ctx, &ctx->buttonSwapchain, &ctx->buttonImages);
    destroyArtSwapchain(ctx, &ctx->hintSwapchain, &ctx->hintImages);
    destroyArtSwapchain(ctx, &ctx->outlineSwapchain, &ctx->outlineImages);
    destroyArtSwapchain(ctx, &ctx->glowSwapchain, &ctx->glowImages);
    destroyArtSwapchain(ctx, &ctx->roomSwapchain, &ctx->roomImages);
    destroyArtSwapchain(ctx, &ctx->ptBackdropSwapchain, &ctx->ptBackdropImages);
    destroyArtSwapchain(ctx, &ctx->modelSwapchain, &ctx->modelImages);
    destroyArtSwapchain(ctx, &ctx->splashSwapchain, &ctx->splashImages);
    destroyArtSwapchain(ctx, &ctx->toastSwapchain, &ctx->toastImages);
    freeArtSheets(ctx);
    if (ctx->stageSpace != XR_NULL_HANDLE) {
        xrDestroySpace(ctx->stageSpace);
    }
    if (ctx->localSpace != XR_NULL_HANDLE) {
        xrDestroySpace(ctx->localSpace);
    }
    if (ctx->viewSpace != XR_NULL_HANDLE) {
        xrDestroySpace(ctx->viewSpace);
    }
    if (ctx->session != XR_NULL_HANDLE) {
        xrDestroySession(ctx->session);
    }
    if (ctx->instance != XR_NULL_HANDLE) {
        xrDestroyInstance(ctx->instance);
    }

    if (ctx->timerSupported) {
        pfnDeleteQueries(2, ctx->timerQueries);
        pfnDeleteQueries(2, ctx->roomTimerQueries);
        if (ctx->modelPassReady) {
            pfnDeleteQueries(2, ctx->modelTimerQueries);
        }
        for (int s = 0; s < GPU_STAGE_RING_COUNT; s++) {
            pfnDeleteQueries(GPU_TIMER_RING_SLOTS, ctx->gpuStageRings[s].queries);
        }
    }

    if (ctx->eglDisplay != EGL_NO_DISPLAY) {
        eglMakeCurrent(ctx->eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        // Each depth worker destroys its own context as it ends, so these are
        // only left for a worker that never started: local media pre-warms
        // both at startup and a session watched in 2D never starts either.
        // Left alone, either would keep the whole share group alive.
        if (!depthStillRunning) {
            if (ctx->depthStagePbuffer != EGL_NO_SURFACE) {
                eglDestroySurface(ctx->eglDisplay, ctx->depthStagePbuffer);
                ctx->depthStagePbuffer = EGL_NO_SURFACE;
            }
            if (ctx->depthStageContext != EGL_NO_CONTEXT) {
                eglDestroyContext(ctx->eglDisplay, ctx->depthStageContext);
                ctx->depthStageContext = EGL_NO_CONTEXT;
            }
            if (ctx->depthPbuffer != EGL_NO_SURFACE) {
                eglDestroySurface(ctx->eglDisplay, ctx->depthPbuffer);
                ctx->depthPbuffer = EGL_NO_SURFACE;
            }
            if (ctx->depthContext != EGL_NO_CONTEXT) {
                eglDestroyContext(ctx->eglDisplay, ctx->depthContext);
                ctx->depthContext = EGL_NO_CONTEXT;
            }
        }
        if (ctx->eglPbuffer != EGL_NO_SURFACE) {
            eglDestroySurface(ctx->eglDisplay, ctx->eglPbuffer);
        }
        if (ctx->eglContext != EGL_NO_CONTEXT) {
            eglDestroyContext(ctx->eglDisplay, ctx->eglContext);
        }
        eglReleaseThread();
    }

    if (ctx->activity != NULL) {
        (*env)->DeleteGlobalRef(env, ctx->activity);
        ctx->activity = NULL;
    }
    free(ctx->start);
    ctx->start = NULL;

    if (depthStillRunning) {
        LOGW("OpenXR session/instance destroyed; XrCtx and the depth staging are handed to the depth worker still running, which frees them as it ends");
        return;
    }

    xrCtxFree(ctx);
}

void xrCtxFree(XrCtx* ctx) {
    if (ctx->localCmdLockReady) {
        pthread_mutex_destroy(&ctx->localCmdLock);
        ctx->localCmdLockReady = 0;
    }
    free(ctx);
}

static void destroyCtx(JNIEnv* env, XrCtx* ctx) {
    destroyCtxInternal(env, ctx, 0);
}

int reshapeVideoSwapchain(XrCtx* ctx, int eyeW, int eyeH, int stereo, const char* why) {
    if (ctx == NULL || ctx->session == XR_NULL_HANDLE || eyeW <= 0 || eyeH <= 0) {
        return 0;
    }
    stereo = stereo ? 1 : 0;
    if (ctx->swapchain != XR_NULL_HANDLE && ctx->chainEyeW == eyeW && ctx->chainEyeH == eyeH
            && ctx->swapchainStereo == stereo) {
        return 1;
    }
    // Asked for every frame while it is wanted: one failure is enough
    if (ctx->chainFailW == eyeW && ctx->chainFailH == eyeH && ctx->chainFailStereo == stereo) {
        return 0;
    }
    int chainWidth = stereo ? eyeW * 2 : eyeW;
    XrSwapchain newChain = XR_NULL_HANDLE;
    XrSwapchainImageOpenGLESKHR* newImages = NULL;
    uint32_t newCount = 0;
    if (!createArtSwapchain(ctx, chainWidth, eyeH, why, &newChain, &newImages, &newCount)) {
        ctx->chainFailW = eyeW;
        ctx->chainFailH = eyeH;
        ctx->chainFailStereo = stereo;
        LOGW("depth3d: %s: could not make the video swapchain %dx%d, keeping %dx%d%s",
             why, chainWidth, eyeH, ctx->chainEyeW, ctx->chainEyeH,
             ctx->swapchainStereo ? " double wide" : "");
        return 0;
    }
    int wasW = ctx->chainEyeW;
    int wasH = ctx->chainEyeH;
    int wasStereo = ctx->swapchainStereo;
    destroyArtSwapchain(ctx, &ctx->swapchain, &ctx->swapchainImages);
    ctx->swapchain = newChain;
    ctx->swapchainImages = newImages;
    ctx->swapchainImageCount = newCount;
    ctx->swapchainStereo = stereo;
    ctx->chainEyeW = eyeW;
    ctx->chainEyeH = eyeH;
    ctx->chainFailW = 0;
    ctx->chainFailH = 0;
    ctx->chainFailStereo = 0;
    // Newly created swapchain has no released frame yet; the layers wait
    // until renderVideoFrame releases one, and the latched frame is drawn
    // into it again since the decoder sends nothing while paused
    ctx->swapchainHasFrame = 0;
    ctx->warpRedraw = 1;
    LOGEV("depth3d: %s: video swapchain %dx%d%s -> %dx%d%s (%u images)", why, wasW, wasH,
          wasStereo ? " double wide" : "", eyeW, eyeH, stereo ? " double wide" : "", newCount);
    return 1;
}

// Frees every currently inactive/recreatable swapchain so a stereo video
// swapchain upgrade that hit the runtime's swapchain cap (32 on PICO 4) can
// succeed on retry without breaking active playback. Render thread only.
int reclaimSwapchainsForVideoUpgrade(XrCtx* ctx) {
    if (ctx == NULL) {
        return 0;
    }
    int before = ctx->swapchainsAlive;
    if (ctx->splash.phase == SPLASH_GONE && ctx->splashSwapchain != XR_NULL_HANDLE) {
        destroyArtSwapchain(ctx, &ctx->splashSwapchain, &ctx->splashImages);
        ctx->splashImageCount = 0;
        ctx->splashArtReady = 0;
    }
    // Skip reclaiming the hand lock hint if it has not been shown yet (its art is only uploaded
    // once at startup). Once shown, it is one-shot per session and safe to release.
    if (ctx->hintShown && !ctx->hintOpen && ctx->hintSwapchain != XR_NULL_HANDLE) {
        destroyArtSwapchain(ctx, &ctx->hintSwapchain, &ctx->hintImages);
        ctx->hintImageCount = 0;
        ctx->hintReady = 0;
        ctx->panelFades[FADE_HINT].level = 0.0f;
        ctx->panelFades[FADE_HINT].running = 0;
    }
    if (!ctx->overlayVisible && ctx->overlaySwapchain != XR_NULL_HANDLE) {
        destroyArtSwapchain(ctx, &ctx->overlaySwapchain, &ctx->overlayImages);
        ctx->overlayImageCount = 0;
        ctx->overlayHasContent = 0;
        ctx->reclaimedSwapchainMask |= RECLAIM_SWAPCHAIN_OVERLAY;
    }
    if (!ctx->reportOpen && ctx->reportSwapchain != XR_NULL_HANDLE) {
        destroyArtSwapchain(ctx, &ctx->reportSwapchain, &ctx->reportImages);
        ctx->reportImageCount = 0;
        ctx->reportReady = 0;
        ctx->panelFades[FADE_REPORT].level = 0.0f;
        ctx->panelFades[FADE_REPORT].running = 0;
    }
    if (roomEffective(ctx) == 0 && ctx->roomSwapchain != XR_NULL_HANDLE) {
        releaseRoomSwapchain(ctx);
    }
    if (!ptWinUsesBackdropSwapchain(ctx) && ctx->ptBackdropSwapchain != XR_NULL_HANDLE) {
        releasePtBackdropSwapchain(ctx);
    }
    if (!ctx->stickBadgeVisible && !ctx->screenAdjustActive
            && ctx->stickBadgeSwapchain != XR_NULL_HANDLE) {
        destroyArtSwapchain(ctx, &ctx->stickBadgeSwapchain, &ctx->stickBadgeImages);
        ctx->stickBadgeImageCount = 0;
        ctx->stickBadgeArtReady = 0;
        ctx->reclaimedSwapchainMask |= RECLAIM_SWAPCHAIN_STICK_BADGE;
    }
    if ((!ctx->subtitleTrackActive || !ctx->subtitleVisible)
            && ctx->subtitleSwapchain != XR_NULL_HANDLE) {
        destroyArtSwapchain(ctx, &ctx->subtitleSwapchain, &ctx->subtitleImages);
        ctx->subtitleImageCount = 0;
        ctx->subtitleArtReady = 0;
        ctx->reclaimedSwapchainMask |= RECLAIM_SWAPCHAIN_SUBTITLE;
    }
    if (!ctx->modelsShowing && ctx->modelSwapchain != XR_NULL_HANDLE) {
        releaseModelSwapchain(ctx);
    }
    danmakuReclaimIdleSwapchains(ctx);
    int freed = before - ctx->swapchainsAlive;
    LOGW("depth3d: reclaimed %d idle swapchains before stereo upgrade retry (%d alive)",
         freed, ctx->swapchainsAlive);
    return freed;
}

// Render-thread only: consumes and clears RECLAIM_SWAPCHAIN_* bits so Java
// invalidates its "last uploaded" caches for any reclaimed lazy swapchains.
JNIEXPORT jint JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeTakeReclaimedSwapchains(JNIEnv* env,
                                                                          jobject thiz,
                                                                          jlong handle) {
    (void)env;
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return 0;
    }
    uint32_t mask = ctx->reclaimedSwapchainMask;
    ctx->reclaimedSwapchainMask = 0;
    return (jint)mask;
}

JNIEXPORT jboolean JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeGetAlphaBlendSupported(JNIEnv* env,
                                                                         jobject thiz,
                                                                         jlong handle) {
    (void)env;
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    return (ctx != NULL && ctx->alphaBlendSupported) ? JNI_TRUE : JNI_FALSE;
}

void destroyExtraScreen(XrCtx* ctx, int slot) {
    if (ctx == NULL || slot < 0 || slot >= XR_MAX_EXTRA_SCREENS) {
        return;
    }
    if (ctx->extraScreens[slot].swapchain != XR_NULL_HANDLE) {
        destroyArtSwapchain(ctx, &ctx->extraScreens[slot].swapchain,
                            &ctx->extraScreens[slot].images);
        ctx->extraScreens[slot].imageCount = 0;
    }
    if (ctx->extraScreens[slot].oesTexture != 0) {
        glDeleteTextures(1, &ctx->extraScreens[slot].oesTexture);
        ctx->extraScreens[slot].oesTexture = 0;
    }
    int destroyedIdx = ctx->extraScreens[slot].screenIndex;
    if (ctx->hoverScreenIndex == destroyedIdx && ctx->hoverScreenIndex > 0) {
        ctx->hoverScreenIndex = -1;
    }
    if (destroyedIdx > 0) {
        if (ctx->activeScreenId == destroyedIdx) {
            ctx->grabMode = GRAB_NONE;
            ctx->screenLevel.active = 0;
            ctx->activeScreenId = 0;
        }
        if (ctx->hoverHandleScreen == destroyedIdx) {
            ctx->hoverHandleScreen = 0;
        }
        if (ctx->barScreenShown == destroyedIdx) {
            ctx->barScreenShown = -1;
        }
    }
    ctx->extraScreens[slot].active = 0;
    ctx->extraScreens[slot].screenIndex = 0;
    ctx->extraScreens[slot].width = 0;
    ctx->extraScreens[slot].height = 0;
    ctx->extraScreens[slot].hasFrame = 0;
}

void destroyAllExtraScreens(XrCtx* ctx) {
    if (ctx == NULL) {
        return;
    }
    for (int i = 0; i < XR_MAX_EXTRA_SCREENS; i++) {
        destroyExtraScreen(ctx, i);
    }
}

JNIEXPORT jint JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeGetMaxExtraScreens(JNIEnv* env,
                                                                     jobject thiz,
                                                                     jlong handle) {
    (void)env;
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return 0;
    }
    return (jint)xrSwapchainMaxExtraScreens(ctx->sessionKind);
}

JNIEXPORT jint JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeCreateExtraScreen(JNIEnv* env,
                                                                    jobject thiz,
                                                                    jlong handle,
                                                                    jint slot,
                                                                    jint screenIndex,
                                                                    jint width,
                                                                    jint height) {
    (void)env;
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || ctx->session == XR_NULL_HANDLE
            || ctx->sessionKind != SESSION_KIND_DREAMA_HOST
            || slot < 0 || slot >= XR_MAX_EXTRA_SCREENS
            || screenIndex <= 0 || width <= 0 || height <= 0) {
        return 0;
    }
    width = (jint)xrMultiScreenClampDim((int)width);
    height = (jint)xrMultiScreenClampDim((int)height);
    if (width <= 0 || height <= 0) {
        return 0;
    }
    destroyExtraScreen(ctx, slot);

    int maxExtra = xrSwapchainMaxExtraScreens(ctx->sessionKind);
    int activeCount = 0;
    for (int i = 0; i < XR_MAX_EXTRA_SCREENS; i++) {
        if (ctx->extraScreens[i].active) {
            activeCount++;
        }
    }
    // Preserve headroom for 3D stereo upgrade (+1) and runtime swapchain cap (32).
    if (activeCount >= maxExtra || ctx->swapchainsAlive >= XR_SWAPCHAIN_PICO_CAP - 1) {
        LOGW("depth3d: extra screen %d refused by swapchain budget (active=%d/%d, alive=%d/%d)",
             (int)screenIndex, activeCount, maxExtra, ctx->swapchainsAlive, XR_SWAPCHAIN_PICO_CAP);
        return 0;
    }

    XrSwapchain chain = XR_NULL_HANDLE;
    XrSwapchainImageOpenGLESKHR* images = NULL;
    uint32_t imageCount = 0;
    if (!createArtSwapchain(ctx, width, height, "create extra screen swapchain",
                            &chain, &images, &imageCount)) {
        return 0;
    }

    GLuint tex = 0;
    glGenTextures(1, &tex);
    if (tex == 0) {
        destroyArtSwapchain(ctx, &chain, &images);
        return 0;
    }
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, 0);

    ctx->extraScreens[slot].active = 1;
    ctx->extraScreens[slot].screenIndex = screenIndex;
    ctx->extraScreens[slot].width = width;
    ctx->extraScreens[slot].height = height;
    ctx->extraScreens[slot].oesTexture = tex;
    ctx->extraScreens[slot].swapchain = chain;
    ctx->extraScreens[slot].images = images;
    ctx->extraScreens[slot].imageCount = imageCount;
    ctx->extraScreens[slot].hasFrame = 0;
    ctx->arrangeDirty = 1;
    LOGI("depth3d: created extra screen slot=%d index=%d %dx%d (swapchains alive=%d)",
         (int)slot, (int)screenIndex, (int)width, (int)height, ctx->swapchainsAlive);
    return (jint)tex;
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetExtraScreenSize(JNIEnv* env,
                                                                     jobject thiz,
                                                                     jlong handle,
                                                                     jint slot,
                                                                     jint width,
                                                                     jint height) {
    (void)env;
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || slot < 0 || slot >= XR_MAX_EXTRA_SCREENS
            || !ctx->extraScreens[slot].active || width <= 0 || height <= 0) {
        return;
    }
    width = (jint)xrMultiScreenClampDim((int)width);
    height = (jint)xrMultiScreenClampDim((int)height);
    if (width <= 0 || height <= 0) {
        return;
    }
    if (ctx->extraScreens[slot].width == width && ctx->extraScreens[slot].height == height) {
        return;
    }
    XrSwapchain newChain = XR_NULL_HANDLE;
    XrSwapchainImageOpenGLESKHR* newImages = NULL;
    uint32_t newCount = 0;
    int reshaped = 0;
    if (ctx->swapchainsAlive < XR_SWAPCHAIN_PICO_CAP) {
        if (createArtSwapchain(ctx, width, height, "reshape extra screen swapchain",
                               &newChain, &newImages, &newCount)) {
            destroyArtSwapchain(ctx, &ctx->extraScreens[slot].swapchain,
                                &ctx->extraScreens[slot].images);
            reshaped = 1;
        }
    }
    else {
        // At swapchain cap: release old swapchain first so reshape fits within cap.
        destroyArtSwapchain(ctx, &ctx->extraScreens[slot].swapchain,
                            &ctx->extraScreens[slot].images);
        ctx->extraScreens[slot].imageCount = 0;
        ctx->extraScreens[slot].hasFrame = 0;
        if (createArtSwapchain(ctx, width, height, "reshape extra screen swapchain",
                               &newChain, &newImages, &newCount)) {
            reshaped = 1;
        }
    }
    if (reshaped) {
        ctx->extraScreens[slot].swapchain = newChain;
        ctx->extraScreens[slot].images = newImages;
        ctx->extraScreens[slot].imageCount = newCount;
        ctx->extraScreens[slot].width = width;
        ctx->extraScreens[slot].height = height;
        ctx->extraScreens[slot].hasFrame = 0;
    }
    else if (ctx->extraScreens[slot].swapchain == XR_NULL_HANDLE) {
        // Released old swapchain and failed to recreate: deactivate slot cleanly.
        destroyExtraScreen(ctx, slot);
    }
    // Otherwise old swapchain is still intact; keep its existing width/height so
    // imageRect.extent never exceeds swapchain dimensions.
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeDestroyExtraScreen(JNIEnv* env,
                                                                     jobject thiz,
                                                                     jlong handle,
                                                                     jint slot) {
    (void)env;
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    destroyExtraScreen(ctx, slot);
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeBlitExtraScreen(JNIEnv* env,
                                                                  jobject thiz,
                                                                  jlong handle,
                                                                  jint slot,
                                                                  jfloatArray texMatrixArr) {
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || texMatrixArr == NULL) {
        return;
    }
    float mat[16];
    (*env)->GetFloatArrayRegion(env, texMatrixArr, 0, 16, mat);
    blitExtraScreenFrame(ctx, slot, mat);
}

// Render-thread only: restores or updates a single placed extra screen override in the
// same reference frame as primary (POSE_VALUES = 10 floats + optional faceRef[3]).
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetExtraScreenPlacement(
        JNIEnv* env, jobject thiz, jlong handle, jint screenIndex,
        jfloatArray poseArr, jboolean hasExplicitPitch,
        jfloatArray faceRefArr, jfloat nominalWidthM) {
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || poseArr == NULL || screenIndex <= 0 || screenIndex > 255) {
        return;
    }
    if ((*env)->GetArrayLength(env, poseArr) < POSE_VALUES) {
        return;
    }
    float p[POSE_VALUES];
    (*env)->GetFloatArrayRegion(env, poseArr, 0, POSE_VALUES, p);
    for (int i = 0; i < POSE_VALUES; i++) {
        if (!isfinite(p[i])) {
            return;
        }
    }
    if (p[7] < SCREEN_MIN_WIDTH || p[7] > SCREEN_LOCAL_MAX_WIDTH) {
        return;
    }
    XrMultiScreenOverride ov;
    memset(&ov, 0, sizeof(ov));
    ov.screenIndex = screenIndex;
    ov.placed = 1;
    ov.pose.position.x = p[0];
    ov.pose.position.y = p[1];
    ov.pose.position.z = p[2];
    ov.pose.orientation.x = p[3];
    ov.pose.orientation.y = p[4];
    ov.pose.orientation.z = p[5];
    ov.pose.orientation.w = p[6];
    ov.pose.orientation = quatNorm(ov.pose.orientation);
    ov.width = p[7];
    ov.radius = p[8];
    ov.panelCurve = screenQuantizeCurve(p[9]);
    ov.placedDistM = screenPlacedDistanceFromOrigin(ov.pose);
    float d = ov.placedDistM >= 0.25f ? ov.placedDistM : SCREEN_DIST_DEFAULT_M;
    int oldCurved = ov.panelCurve > SCREEN_CURVE_EPS && ov.radius > 1e-4f;
    float fov = screenFovFromPlacement(ov.width, d, ov.radius, oldCurved);
    ov.nominalWidthM = screenNominalWidthFor(nominalWidthM, fov, d);
    ov.hasExplicitPitch = hasExplicitPitch ? 1 : 0;

    Vec3 savedFaceRef = screenPlacementOrigin();
    int hasFaceRef = 0;
    if (faceRefArr != NULL && (*env)->GetArrayLength(env, faceRefArr) >= FACE_REF_VALUES) {
        float fr[FACE_REF_VALUES];
        (*env)->GetFloatArrayRegion(env, faceRefArr, 0, FACE_REF_VALUES, fr);
        if (isfinite(fr[0]) && isfinite(fr[1]) && isfinite(fr[2])) {
            savedFaceRef.x = fr[0];
            savedFaceRef.y = fr[1];
            savedFaceRef.z = fr[2];
            hasFaceRef = 1;
        }
    }
    int faceActive = screenFaceViewerActive(sessionHasPalette(ctx), 0, ctx->screenFaceViewer);
    screenRestoreSavedPose(&ov.pose, faceActive, ov.hasExplicitPitch, hasFaceRef, savedFaceRef,
                           COG_TILT_MAX, NULL, &ov.faceRef);
    xrMultiScreenStoreSetPlaced(&ctx->extraPlacements, screenIndex, &ov);
    ctx->arrangeDirty = 1;
}

// Render-thread only: resets all extra screens back to the automatic arc layout (「重新排列」).
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeResetExtraScreenPlacements(
        JNIEnv* env, jobject thiz, jlong handle) {
    (void)env;
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    if (ctx->activeScreenId > 0) {
        ctx->grabMode = GRAB_NONE;
        ctx->screenLevel.active = 0;
        ctx->activeScreenId = 0;
        screenInputStopGlideSaveNext(&ctx->screenCtrl);
    }
    xrMultiScreenStoreClearAll(&ctx->extraPlacements);
    ctx->extraPosesDirty = 0;
    ctx->arrangeDirty = 1;
}

// Render-thread only: returns 1 + highest active extra screenIndex (minimum 1 = primary only),
// so Kotlin knows which screen indices are currently live when reconciling unplaced screens.
JNIEXPORT jint JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeGetActiveScreenCount(
        JNIEnv* env, jobject thiz, jlong handle) {
    (void)env;
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || ctx->sessionKind != SESSION_KIND_DREAMA_HOST) {
        return 1;
    }
    int maxIdx = 0;
    for (int i = 0; i < XR_MAX_EXTRA_SCREENS; i++) {
        if (ctx->extraScreens[i].active && ctx->extraScreens[i].screenIndex > maxIdx) {
            maxIdx = ctx->extraScreens[i].screenIndex;
        }
    }
    return (jint)(1 + maxIdx);
}

// Render-thread only: marks screen directions dirty so the next input frame emits
// IN_ARRANGE_DIRTY and resends SCREEN_ARRANGE (e.g. after reconnect or stream restart).
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeRequestScreenDirectionsSync(
        JNIEnv* env, jobject thiz, jlong handle) {
    (void)env;
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx != NULL && ctx->sessionKind == SESSION_KIND_DREAMA_HOST) {
        ctx->arrangeDirty = 1;
    }
}

// Render-thread only: copies all placed extra screen overrides into outArr
// (EXTRA_POSE_FLOATS floats per entry). Returns number of entries written.
JNIEXPORT jint JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeGetExtraScreenPlacements(
        JNIEnv* env, jobject thiz, jlong handle, jfloatArray outArr) {
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || outArr == NULL) {
        return 0;
    }
    jsize cap = (*env)->GetArrayLength(env, outArr);
    int maxEntries = cap / EXTRA_POSE_FLOATS;
    if (maxEntries <= 0) {
        return 0;
    }
    float buf[XR_MAX_STORED_EXTRA_PLACEMENTS * EXTRA_POSE_FLOATS];
    int n = 0;
    Vec3 head = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
    for (int i = 0; i < ctx->extraPlacements.count && n < maxEntries
            && n < XR_MAX_STORED_EXTRA_PLACEMENTS; i++) {
        const XrMultiScreenOverride* ov = &ctx->extraPlacements.items[i];
        if (!ov->placed) {
            continue;
        }
        XrPosef saved = (ctx->activeScreenId == ov->screenIndex)
                ? screenLevelLandedPose(&ctx->screenLevel, ov->pose, head)
                : ov->pose;
        float* dst = buf + n * EXTRA_POSE_FLOATS;
        dst[0] = (float)ov->screenIndex;
        dst[1] = ov->hasExplicitPitch ? 1.0f : 0.0f;
        dst[2] = saved.position.x;
        dst[3] = saved.position.y;
        dst[4] = saved.position.z;
        dst[5] = saved.orientation.x;
        dst[6] = saved.orientation.y;
        dst[7] = saved.orientation.z;
        dst[8] = saved.orientation.w;
        dst[9] = ov->width;
        dst[10] = ov->radius;
        dst[11] = ov->panelCurve;
        dst[12] = ov->faceRef.x;
        dst[13] = ov->faceRef.y;
        dst[14] = ov->faceRef.z;
        dst[15] = ov->nominalWidthM;
        n++;
    }
    if (n > 0) {
        (*env)->SetFloatArrayRegion(env, outArr, 0, n * EXTRA_POSE_FLOATS, buf);
    }
    return (jint)n;
}

// Render-thread only: computes live azimuth/elevation (degrees * 100 as i16) of every
// active extra screen relative to primary, for protocol v1.2 SCREEN_ARRANGE.
JNIEXPORT jint JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeGetScreenDirections(
        JNIEnv* env, jobject thiz, jlong handle, jfloatArray outArr) {
    (void)thiz;
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || outArr == NULL || ctx->sessionKind != SESSION_KIND_DREAMA_HOST
            || !ctx->placementValid) {
        return 0;
    }
    jsize cap = (*env)->GetArrayLength(env, outArr);
    int maxEntries = cap / SCREEN_DIR_FLOATS;
    if (maxEntries <= 0) {
        return 0;
    }
    XrMultiScreenDesc descs[XR_MAX_EXTRA_SCREENS];
    int nDesc = 0;
    for (int i = 0; i < XR_MAX_EXTRA_SCREENS; i++) {
        if (ctx->extraScreens[i].active && ctx->extraScreens[i].screenIndex > 0
                && ctx->extraScreens[i].width > 0 && ctx->extraScreens[i].height > 0) {
            descs[nDesc].screenIndex = ctx->extraScreens[i].screenIndex;
            descs[nDesc].aspect = (float)ctx->extraScreens[i].width
                    / (float)ctx->extraScreens[i].height;
            nDesc++;
        }
    }
    if (nDesc <= 0) {
        return 0;
    }
    int inRoom = ctx->roomHoldingScreen;
    XrPosef primaryPose = inRoom ? ctx->savedScreenPose : ctx->screenPose;
    float primaryW = inRoom ? ctx->savedScreenWidth : ctx->screenWidth;
    float primaryR = inRoom ? ctx->savedScreenRadius : ctx->screenRadius;
    float primaryH = primaryW * screenHOverW(ctx);
    float arcR = ctx->screenPlacedDistM >= 0.5f
            ? ctx->screenPlacedDistM : screenPlacedDistanceFromOrigin(primaryPose);
    if (arcR < 0.5f) arcR = 3.0f;
    float curve = effectiveCurvature(ctx);
    int curved = (curve > SCREEN_CURVE_EPS && ctx->cylinderSupported) ? 1 : 0;
    Vec3 viewer = ctx->headLockedPref ? (Vec3){ 0.0f, 0.0f, 0.0f }
            : (Vec3){ ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };

    XrMultiScreenPlacement placements[XR_MAX_EXTRA_SCREENS];
    int placed = xrMultiScreenComputeLayoutWithOverrides(
            primaryPose, primaryW, primaryH, arcR, primaryR, curved,
            curve, ctx->cylinderSupported, viewer,
            descs, nDesc, &ctx->extraPlacements, placements, XR_MAX_EXTRA_SCREENS);
    if (placed <= 0) {
        return 0;
    }
    float buf[XR_MAX_EXTRA_SCREENS * SCREEN_DIR_FLOATS];
    int outN = placed < maxEntries ? placed : maxEntries;
    for (int i = 0; i < outN; i++) {
        int16_t azC = 0, elC = 0;
        xrMultiScreenAnglesToCentiDeg(placements[i].azDeg, placements[i].elDeg, &azC, &elC);
        buf[i * SCREEN_DIR_FLOATS + 0] = (float)placements[i].screenIndex;
        buf[i * SCREEN_DIR_FLOATS + 1] = (float)azC;
        buf[i * SCREEN_DIR_FLOATS + 2] = (float)elC;
    }
    (*env)->SetFloatArrayRegion(env, outArr, 0, outN * SCREEN_DIR_FLOATS, buf);
    return (jint)outN;
}

// Render-thread only (outside acquire/release): lazily upgrades a local 2D
// single-wide video swapchain to double-wide (videoWidth * 2) when 3D or
// SBS/OU is turned on mid-session. Creates the replacement swapchain BEFORE
// releasing the old one so allocation failure safely keeps 2D playback intact.
// If creation fails, reclaims any idle/recreatable swapchains and retries once
// before latching 2D fallback and notifying the user with a toast.
int ensureVideoSwapchainStereo(XrCtx* ctx) {
    if (ctx == NULL || ctx->swapchainStereo) {
        return 1;
    }
    if (ctx->swapchainUpgradeFailed) {
        return 0;
    }
    int firstOk = reshapeVideoSwapchain(ctx, ctx->videoWidth, ctx->videoHeight, 1,
                                        "upgrade stereo swapchain");
    int shouldRetry = 0;
    int shouldLatch = 0;
    xrStereoUpgradeDecide(0, 0, firstOk, 0, &shouldRetry, &shouldLatch);
    if (firstOk) {
        return 1;
    }
    int freed = reclaimSwapchainsForVideoUpgrade(ctx);
    // Clear cached failure shape so the single retry is actually attempted
    ctx->chainFailW = 0;
    ctx->chainFailH = 0;
    ctx->chainFailStereo = 0;
    int retryOk = reshapeVideoSwapchain(ctx, ctx->videoWidth, ctx->videoHeight, 1,
                                        "upgrade stereo swapchain (retry)");
    xrStereoUpgradeDecide(0, 0, firstOk, retryOk, &shouldRetry, &shouldLatch);
    if (retryOk) {
        LOGI("depth3d: stereo swapchain upgrade succeeded on retry after reclaiming %d "
             "swapchains (%d alive)", freed, ctx->swapchainsAlive);
        return 1;
    }
    if (shouldLatch) {
        // Latch failure once so we never hammer xrCreateSwapchain every frame or hit runtime limits.
        // Also stop depth inference work while latched 2D in every session kind.
        ctx->swapchainUpgradeFailed = 1;
        atomic_store_explicit(&ctx->depthGaveUp, 1, memory_order_relaxed);
        LOGW("depth3d: could not upgrade video swapchain to %dx%d after retry "
             "(%d reclaimed, %d alive), latching 2D fallback",
             ctx->videoWidth * 2, ctx->videoHeight, freed, ctx->swapchainsAlive);
        noticePush(&ctx->notices, TOAST_STEREO_FALLBACK_2D, 0);
    }
    return 0;
}

void syncVideoSwapchainShape(XrCtx* ctx, int imm, int wantStereoChain) {
    if (ctx == NULL || !ctx->shouldRender || ctx->swapchain == XR_NULL_HANDLE) {
        return;
    }
    if (imm) {
        // Round the viewer nothing reads a second eye's half of the chain:
        // the compositor's sphere reads the decoded frame drawn as it is, at
        // its own size where GL and the runtime take it, and our own pass
        // reads the decoded frame itself, so the chain only loses its width
        int w = ctx->chainEyeW;
        int h = ctx->chainEyeH;
        if (ctx->imm.path == IMMERSIVE_PATH_LAYER) {
            int srcW = atomic_load_explicit(&ctx->sourceVideoWidth, memory_order_relaxed);
            int srcH = atomic_load_explicit(&ctx->sourceVideoHeight, memory_order_relaxed);
            int capW = ctx->glMaxTextureSize;
            int capH = ctx->glMaxTextureSize;
            if (ctx->maxChainW > 0 && (capW <= 0 || ctx->maxChainW < capW)) {
                capW = ctx->maxChainW;
            }
            if (ctx->maxChainH > 0 && (capH <= 0 || ctx->maxChainH < capH)) {
                capH = ctx->maxChainH;
            }
            int cw = 0;
            int ch = 0;
            immersiveChainSize(srcW, srcH, capW, capH, &cw, &ch);
            if (cw > 0 && ch > 0) {
                w = cw;
                h = ch;
            }
        }
        reshapeVideoSwapchain(ctx, w, h, 0, "immersive video swapchain");
        return;
    }
    // Back on the screen, the session's own shape, double wide when the 3D
    // wants it and that has not already failed
    if (ctx->chainEyeW != ctx->videoWidth || ctx->chainEyeH != ctx->videoHeight) {
        int stereo = wantStereoChain && !ctx->swapchainUpgradeFailed;
        if (!reshapeVideoSwapchain(ctx, ctx->videoWidth, ctx->videoHeight, stereo,
                                   "restore video swapchain") && stereo) {
            // The flat one, then, which is what a failed upgrade leaves
            ctx->swapchainUpgradeFailed = 1;
            atomic_store_explicit(&ctx->depthGaveUp, 1, memory_order_relaxed);
            noticePush(&ctx->notices, TOAST_STEREO_FALLBACK_2D, 0);
            reshapeVideoSwapchain(ctx, ctx->videoWidth, ctx->videoHeight, 0,
                                  "restore video swapchain");
        }
        return;
    }
    if (wantStereoChain && !ctx->swapchainStereo) {
        ensureVideoSwapchainStereo(ctx);
    }
}

JNIEXPORT jlong JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeInit(JNIEnv* env, jobject thiz,
                                                       jobject activity, jobject appContext,
                                                       jint width, jint height,
                                                       jint fps, jint stereoMode, jint depthWidth,
                                                       jint depthHeight, jboolean depthDebug,
                                                       jint convergence, jint depthScale,
                                                       jboolean handTracking, jint sharpenMode,
                                                       jint supersampleMode,
                                                       jboolean perfOverlay, jboolean ambilight,
                                                       jint ambiLevel, jboolean roomLight,
                                                       jint envResTier, jint sessionKind,
                                                       jboolean startStereoLive,
                                                       jint initialSourceFormat,
                                                       jboolean depthAlignedEligible,
                                                       jboolean depthAlignedSetting,
                                                       jboolean liveDepthGated,
                                                       jfloat liveGateFps) {
    XrCtx* ctx = calloc(1, sizeof(XrCtx));
    pthread_mutex_init(&ctx->localCmdLock, NULL);
    ctx->localCmdLockReady = 1;
    danmakuInit(ctx);
    danmakuZoneDragInit(&ctx->dmZoneDrag);
    controllerMeshBoundsReset(&ctx->controllerBounds);
    ctx->modelPtAlpha[HAND_LEFT] = 1.0f;
    ctx->modelPtAlpha[HAND_RIGHT] = 1.0f;
    ptWinInitDefault(&ctx->ptWin);
    ptWinInitDefault(&ctx->ptWinCanonical);
    ptWinEditInit(&ctx->ptWinEdit);
    ptWinRecentreReset(&ctx->ptWinRecentre);
    ptWinSwallowReset(&ctx->ptWinSwallow);
    ctx->ptWinPickerHover = -1;
    atomic_init(&ctx->depthContentPhiBits, 0);
    {
        float dmDefTop = 0.0f, dmDefBot = 0.5f;
        uint32_t dmTopBits = 0, dmBotBits = 0;
        memcpy(&dmTopBits, &dmDefTop, sizeof(dmTopBits));
        memcpy(&dmBotBits, &dmDefBot, sizeof(dmBotBits));
        atomic_init(&ctx->danmakuBandTopBits, dmTopBits);
        atomic_init(&ctx->danmakuBandBotBits, dmBotBits);
    }
    atomic_init(&ctx->subtitleContentPhiBits, 0);
    atomic_init(&ctx->subtitleContentPhiSeq, 0);
    atomic_init(&ctx->subtitleSwapchainFailed, 0);
    atomic_init(&ctx->stickBadgeSwapchainFailed, 0);
    ctx->screenFaceViewer = 1;
    ctx->screenTiltOffset = 0.0f;
    ctx->screenAdjustHand = -1;
    ctx->stickBadgeHand = HAND_RIGHT;
    screenStickBadgeReset(&ctx->stickBadge);
    {
        float defTop = 0.72f, defBot = 0.96f;
        uint32_t topBits = 0, botBits = 0;
        memcpy(&topBits, &defTop, sizeof(topBits));
        memcpy(&botBits, &defBot, sizeof(botBits));
        atomic_init(&ctx->subtitleBandTopBits, topBits);
        atomic_init(&ctx->subtitleBandBotBits, botBits);
    }
    ctx->subtitlePosDeg = 2.0f;
    ctx->subtitlePosMode = SUBTITLE_POS_BELOW;
    ctx->subtitleTrackActive = 0;
    ctx->subtitleContentFrac = 0.38f;
    ctx->subtitleReserveFrac = 0.0f;
    ctx->subtitleAuthoredTop = 0;
    ctx->subtitleFloatAuto = 1;
    subtitleDepthReset(&ctx->subtitleDepth);
    subtitleAvoidanceReset(&ctx->subtitleAvoid);
    overlaySubtitleSlotEaseReset(&ctx->subtitleSlotEase);
    ctx->lastScreenFovDeg = 50.0f;
    ctx->lastScreenVFovDeg = 28.125f;
    overlayToastPlacementInit(&ctx->toastPlacement);
    ctx->sessionKind = (sessionKind == SESSION_KIND_LOCAL_FILE
                        || sessionKind == SESSION_KIND_DREAMA_HOST)
            ? (int)sessionKind : SESSION_KIND_MOONLIGHT;
    ctx->localMedia = (ctx->sessionKind == SESSION_KIND_LOCAL_FILE) ? 1 : 0;
    ctx->stereoSourceFormat = (initialSourceFormat >= STEREO_SRC_AUTO
                               && initialSourceFormat <= STEREO_SRC_OU)
            ? initialSourceFormat : STEREO_SRC_AUTO;
    ctx->handsEnabled = handTracking;
    // EnvResTier: 0 low, 1 standard, 2 high, 3 ultra
    ctx->envResTier = envResTier;
    ctx->videoWidth = width;
    ctx->videoHeight = height;
    atomic_init(&ctx->sourceVideoWidth, width);
    atomic_init(&ctx->sourceVideoHeight, height);
    // The display is asked for a rate to match
    ctx->streamFps = fps;
    ctx->perfLevel = PERF_LEVEL_SUSTAINED_HIGH;
    // Until Java hands over the preference
    ctx->depthRateSetting = DEPTH_RATE_DEFAULT;
    depthGovernorStart(&ctx->depthGov, DEPTH_RATE_DEFAULT);
    ctx->stereoMode = stereoMode;
    // Moonlight sessions with stereo start with it on; palette sessions (local playback
    // and Dreama Host) honor initial 3D state so starting OFF skips warping until enabled.
    ctx->stereoLive = (stereoMode != DEPTH_MODE_OFF) && (!sessionHasPalette(ctx) || startStereoLive);
    ctx->drawnEyes = ctx->stereoLive ? 2 : 1;
    // The size the depth map runs at, from the model Java picked. Everything
    // the depth path allocates is sized from it, so it is settled before any
    // of that is built.
    if (!depthSizeOk(depthWidth, depthHeight)) {
        LOGW("depth size %dx%d out of range, using %d square", depthWidth, depthHeight,
             DEPTH_TEX_SIZE_DEFAULT);
        depthWidth = DEPTH_TEX_SIZE_DEFAULT;
        depthHeight = DEPTH_TEX_SIZE_DEFAULT;
    }
    ctx->depthTexW = depthWidth;
    ctx->depthTexH = depthHeight;
    ctx->depthDebug = depthDebug;
    ctx->sessionState = XR_SESSION_STATE_UNKNOWN;
    // The map is averaged per texel over 30 ms of real time, and the range it
    // is normalised against over 800 ms widening / 1500 ms narrowing, whatever
    // rate the model runs at. A scene cut starts both again rather than smoothing
    // across it.
    ctx->depthTauMs = DEPTH_TAU_DEFAULT_MS;
    ctx->depthTauAlignedMs = DEPTH_TAU_ALIGNED_DEFAULT_MS;
    ctx->rangeTauMs = DEPTH_RANGE_TAU_DEFAULT_MS;
    ctx->depthCutLevel = 1;
    atomic_init(&ctx->depthGammaPct, DEPTH_GAMMA_DEFAULT_PCT);
    atomic_init(&ctx->depthLogoMaskEnabled, 1);
    atomic_init(&ctx->depthConeEnabled, 0);
    atomic_init(&ctx->depthAutoConvEnabled, depthAutoConvDefaultEnabled(ctx->localMedia));
    depthAutoConvSnapTrackerInit(&ctx->depthStageSnapTracker);
    atomic_init(&ctx->depthPlaybackPaused, 0);
    atomic_init(&ctx->depthSeekSeq, 0);
    // Dreama Host's live depth-gated ring is decided here, before initGl plans the depth
    // staging and the ring's memory with it (xr_depth.c initDepthModel)
    atomic_init(&ctx->depthAlignedEligible,
                depthAlignInitEligible(ctx->localMedia, depthAlignedEligible, liveDepthGated));
    atomic_init(&ctx->depthAlignedSetting, depthAlignedSetting ? 1 : 0);
    atomic_init(&ctx->depthAlignedOverride, -1);
    atomic_init(&ctx->depthAlignedPaused, 0);
    atomic_init(&ctx->depthAlignedLive, 0);
    {
        float initFps = depthAlignInitFps(liveDepthGated, liveGateFps, fps);
        float initSpd = 1.0f;
        uint32_t fpsBits = 0, spdBits = 0;
        memcpy(&fpsBits, &initFps, sizeof(fpsBits));
        memcpy(&spdBits, &initSpd, sizeof(spdBits));
        atomic_init(&ctx->depthAlignedFpsBits, fpsBits);
        atomic_init(&ctx->depthAlignedSpeedBits, spdBits);
    }
    atomic_init(&ctx->depthAlignedAppliedDelayNs, 0);
    atomic_init(&ctx->depthAlignedActiveFlag, 0);
    atomic_init(&ctx->depthAlignedLiveGated, liveDepthGated ? 1 : 0);
    // Off until the player says the Mac's depth is flowing (XrRenderer.setDepthGating)
    atomic_init(&ctx->depthAlignedGatingOn, liveDepthGated ? 0 : 1);
    atomic_init(&ctx->gatedRingPresented, 0);
    // WAITING from the start when asked for: the player never reads OFF for a ring on its way
    atomic_init(&ctx->gatedRingState, depthAlignGatedInitState(liveDepthGated));
    ctx->gatedRingLoggedState = DEPTH_ALIGN_GATED_STATE_OFF;
    if (liveDepthGated) {
        LOGI("depth align: live depth-gated ring asked for at init (%.0f fps, %dx%d)",
             depthAlignInitFps(1, liveGateFps, fps), width, height);
    }
    atomic_init(&ctx->depthAlignedHoldBoundNs, 33000000LL);
    atomic_init(&ctx->gatedShareLock, 0);
    ctx->gatedLagShareCount = 0;
    ctx->gatedStatsShareReady = 0;
    for (int i = 0; i < DEPTH_ALIGN_RING_SLOTS; i++) {
        atomic_init(&ctx->alignSlotOwnerSeq[i], 0);
    }
    atomic_init(&ctx->depthAlignResetSeq, 0);
    atomic_init(&ctx->depthLastInferNs, 0);
    atomic_init(&ctx->depthInferSeq, 0);
    depthAlignInit(&ctx->alignRing);
    depthAlignCutReset(&ctx->alignCutState);
    for (int i = 0; i < DEPTH_PAIRS; i++) {
        ctx->pairAlignSlot[i] = -1;
    }
    for (int i = 0; i < DEPTH_ALIGN_RING_SLOTS; i++) {
        ctx->alignDepthCrop[i] = depthCropFull();
        ctx->alignDepthConv[i] = 0.5f;
        atomic_init(&ctx->alignDepthSeq[i], 0);
    }
    // 0.25 measured best on a captured frame: same 5 px edge as tighter
    // values with a tenth of the speckle
    ctx->upsampleSigmaR = 0.25f;
    ctx->upsampleEnabled = 1;
    ctx->depthJbuBox = 1;
    ctx->occlusionEnabled = 1;
    // The warp's edges: sample held inside the frame, shift faded out over
    // the last few pixels each side, each eye's rectangle a texel clear of the
    // seam between them, and cubic B-spline depth reads (all Newton steps at
    // <=1920 wide, last Newton step above 1920 to hold GPU budget at 4K).
    ctx->srcInsetOn = 1;
    ctx->edgeFadePx = EDGE_FADE_PX;
    ctx->edgeFadeOverride = -1;
    ctx->depthCubicOverride = -1;
    ctx->warpCubic = 1;
    ctx->seamInset = 1;
    // Off until it earns its place in a blind comparison on device
    ctx->depthSharp = 0.0f;
    // Starts where the preference left it, and the panel can change it live
    ctx->overlayVisible = perfOverlay;
    ctx->separationOverride = -1.0f;
    ctx->distanceOverride = -1.0f;
    ctx->screenOverride = -1.0f;
    // Nothing on the settings panel is being dragged, and the curve and
    // separation preferences still own their values
    ctx->panelCurve = -1.0f;
    ctx->panelSeparation = -1.0f;
    // Only a placeholder: the first endFrame writes the real one, long before
    // there is any way to open the panel and read it
    ctx->separationCurrent = 0.005f;
    ctx->warpSepClampEnabled = 1;
    depthSepClampInit(&ctx->sepClamp);
    ctx->eyeSeparationM = DEPTH_DEFAULT_IPD_M;
    atomic_init(&ctx->separationEffBits, 0);
    storeAtomicFloat(&ctx->separationEffBits, ctx->separationCurrent, memory_order_relaxed);
    ctx->dmProjEnabled = 1;
    ctx->dmProjMipEnabled = 1;
    ctx->layerSamplingMode = LAYER_SAMPLING_AUTO;
    ctx->layerSamplingLogged = -1;
    // MiDaS's pair and presets until Java hands down the running model's
    ctx->defaultSeparation = 0.005f;
    ctx->defaultConvergence = 0.5f;
    ctx->presetUnits[COG_PRESET_COMFORT] = 2;
    ctx->presetUnits[COG_PRESET_BALANCED] = 5;
    ctx->presetUnits[COG_PRESET_STRONG] = 8;
    ctx->cogDragSlider = -1;
    ctx->cogDragHand = -1;
    ctx->cogDragFace = -1;
    ctx->cogHoverSlider = -1;
    ctx->streamResCell = -1;
    ctx->streamBitrateCell = -1;
    ctx->streamMouseCell = 0;
    // Nothing the splash waits on is ready yet, and no map has been made
    ctx->fadeNs = FADE_NS;
    for (int i = 0; i < SPLASH_WAIT_KINDS; i++) {
        ctx->splashReadyMs[i] = -1;
    }
    ctx->splashWedgesShown = -1;
    atomic_init(&ctx->depthMapsStaged, 0);
    atomic_init(&ctx->depthGaveUp, 0);
    // Nothing said yet, and kind 0 is a real one
    noticeInit(&ctx->notices);
    ctx->toastDrawnKind = -1;
    // No key under the ray, and zero is a real key
    ctx->kbHoverKey = -1;
    ctx->hoverScreenIndex = -1;
    ctx->lastHitScreen = -1;
    xrMultiScreenStoreInit(&ctx->extraPlacements);
    ctx->activeScreenId = 0;
    ctx->hoverHandleScreen = 0;
    ctx->barScreenShown = -1;
    ctx->barStateShown = HOST_BAR_STATE_REST;
    ctx->pointerMinCutoff = POINTER_MIN_CUTOFF;
    ctx->pointerBeta = POINTER_BETA;
    ctx->aimMinCutoff = AIM_MIN_CUTOFF;
    ctx->aimBeta = AIM_BETA;
    ctx->pointerWake = POINTER_WAKE_SEC;
    ctx->pointerSleep = POINTER_SLEEP_SEC;
    // 1 cm reads as a thin line at 3 m without disappearing
    ctx->beamWidth = 0.010f;
    // The ray shows until Java hands down the setting, and nothing has been
    // said about it yet
    ctx->raySetting = 1;
    ctx->rayDrawnSaid = -1;
    // Head aim stays off until Java hands down the setting, at the defaults
    ctx->headAimSensitivity = HEAD_AIM_SENSITIVITY_DEFAULT;
    ctx->headAimDeadZone = HEAD_AIM_DEADZONE_DEFAULT;
    headAimReset(&ctx->headAim);
    pointerNudgeReset(&ctx->headAimNudge);
    ctx->headAimSaid = -1;
    // Pointer mode, as every session starts, and the pad resting, so the
    // first frame it is live holds back whatever is already down
    ctx->padDeadzone = PAD_STICK_DEADZONE_DEFAULT;
    ctx->padShortcut = PAD_SHORTCUT_MENU_GRIP;
    padToggleReset(&ctx->padToggle);
    padChordReset(&ctx->padChord, 0);
    padRest(&ctx->pad);
    ctx->padResting = 1;
    // Local-playback trigger+stick screen adjustment starts enabled until Java hands down pref
    ctx->triggerScreenAdjustOn = 1;
    screenInputInit(&ctx->screenCtrl);
    paletteInit(&ctx->palette);
    paletteSuppressLatchReset(&ctx->paletteLatch);
    ctx->paletteActiveRowMask = 0xF;
    ctx->paletteDragHand = -1;
    ctx->paletteSliderHand = -1;
    // Comfort comes from absolute disparity and depth comes from the steps
    // between objects, so the overall shape is pulled toward the screen plane
    // while the local detail is boosted. Measured on captured frames this is
    // about 40 percent more depth at the object boundaries for slightly less
    // clipping than leaving it alone, where the best plain tone curve managed
    // 16 percent.
    ctx->depthGlobal = 1.0f;
    ctx->convergence = convergence / 100.0f;
    ctx->convergenceOverride = -1.0f;
    ctx->activeConvergence = ctx->convergence;
    atomic_init(&ctx->userConvergenceBits, 0);
    atomic_init(&ctx->convergenceOverrideBits, 0);
    atomic_init(&ctx->activeConvergenceBits, 0);
    atomic_init(&ctx->activeConvergencePublished, 0);
    storeAtomicFloat(&ctx->userConvergenceBits, ctx->convergence, memory_order_relaxed);
    storeAtomicFloat(&ctx->convergenceOverrideBits, -1.0f, memory_order_relaxed);
    storeAtomicFloat(&ctx->activeConvergenceBits, ctx->convergence, memory_order_relaxed);
    depthAutoConvInit(&ctx->autoConv, ctx->convergence);
    ctx->depthLocal = depthScale / 100.0f;
    ctx->sharpenMode = sharpenMode >= 0 && sharpenMode <= 2 ? sharpenMode : 0;
    ctx->supersampleMode = supersampleMode >= 0 && supersampleMode <= 2 ? supersampleMode : 0;
    // The panel owns the glow until a debug property says otherwise
    ctx->ambilightOn = ambilight;
    ctx->ambiIntensity = (ambiLevel < 0 ? 0 : (ambiLevel > 100 ? 100 : ambiLevel)) / 100.0f;
    ctx->ambiOverride = -1;
    // The picture as streamed until Java hands down what the preferences say
    for (int row = 0; row < PICTURE_VALUES; row++) {
        ctx->pictureUnits[row] = pictureDefault(row);
    }
    ctx->grade = pictureGradeFor(ctx->pictureUnits);
    ctx->gradeOn = 0;
    // The room's own light off the picture, which the panel owns from here on
    ctx->roomLightOn = roomLight;
    // And each room's own rows as its table row starts them, until Java hands
    // down what the preferences say
    roomLevelsFromTable(ctx);
    // Same for the room, which the picker sets and a property can force, and
    // for the size and brightness it is drawn at, which its params own until
    // a property says otherwise
    ctx->roomOverride = -1;
    ctx->roomScaleOverride = -1.0f;
    ctx->roomDimOverride = -1.0f;
    // Roughly ten frames to cross a scene cut, which reads as the glow
    // following the picture rather than flashing with it
    ctx->ambiSmooth = 0.08f;
    // The glow's colours lifted to a steady luma, with a dark edge rolled off
    ctx->glowNorm = 1;
    // Letterbox detection on, with nothing found yet, so the sample pass starts
    // on the whole frame
    ctx->ambiBarDetect = 1;
    ctx->depthCropEnabled = 1;
    atomic_init(&ctx->depthGpuPostEnabled, 1);
    depthCropInit(&ctx->depthCrop);
    atomic_init(&ctx->depthNewVideoSeq, 0);
    for (int i = 0; i < DEPTH_TEX_COUNT; i++) {
        ctx->depthSlotCrop[i] = depthCropFull();
        ctx->depthSlotConv[i] = 0.5f;
    }
    for (int i = 0; i < DEPTH_PAIRS; i++) {
        ctx->pairCrop[i] = depthCropFull();
    }
    ctx->ambiCrop[0] = 0.0f;
    ctx->ambiCrop[1] = 0.0f;
    ctx->ambiCrop[2] = 1.0f;
    ctx->ambiCrop[3] = 1.0f;
    // No environment logged yet, and cell 0 is a real choice
    ctx->loggedChoice = -1;
    // The whole grid is live until the art arrives with the real count
    ctx->pickerCells = PICKER_CELLS;
    (*env)->GetJavaVM(env, &ctx->vm);
    ctx->activity = (*env)->NewGlobalRef(env, activity);

    // Whatever an earlier start left is not this one's to report
    pthread_mutex_lock(&failedStartLock);
    failedStartSet = 0;
    pthread_mutex_unlock(&failedStartLock);
    ctx->start = calloc(1, sizeof(struct StartReport));

    int started = initXrInstance(env, ctx, appContext) && initEgl(ctx) && initXrSession(ctx) &&
                  initSwapchain(ctx);
    if (started && !initGl(ctx)) {
        startStopped(ctx, "gl", "initGl", XR_SUCCESS);
        startDetail(ctx, "the GL lines above say which");
        started = 0;
    }
    if (!started) {
        publishStartFailure(ctx);
        destroyCtx(env, ctx);
        return 0;
    }
    free(ctx->start);
    ctx->start = NULL;

    // Optional: a runtime with no controllers, or one that rejects every
    // binding we know, still streams. It just has no pointer.
    if (!initXrInput(ctx)) {
        LOGW("controller input unavailable, pointer off");
        destroyXrInput(ctx);
    }
    else if (!createPointerSwapchain(ctx)) {
        LOGW("pointer swapchain unavailable, the ray will not be drawn");
    }

    LOGEV("OpenXR init complete (cylinder=%d equirect2=%d srgbWriteControl=%d maxLayers=%d)",
         ctx->cylinderSupported, ctx->equirect2Supported, ctx->srgbWriteControl,
         ctx->maxLayerCount);
    return (jlong)(intptr_t)ctx;
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetCaptureDir(JNIEnv* env, jobject thiz,
                                                                jlong handle, jstring dir) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || dir == NULL) {
        return;
    }
    const char* chars = (*env)->GetStringUTFChars(env, dir, NULL);
    if (chars != NULL) {
        strncpy(ctx->captureDir, chars, sizeof(ctx->captureDir) - 1);
        (*env)->ReleaseStringUTFChars(env, dir, chars);
        LOGI("capture dir %s, setprop %s to dump a frame", ctx->captureDir, CAPTURE_PROP);
    }
}

JNIEXPORT jint JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeGetTexId(JNIEnv* env, jobject thiz, jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    return ctx != NULL ? (jint)ctx->oesTexture : 0;
}

#define XR_TIME_SRC_PROBING   0
#define XR_TIME_SRC_TIMESPEC  1
#define XR_TIME_SRC_MONOTONIC 2
#define XR_TIME_SRC_BOOTTIME  3
#define XR_TIME_SRC_FALLBACK  4
#define XR_TIME_PROBE_REQUIRED 6
#define XR_TIME_PROBE_MAX_ATTEMPTS 20

// Converts OpenXR XrTime (predictedDisplayTime) to CLOCK_MONOTONIC nanoseconds
// without introducing CPU wakeup jitter. Without XR_KHR_convert_timespec_time,
// requires the candidate clock domain's lead offset to stay stable across
// XR_TIME_PROBE_REQUIRED consecutive frames before locking, else falls back to
// returning 0 (CPU nowNs behaviour). Logs once which path is used.
static int64_t displayTimeToMonoNs(XrCtx* ctx, XrTime displayTime, int64_t monoRefNs) {
    if (displayTime <= 0) {
        return 0;
    }
    if (ctx->convertTimespecSupported && ctx->pfnConvertTimeToTimespecTime != NULL) {
        struct timespec ts;
        if (XR_SUCCEEDED(ctx->pfnConvertTimeToTimespecTime(ctx->instance, displayTime, &ts))) {
            if (ctx->xrTimeSource != XR_TIME_SRC_TIMESPEC) {
                ctx->xrTimeSource = XR_TIME_SRC_TIMESPEC;
                LOGEV("predictedDisplayTime clock: XR_KHR_convert_timespec_time");
            }
            return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
        }
    }

    int64_t raw = (int64_t)displayTime;
    if (ctx->xrTimeSource == XR_TIME_SRC_MONOTONIC) {
        int64_t diff = raw - monoRefNs;
        return (diff >= -100000000LL && diff <= 300000000LL) ? raw : 0;
    }
    if (ctx->xrTimeSource == XR_TIME_SRC_BOOTTIME) {
#ifdef CLOCK_BOOTTIME
        struct timespec tsBoot, tsMono;
        if (clock_gettime(CLOCK_BOOTTIME, &tsBoot) == 0
                && clock_gettime(CLOCK_MONOTONIC, &tsMono) == 0) {
            int64_t bootNs = (int64_t)tsBoot.tv_sec * 1000000000LL + (int64_t)tsBoot.tv_nsec;
            int64_t monoNs = (int64_t)tsMono.tv_sec * 1000000000LL + (int64_t)tsMono.tv_nsec;
            int64_t diffBoot = raw - bootNs;
            if (diffBoot >= -100000000LL && diffBoot <= 300000000LL) {
                return raw - (bootNs - monoNs);
            }
        }
#endif
        return 0;
    }
    if (ctx->xrTimeSource == XR_TIME_SRC_FALLBACK) {
        return 0;
    }

    // Probing phase: verify candidate MONOTONIC vs BOOTTIME stability over several frames.
    // Evaluate BOTH domains; if both fall in the plausible window and differ by > 1 ms,
    // the domain is ambiguous so fall back to CPU nowNs (log once).
    int64_t diffMono = raw - monoRefNs;
    int monoOk = (diffMono >= -50000000LL && diffMono <= 250000000LL) ? 1 : 0;
    int bootOk = 0;
    int64_t diffBoot = 0;
    int64_t bootToMonoOffset = 0;
#ifdef CLOCK_BOOTTIME
    {
        struct timespec tsBoot, tsMono;
        if (clock_gettime(CLOCK_BOOTTIME, &tsBoot) == 0
                && clock_gettime(CLOCK_MONOTONIC, &tsMono) == 0) {
            int64_t bootNs = (int64_t)tsBoot.tv_sec * 1000000000LL + (int64_t)tsBoot.tv_nsec;
            int64_t monoNs = (int64_t)tsMono.tv_sec * 1000000000LL + (int64_t)tsMono.tv_nsec;
            bootToMonoOffset = bootNs - monoNs;
            diffBoot = raw - bootNs;
            bootOk = (diffBoot >= -50000000LL && diffBoot <= 250000000LL) ? 1 : 0;
        }
    }
#endif
    if (monoOk && bootOk && llabs(bootToMonoOffset) > 1000000LL) {
        ctx->xrTimeSource = XR_TIME_SRC_FALLBACK;
        LOGEV("predictedDisplayTime clock: fallback to CPU nowNs "
              "(ambiguous MONOTONIC vs BOOTTIME, offset %.1f ms)",
              bootToMonoOffset / 1e6);
        return 0;
    }

    int cand = 0;
    int64_t candLead = 0;
    int64_t candMapped = 0;
    if (monoOk) {
        cand = XR_TIME_SRC_MONOTONIC;
        candLead = diffMono;
        candMapped = raw;
    }
    else if (bootOk) {
        cand = XR_TIME_SRC_BOOTTIME;
        candLead = diffBoot;
        candMapped = raw - bootToMonoOffset;
    }

    if (cand != 0 && cand == ctx->xrTimeProbeCand
            && llabs(candLead - ctx->xrTimeCandLeadNs) <= 20000000LL) {
        ctx->xrTimeProbeStable++;
        ctx->xrTimeCandLeadNs = (ctx->xrTimeCandLeadNs * 3 + candLead) / 4;
        if (ctx->xrTimeProbeStable >= XR_TIME_PROBE_REQUIRED) {
            ctx->xrTimeSource = cand;
            LOGEV("predictedDisplayTime clock: %s (verified over %d frames, lead %.1f ms)",
                  cand == XR_TIME_SRC_MONOTONIC ? "CLOCK_MONOTONIC" : "CLOCK_BOOTTIME",
                  ctx->xrTimeProbeStable, ctx->xrTimeCandLeadNs / 1e6);
            return candMapped;
        }
    }
    else if (cand != 0) {
        ctx->xrTimeProbeCand = cand;
        ctx->xrTimeCandLeadNs = candLead;
        ctx->xrTimeProbeStable = 1;
    }
    else {
        ctx->xrTimeProbeCand = 0;
        ctx->xrTimeProbeStable = 0;
    }

    if (++ctx->xrTimeProbeAttempts >= XR_TIME_PROBE_MAX_ATTEMPTS
            && ctx->xrTimeSource == XR_TIME_SRC_PROBING) {
        ctx->xrTimeSource = XR_TIME_SRC_FALLBACK;
        LOGEV("predictedDisplayTime clock: fallback to CPU nowNs (no stable clock match)");
    }
    return 0;
}

JNIEXPORT jint JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeWaitBeginFrame(JNIEnv* env, jobject thiz, jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return FRAME_EXIT;
    }

    pollEvents(ctx);

    if (ctx->exitRequested) {
        return FRAME_EXIT;
    }

    if (!ctx->sessionRunning) {
        // However long the runtime takes, a boundary prompt answered slowly
        // included: nothing here gives up on it, it only says it is waiting
        int64_t now = nowNs();
        if (ctx->waitingSinceNs == 0) {
            ctx->waitingSinceNs = now;
            ctx->waitingLoggedNs = now;
        }
        else if ((now - ctx->waitingLoggedNs) / 1000000L >= 10000L) {
            ctx->waitingLoggedNs = now;
            LOGEV("waiting for the headset: session state %d, not running for %ld s",
                  ctx->sessionState, (long)((now - ctx->waitingSinceNs) / 1000000000L));
        }
        usleep(10000);
        return FRAME_IDLE;
    }
    ctx->waitingSinceNs = 0;

    // The fail knob's exit, which only a debug build reads: the runtime asked
    // to end a focused session, and the states that follow end the loop
    if (ctx->exitKnob && ctx->sessionState == XR_SESSION_STATE_FOCUSED) {
        int64_t now = nowNs();
        if (ctx->exitKnobAtNs == 0) {
            ctx->exitKnobAtNs = now + EXIT_KNOB_DELAY_NS;
        }
        else if (now >= ctx->exitKnobAtNs) {
            ctx->exitKnob = 0;
            LOGEV("exit knob: asking the runtime to end the session");
            checkXr(xrRequestExitSession(ctx->session), "xrRequestExitSession");
        }
    }

    XrFrameState frameState = { XR_TYPE_FRAME_STATE };
    int64_t waitStartNs = nowNs();
    if (!checkXr(xrWaitFrame(ctx->session, NULL, &frameState), "xrWaitFrame")) {
        runtimeEnded(ctx, "xrWaitFrame failed", lastFailedResult);
        return FRAME_EXIT;
    }
    int64_t waitRetNs = nowNs();
    if (!checkXr(xrBeginFrame(ctx->session, NULL), "xrBeginFrame")) {
        runtimeEnded(ctx, "xrBeginFrame failed", lastFailedResult);
        return FRAME_EXIT;
    }
    int64_t beginDoneNs = nowNs();

    ctx->renderFrameSeq++;
    ctx->roomFrameNs = beginDoneNs;
    ctx->frameProf.curWaitNs = waitRetNs - waitStartNs;
    ctx->frameProf.curWaitToBeginNs = beginDoneNs - waitRetNs;
    ctx->frameProf.curBeginDoneNs = beginDoneNs;
    ctx->frameProf.curLatchJavaNs = 0;
    ctx->frameProf.curAlignIngestNs = 0;
    ctx->frameProf.curDepthCapNs = 0;
    ctx->frameProf.curRoomWallNs = 0;

    ctx->predictedDisplayTime = frameState.predictedDisplayTime;
    ctx->predictedDisplayMonoNs = displayTimeToMonoNs(ctx, frameState.predictedDisplayTime, waitRetNs);
    ctx->shouldRender = frameState.shouldRender;
    displayFrameBegun(ctx, &frameState);
    return FRAME_RENDER;
}

// Why the runtime ended the frame loop, or null where it did not say
JNIEXPORT jstring JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeGetExitReason(JNIEnv* env, jobject thiz,
                                                                jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || ctx->exitReason[0] == '\0') {
        return NULL;
    }
    return (*env)->NewStringUTF(env, ctx->exitReason);
}

// Where the session stands for a removed headset's hold: away once it has
// gone to stopping or idle after a first focus, until it is focused again
JNIEXPORT jint JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeGetPresence(JNIEnv* env, jobject thiz,
                                                              jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return PRESENCE_OTHER;
    }
    if (ctx->sessionState == XR_SESSION_STATE_FOCUSED) {
        return PRESENCE_FOCUSED;
    }
    if (ctx->everFocused && (ctx->sessionState == XR_SESSION_STATE_STOPPING
                             || ctx->sessionState == XR_SESSION_STATE_IDLE)) {
        return PRESENCE_AWAY;
    }
    return PRESENCE_OTHER;
}

// Whether the session has been focused at least once, which is when the launch
// is through and the activity's usual rules about stopping apply again
JNIEXPORT jboolean JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeHasBeenFocused(JNIEnv* env, jobject thiz,
                                                                 jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    return (ctx != NULL && ctx->everFocused) ? JNI_TRUE : JNI_FALSE;
}

// Where the last start that failed stopped, taken once: step, call, the
// XrResult as a number and by name, detail, runtime, the extensions offered
// and those asked for, in that order, as XrStartFailure reads them. Null when
// there is none.
JNIEXPORT jobjectArray JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeTakeStartFailure(JNIEnv* env, jclass clazz) {
    struct StartReport* r = malloc(sizeof(struct StartReport));
    if (r == NULL) {
        return NULL;
    }
    pthread_mutex_lock(&failedStartLock);
    int set = failedStartSet;
    if (set) {
        *r = failedStart;
        failedStartSet = 0;
    }
    pthread_mutex_unlock(&failedStartLock);
    if (!set) {
        free(r);
        return NULL;
    }

    char result[16];
    snprintf(result, sizeof(result), "%d", (int)r->result);
    const char* fields[] = {
        r->step, r->call, result, r->result != XR_SUCCESS ? xrResultName(r->result) : "",
        r->detail, r->runtime, r->offered, r->requested
    };
    const int count = (int)(sizeof(fields) / sizeof(fields[0]));
    jclass stringClass = (*env)->FindClass(env, "java/lang/String");
    jobjectArray out = stringClass != NULL
            ? (*env)->NewObjectArray(env, count, stringClass, NULL) : NULL;
    for (int i = 0; out != NULL && i < count; i++) {
        jstring s = (*env)->NewStringUTF(env, fields[i]);
        if (s == NULL) {
            out = NULL;
            break;
        }
        (*env)->SetObjectArrayElement(env, out, i, s);
        (*env)->DeleteLocalRef(env, s);
    }
    free(r);
    return out;
}

// The runtime's name and version, for a report to carry, or null before the
// instance has said
JNIEXPORT jstring JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeGetRuntime(JNIEnv* env, jobject thiz,
                                                             jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || ctx->runtimeLabel[0] == '\0') {
        return NULL;
    }
    return (*env)->NewStringUTF(env, ctx->runtimeLabel);
}

// Whether curved screens are available at all, which is what says if the panel
// should draw its curve row live or greyed out
JNIEXPORT jboolean JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeGetCylinderSupported(JNIEnv* env, jobject thiz,
                                                                       jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    return (ctx != NULL && ctx->cylinderSupported) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeDestroy(JNIEnv* env, jobject thiz, jlong handle,
                                                          jboolean depthStillRunning) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    destroyCtxInternal(env, ctx, depthStillRunning ? 1 : 0);
    LOGI("OpenXR renderer destroyed");
}
