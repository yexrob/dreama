// The end of the frame: every composition layer the session shows,
// assembled in draw order and handed to the compositor.
#include "xr_renderer.h"

// What a frame carries at its fullest, counted against the Pico's sixteen, the
// lowest limit of the headsets here (the Quests report 32, but the Quest 3
// refuses more than 16 all the same, so 16 is used everywhere). The settings
// panel is modal, and the frame a modal opens sheds the bar furniture, so the
// two never land in one frame together. With the panel open the clock strip
// over it is always up, and a step button under the ray takes the hover ring a
// cell would. The toast can land on any of these, one layer more.
//   Screen tab: the glow, both eyes, the stats, the cog button, the panel,
//     the clock, six thumbs, the hover ring, ray and cursor: 16. With the
//     screen locked to the head head aim's two rows are live, two thumbs more
//     and the strip of values beside them: 19, three past.
//   Room tab, in a room where it takes the screen tab's place: the room, the
//     glow, both eyes, the stats, the cog button, the panel, the clock, the
//     strip of percents, two rings on its rows of cells and the hover ring,
//     three thumbs, ray and cursor: 17, one past.
//   Display tab in a room: its choices are one strip rather than a ring a
//     row, so the room, the glow, both eyes, the stats, the cog button, the
//     panel, the clock, the marks, the hover ring, the glow level's thumb,
//     ray and cursor: 14.
//   3D tab in a room: the rings on its preset and its switch, the hover ring
//     and two thumbs over the same: 16.
//   Picture tab in a room: the room, the glow, both eyes, the stats, the cog
//     button, the panel, the clock, the strip of values, four thumbs, the
//     hover ring, ray and cursor: 16.
//   About tab in a room: no rows, so the room, the glow, both eyes, the
//     stats, the cog button, the panel, the clock, the ring on whichever of
//     its two buttons is under the ray, ray and cursor: 11.
//   The bar: the pill and all seven buttons (exit, gamepad, environment, cog,
//     keyboard, ray, 3D) over the glow, both eyes, the stats, ray and cursor:
//     14, and 14 in a room, where the pill gives way to the room's own layer.
//     15 with the toast. With the ray switched off it is one fewer, since the
//     bar is not a panel and brings no beam back. With the screen locked to
//     the head, outside a room, head aim's button is an eighth: 15, 16 with
//     the toast.
//   The controller models are a projection layer of their own, over the
//     picture and the panels, and the ray and the cursor are drawn into it
//     (xr_pointer_geom.h), so while a model shows their two quads give way to
//     its one: one fewer on any of these. The bar to 13, 14 with the toast
//     (14 and 15 with head aim's button), the Display tab to 13 and the About
//     tab to 10, the screen, 3D and Picture tabs to 15, the Room tab to 16,
//     and the head locked screen tab to 18. Where the pass could not draw the
//     pointer (its program would not build) the quads go over the models as
//     they did, one more than without them: the bar to 15, 16 with the
//     toast, the screen, 3D and Picture tabs to 17, the Room tab to 18 and
//     the head locked screen tab to 20.
// So a frame over the runtime's limit sheds, in this order, the toast, the
// controller models when the quads draw the pointer, the hover ring, the cog
// button and the clock strip (see nativeEndFrame), and never the models
// carrying the pointer, since the ray and the cursor would go with them, as
// their own quads never go. That brings every case above to 16 or under with the
// toast up. The head locked screen tab at its fullest, models and toast
// included, is 19 with the models carrying the pointer and comes down to 16
// shedding the toast, the hover ring and the cog button; 21 with the quads,
// down to exactly 16 as before. The head locked bar at its fullest is 15
// with the toast, and with the quads 17, down to 16.
// Switching the 3D off only ever takes a layer away: both eyes are then one.
// The keyboard sheds the bar furniture and adds only its panel and one ring,
// so it comes to 9. The report sheet puts the settings panel away and brings
// the keyboard up under it, so it is the keyboard's 9 and its own sheet: 10.
// Each is one fewer with the controller models up and carrying the pointer,
// one more with the quads.
// The exit prompt sheds the furniture too and adds its own sheet and the
// button that opened it, so it comes to less again. The hand lock hint is a
// modal the same way: it sheds the furniture and adds its sheet and the ring
// on the button under the ray, which takes the hover ring's slot and so goes
// with it, so the room, the glow, both eyes, the stats, the sheet, the ring,
// ray and cursor: 9, with the models and the toast 9 (11 with the quads).
// Round the viewer the toast goes under the models (pointerModelsOverToast),
// out where the panel is, so a hand at arm's length is never covered by
// something metres off; on a flat screen it is over them as before.
// A panel fading out keeps the bar furniture down until it has gone, and one
// opening cuts any other's fade short, so a fade never stacks two of these.
// The launch splash is two layers and all the frame carries while it is
// fully up; as it fades the room, the glow, the eyes and the stats come up under it, five
// more, with no furniture and no toast, since neither input nor notices move
// until it has gone.
// Sized well past all that anyway: an overflow here is a smashed stack, and
// the margin costs a few pointers.
#define FRAME_MAX_LAYERS 40

// The display tab's marks go back to Java one value a row
_Static_assert(MARK_VALUES == COG_OPTION_COUNT, "a mark for every display tab row");

// Every composition layer a frame can carry, on nativeEndFrame's stack for as
// long as xrEndFrame needs them
typedef struct {
    // The picture round the viewer: the compositor's sphere, an eye a layer,
    // or our own pass's projection
    XrCompositionLayerEquirect2KHR immersiveEquirect[2];
    XrCompositionLayerProjection immersiveProj;
    XrCompositionLayerProjectionView immersiveViews[ROOM_EYES];
    // The dim over the compositor's sphere while something is up over it,
    // and the colour scale it fades by
    XrCompositionLayerQuad immersiveDim;
    XrCompositionLayerColorScaleBiasKHR immersiveDimScale;
    XrCompositionLayerProjection room;
    XrCompositionLayerProjectionView roomViews[ROOM_EYES];
    XrCompositionLayerProjection ptBackdrop;
    XrCompositionLayerProjectionView ptBackdropViews[ROOM_EYES];
    XrCompositionLayerQuad dimmer;
    XrCompositionLayerQuad groundGrid;
    XrCompositionLayerQuad groundContact;
    XrCompositionLayerQuad glow;
    // The glow's shape round a curved picture, in the quad's place
    XrCompositionLayerCylinderKHR glowCylinder;
    XrCompositionLayerQuad video[2];
    XrCompositionLayerCylinderKHR cylinder[2];
    // Dreama Host multi-screen virtual secondary displays (2D mono quad/cylinder + hover highlight)
    XrCompositionLayerQuad extraVideo[XR_MAX_EXTRA_SCREENS];
    XrCompositionLayerCylinderKHR extraCylinder[XR_MAX_EXTRA_SCREENS];
    XrCompositionLayerQuad extraOutlineQuad;
    XrCompositionLayerCylinderKHR extraOutlineCyl;
    XrCompositionLayerQuad danmakuShadowQuad;
    XrCompositionLayerCylinderKHR danmakuShadowCyl;
    XrCompositionLayerQuad danmakuQuad[2];
    XrCompositionLayerCylinderKHR danmakuCyl[2];
    XrCompositionLayerProjection danmakuSurroundProj;
    XrCompositionLayerProjectionView danmakuSurroundViews[ROOM_EYES];
    XrCompositionLayerQuad subtitleQuad;
    XrCompositionLayerCylinderKHR subtitleCyl;
    XrCompositionLayerQuad overlay;
    XrCompositionLayerQuad transport;
    XrCompositionLayerCylinderKHR transportCylinder;
    XrCompositionLayerQuad palette;
    // The transport's dock over the palette's top edge (flat and immersive local playback)
    XrCompositionLayerQuad dock;
    XrCompositionLayerQuad stickBadge;
    XrCompositionLayerQuad handle;
    XrCompositionLayerQuad envButton;
    XrCompositionLayerQuad cogButton;
    XrCompositionLayerQuad kbButton;
    XrCompositionLayerQuad exitButton;
    XrCompositionLayerQuad stereoButton;
    XrCompositionLayerQuad rayButton;
    XrCompositionLayerQuad aimButton;
    XrCompositionLayerQuad padButton;
    XrCompositionLayerQuad exitPrompt;
    XrCompositionLayerQuad report;
    XrCompositionLayerQuad hint;
    XrCompositionLayerQuad picker;
    XrCompositionLayerQuad outline[2];
    XrCompositionLayerQuad cogPanel;
    // One per option row for what is chosen, plus one for the hover
    XrCompositionLayerQuad cogMark[COG_OPTION_COUNT + 1];
    XrCompositionLayerQuad cogReadout;
    XrCompositionLayerQuad cogMarks;
    XrCompositionLayerQuad cogClock;
    // One per row of whichever tab has the most. The display tab's glow level
    // track is its last row, so it is the one that sets the size.
    XrCompositionLayerQuad cogThumb[COG_DISPLAY_SLIDER_ROW + 1 > COG_SCREEN_ROW_COUNT
                                    ? COG_DISPLAY_SLIDER_ROW + 1 : COG_SCREEN_ROW_COUNT];
    XrCompositionLayerQuad kbPanel;
    XrCompositionLayerQuad kbMark;
    XrCompositionLayerQuad beam;
    XrCompositionLayerQuad dot;
    // The controller models, over the picture and the panels, with the beam
    // and the dot drawn into them where they can be (xr_pointer_geom.h) and
    // as the two quads above, over them, where not. Whether the layer went up
    // this frame, and whether it carries the ray, which keeps it off the
    // drop ladder as the ray's own quads are (OVERLAY_SLOT_MODELS_POINTER).
    XrCompositionLayerProjection models;
    XrCompositionLayerProjectionView modelViews[ROOM_EYES];
    int modelsUp;
    int modelsCarryPointer;
    XrCompositionLayerQuad toast;
    XrCompositionLayerQuad splashGround;
    XrCompositionLayerQuad splashSheet;
    XrCompositionLayerSettingsFB settings;
    // NULL when sharpening and supersampling are both off or unsupported,
    // which leaves every chain untouched
    const void* settingsChain;
    // S5: video-layer-only sampling override (debug.dreama.layer.sampling)
    XrCompositionLayerSettingsFB videoSettings;
    const void* videoSettingsChain;
    // The colour scale on whatever is part way through a fade, one per thing
    // that fades, ahead of the settings chain on the layers that carry it and
    // on its own on the rest
    XrCompositionLayerColorScaleBiasKHR fades[FADE_SLOTS][2];
    const XrCompositionLayerBaseHeader* order[FRAME_MAX_LAYERS];
    int slotKind[FRAME_MAX_LAYERS];
    int slotPriority[FRAME_MAX_LAYERS];
    uint32_t count;
} FrameLayers;

// What a layer chains on as it fades: the settings chain on the layers that
// carry it, behind a colour scale while the fade is part way. At rest, or on a
// runtime without the extension, the chain is what it always was. Every
// channel is scaled, since the art's alpha is premultiplied.
static const void* fadeNext(XrCtx* ctx, FrameLayers* layers, int slot, int sharp, float level) {
    const void* next = sharp ? layers->settingsChain : NULL;
    if (!ctx->colorScaleSupported || level >= 1.0f) {
        return next;
    }
    XrCompositionLayerColorScaleBiasKHR* scale = &layers->fades[slot][sharp ? 1 : 0];
    memset(scale, 0, sizeof(*scale));
    scale->type = XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR;
    scale->next = next;
    scale->colorScale.r = level;
    scale->colorScale.g = level;
    scale->colorScale.b = level;
    scale->colorScale.a = level;
    return scale;
}

// What every layer builder reads about this frame, worked out once
typedef struct {
    XrSpace space;
    XrPosef screenPose;
    float screenWidth;
    float screenHeight;
    float aspect;
    float curve;
    int screenCurved;
    int stereo;
    int roomOn;
    int headLocked;
    int eyeSwap;
    // The distance the overlays size against: the screen's as placed, or the
    // fixed panel's with the picture round the viewer
    float placedDistM;
    // The bar and the two buttons beside it share a hover area, so reaching
    // for one keeps the others on screen rather than swapping them. A modal
    // takes it away on the very frame it opens: the hover is still on the
    // button that was pressed, so the furniture and the panel would both go
    // up for one frame, and that stack overflowed the runtime's layer limit
    // and cost the whole frame with a -24 on device.
    int barArea;
    // Where the bar's row hangs, under the picture as drawn
    BarFrame bar;
    // Dreama Host per-frame computed extra screen placements (auto + world-locked placed)
    XrMultiScreenPlacement extraPlacements[XR_MAX_EXTRA_SCREENS];
    int extraSlot[XR_MAX_EXTRA_SCREENS];
    int extraCount;
} FrameView;

// Maps a pushed FrameLayers pointer to its production drop-ladder slot kind.
static int classifyLayerSlot(const FrameLayers* layers, const void* layer) {
    if (layer == &layers->toast) return OVERLAY_SLOT_TOAST;
    if (layer == &layers->overlay) return OVERLAY_SLOT_STATS;
    if (layer == &layers->groundContact) return OVERLAY_SLOT_GROUND_GLOW;
    if (layer == &layers->groundGrid) return OVERLAY_SLOT_GROUND_GRID;
    if (layer == &layers->stickBadge) return OVERLAY_SLOT_STICK_BADGE;
    if (layer == &layers->models) {
        return layers->modelsCarryPointer ? OVERLAY_SLOT_MODELS_POINTER : OVERLAY_SLOT_MODELS;
    }
    if (layer == &layers->cogMark[COG_OPTION_COUNT]) return OVERLAY_SLOT_COG_HOVER;
    if (layer == &layers->cogButton) return OVERLAY_SLOT_COG_BUTTON;
    if (layer == &layers->cogClock) return OVERLAY_SLOT_COG_CLOCK;
    if (layer == &layers->danmakuShadowQuad || layer == &layers->danmakuShadowCyl) {
        return OVERLAY_SLOT_DANMAKU_SHADOW;
    }
    if (layer == &layers->danmakuQuad[0] || layer == &layers->danmakuQuad[1]
            || layer == &layers->danmakuCyl[0] || layer == &layers->danmakuCyl[1]
            || layer == &layers->danmakuSurroundProj) {
        return OVERLAY_SLOT_DANMAKU;
    }
    if (layer == &layers->subtitleQuad || layer == &layers->subtitleCyl) {
        return OVERLAY_SLOT_SUBTITLE;
    }
    if (layer == &layers->immersiveDim) return OVERLAY_SLOT_IMMERSIVE_DIM;
    if (layer == &layers->extraOutlineQuad || layer == &layers->extraOutlineCyl) {
        return OVERLAY_SLOT_EXTRA_OUTLINE;
    }
    if ((const char*)layer >= (const char*)&layers->extraVideo[0]
            && (const char*)layer < (const char*)&layers->extraVideo[XR_MAX_EXTRA_SCREENS]) {
        return OVERLAY_SLOT_EXTRA_SCREEN;
    }
    if ((const char*)layer >= (const char*)&layers->extraCylinder[0]
            && (const char*)layer < (const char*)&layers->extraCylinder[XR_MAX_EXTRA_SCREENS]) {
        return OVERLAY_SLOT_EXTRA_SCREEN;
    }
    return OVERLAY_SLOT_OTHER;
}

// Closes the frame's list up over the layers keep[] leaves out, in order
static void keepLayers(FrameLayers* layers, const int* keep) {
    uint32_t dst = 0;
    for (uint32_t i = 0; i < layers->count; i++) {
        if (keep[i]) {
            layers->order[dst] = layers->order[i];
            layers->slotKind[dst] = layers->slotKind[i];
            layers->slotPriority[dst] = layers->slotPriority[i];
            dst++;
        }
    }
    layers->count = dst;
}

// Adds a layer to the frame with an optional drop-ladder priority (lower = kept longer;
// -1 for non-prioritized layers). One past the array would be a smashed stack, so a
// frame that gets there drops the layer and says so once.
static void pushLayerWithPriority(XrCtx* ctx, FrameLayers* layers, const void* layer,
                                  int priority) {
    if (layers->count >= FRAME_MAX_LAYERS) {
        if (!ctx->layerDropWarned) {
            ctx->layerDropWarned = 1;
            LOGE("frame needs more than %d composition layers, dropping the rest",
                 FRAME_MAX_LAYERS);
        }
        return;
    }
    uint32_t idx = layers->count++;
    layers->order[idx] = (const XrCompositionLayerBaseHeader*)layer;
    layers->slotKind[idx] = classifyLayerSlot(layers, layer);
    layers->slotPriority[idx] = priority;
}

static void pushLayer(XrCtx* ctx, FrameLayers* layers, const void* layer) {
    pushLayerWithPriority(ctx, layers, layer, -1);
}

// A quad in the given space showing a texW x texH rect of one swapchain
// image, from texX, texY
static void quadLayerRect(XrCompositionLayerQuad* quad, const void* next,
                          XrCompositionLayerFlags flags, XrSwapchain chain, int texX, int texY,
                          int texW, int texH, XrSpace space, XrPosef pose, float width,
                          float height) {
    memset(quad, 0, sizeof(*quad));
    quad->type = XR_TYPE_COMPOSITION_LAYER_QUAD;
    quad->next = next;
    quad->layerFlags = flags;
    quad->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    quad->subImage.swapchain = chain;
    quad->subImage.imageRect.offset.x = texX;
    quad->subImage.imageRect.offset.y = texY;
    quad->subImage.imageRect.extent.width = texW;
    quad->subImage.imageRect.extent.height = texH;
    quad->subImage.imageArrayIndex = 0;
    quad->space = space;
    quad->pose = pose;
    quad->size.width = width;
    quad->size.height = height;
}

// A quad in the given space showing the whole of one swapchain image
static void quadLayer(XrCompositionLayerQuad* quad, const void* next,
                      XrCompositionLayerFlags flags, XrSwapchain chain, int texW, int texH,
                      XrSpace space, XrPosef pose, float width, float height) {
    quadLayerRect(quad, next, flags, chain, 0, 0, texW, texH, space, pose, width, height);
}

// The pose a local offset from a base pose lands at, facing the same way
static XrPosef poseOffset(XrPosef base, Vec3 local) {
    Vec3 offset = quatRotate(base.orientation, local);
    XrPosef pose;
    pose.orientation = base.orientation;
    pose.position.x = base.position.x + offset.x;
    pose.position.y = base.position.y + offset.y;
    pose.position.z = base.position.z + offset.z;
    return pose;
}

// A line of warp timings every STATS_LOG_INTERVAL_FRAMES frames, then the counters start over
static void logWarpStats(XrCtx* ctx) {
    if (ctx->statFrames == STATS_LOG_INTERVAL_FRAMES) {
        // The room is timed separately, so it is reported separately: kept
        // of harvested, since only a fraction of its queries come back with
        // anything usable in them. Nothing is said when it is not on.
        char roomLine[128];
        roomLine[0] = '\0';
        if (ctx->roomGpuSamples > 0) {
            snprintf(roomLine, sizeof(roomLine), ", room avg %.2f ms (%ld of %ld)",
                     ctx->roomGpuTotalNs / (double)ctx->roomGpuSamples / 1e6,
                     ctx->roomGpuSamples, ctx->roomGpuSamples + ctx->roomGpuDropped);
        }
        else if (ctx->roomGpuDropped > 0) {
            snprintf(roomLine, sizeof(roomLine), ", room timer starved (%ld dropped)",
                     ctx->roomGpuDropped);
        }
        // The controller models' pass the same way, once a display frame
        // while one shows
        if (ctx->modelGpuSamples > 0) {
            size_t used = strlen(roomLine);
            snprintf(roomLine + used, sizeof(roomLine) - used,
                     ", models avg %.2f ms (%ld of %ld)",
                     ctx->modelGpuTotalNs / (double)ctx->modelGpuSamples / 1e6,
                     ctx->modelGpuSamples, ctx->modelGpuSamples + ctx->modelGpuDropped);
        }
        char cubicLine[96];
        cubicLine[0] = '\0';
        if (ctx->gpuCubicOnSamples > 0 && ctx->gpuCubicOffSamples > 0) {
            snprintf(cubicLine, sizeof(cubicLine), ", cubic on %.2f ms (%ld) / off %.2f ms (%ld)",
                     ctx->gpuCubicOnTotalNs / (double)ctx->gpuCubicOnSamples / 1e6,
                     ctx->gpuCubicOnSamples,
                     ctx->gpuCubicOffTotalNs / (double)ctx->gpuCubicOffSamples / 1e6,
                     ctx->gpuCubicOffSamples);
        }
        else if (ctx->gpuCubicOnSamples > 0) {
            snprintf(cubicLine, sizeof(cubicLine), ", cubic on %.2f ms (%ld)",
                     ctx->gpuCubicOnTotalNs / (double)ctx->gpuCubicOnSamples / 1e6,
                     ctx->gpuCubicOnSamples);
        }
        else if (ctx->gpuCubicOffSamples > 0) {
            snprintf(cubicLine, sizeof(cubicLine), ", cubic off %.2f ms (%ld)",
                     ctx->gpuCubicOffTotalNs / (double)ctx->gpuCubicOffSamples / 1e6,
                     ctx->gpuCubicOffSamples);
        }
        char contourLine[192];
        contourLine[0] = '\0';
        {
            size_t pos = 0;
            size_t cap = sizeof(contourLine);
            int n = 0;
            if (ctx->gpuJbuBoxSamples[1] > 0 && ctx->gpuJbuBoxSamples[0] > 0) {
                n = snprintf(contourLine + pos, cap - pos,
                             ", jbubox 1 %.2f ms (%ld) / 0 %.2f ms (%ld)",
                             ctx->gpuJbuBoxNs[1] / (double)ctx->gpuJbuBoxSamples[1] / 1e6,
                             ctx->gpuJbuBoxSamples[1],
                             ctx->gpuJbuBoxNs[0] / (double)ctx->gpuJbuBoxSamples[0] / 1e6,
                             ctx->gpuJbuBoxSamples[0]);
            }
            else {
                int jbVal = ctx->gpuJbuBoxSamples[1] > 0 ? 1
                          : (ctx->gpuJbuBoxSamples[0] > 0 ? 0 : ctx->depthJbuBox);
                n = snprintf(contourLine + pos, cap - pos, ", jbubox=%d", jbVal);
            }
            if (n > 0) {
                pos += ((size_t)n < cap - pos) ? (size_t)n : (cap - pos - 1);
            }
            int dcModes = (ctx->gpuDepthCubicSamples[0] > 0 ? 1 : 0)
                        + (ctx->gpuDepthCubicSamples[1] > 0 ? 1 : 0)
                        + (ctx->gpuDepthCubicSamples[2] > 0 ? 1 : 0);
            if (dcModes > 1 && pos + 1 < cap) {
                n = snprintf(contourLine + pos, cap - pos, ", depthcubic");
                if (n > 0) {
                    pos += ((size_t)n < cap - pos) ? (size_t)n : (cap - pos - 1);
                }
                int first = 1;
                for (int m = 0; m <= 2 && pos + 1 < cap; m++) {
                    if (ctx->gpuDepthCubicSamples[m] > 0) {
                        n = snprintf(contourLine + pos, cap - pos,
                                     "%s %d %.2f ms (%ld)",
                                     first ? "" : " /", m,
                                     ctx->gpuDepthCubicNs[m] / (double)ctx->gpuDepthCubicSamples[m] / 1e6,
                                     ctx->gpuDepthCubicSamples[m]);
                        if (n > 0) {
                            pos += ((size_t)n < cap - pos) ? (size_t)n : (cap - pos - 1);
                        }
                        first = 0;
                    }
                }
            }
            else if (pos + 1 < cap) {
                int dcVal = depthWarpDepthCubicEffective(ctx->depthCubicOverride, ctx->videoWidth);
                for (int m = 0; m <= 2; m++) {
                    if (ctx->gpuDepthCubicSamples[m] > 0) {
                        dcVal = m;
                        break;
                    }
                }
                snprintf(contourLine + pos, cap - pos, " depthcubic=%d", dcVal);
            }
        }
        // Submit is the wall clock around the draw calls, which is only
        // how long the driver took to queue them. GPU is the real cost.
        if (ctx->gpuSamples > 0) {
            LOGI("XR warp: %ld frames, GPU avg %.2f ms, GPU max %.2f ms, submit avg %.2f ms, dropped %ld%s%s%s",
                 ctx->statFrames, ctx->gpuTotalNs / (double)ctx->gpuSamples / 1e6,
                 ctx->gpuMaxNs / 1e6,
                 ctx->statTotalNs / (double)ctx->statFrames / 1e6,
                 ctx->gpuDropped, cubicLine, contourLine, roomLine);
        }
        else {
            // The raw value says which way the driver failed: zeros and
            // wrapped negatives are different diseases
            LOGI("XR warp: %ld frames, submit avg %.2f ms, max %.2f ms (no GPU timer, dropped %ld, last raw %llu)%s%s",
                 ctx->statFrames, ctx->statTotalNs / (double)ctx->statFrames / 1e6,
                 ctx->statMaxNs / 1e6, ctx->gpuDropped,
                 (unsigned long long)ctx->gpuLastDroppedNs, contourLine, roomLine);
        }
        ctx->statFrames = 0;
        ctx->statTotalNs = 0;
        ctx->statMaxNs = 0;
        ctx->gpuTotalNs = 0;
        ctx->gpuMaxNs = 0;
        ctx->gpuSamples = 0;
        ctx->gpuCubicOnTotalNs = 0;
        ctx->gpuCubicOnSamples = 0;
        ctx->gpuCubicOffTotalNs = 0;
        ctx->gpuCubicOffSamples = 0;
        for (int i = 0; i < 2; i++) {
            ctx->gpuJbuBoxNs[i] = 0;
            ctx->gpuJbuBoxSamples[i] = 0;
        }
        for (int i = 0; i < 3; i++) {
            ctx->gpuDepthCubicNs[i] = 0;
            ctx->gpuDepthCubicSamples[i] = 0;
        }
        ctx->gpuDropped = 0;
        ctx->roomGpuTotalNs = 0;
        ctx->roomGpuSamples = 0;
        ctx->roomGpuDropped = 0;
        ctx->modelGpuTotalNs = 0;
        ctx->modelGpuSamples = 0;
        ctx->modelGpuDropped = 0;
    }
}

// Compositor sharpening and supersampling, both done in its sampling pass, so
// neither costs the app anything. Supersampling is the compositor filtering
// harder where a layer is drawn smaller than its texture, which a 4K picture
// on a headset usually is. The extension allows one bit of each in the same
// word. One struct serves every layer that wants it, and NULL when both are
// off or the runtime lacks the extension leaves every chain untouched.
static void setLayerSettings(XrCtx* ctx, FrameLayers* layers) {
    // Said whenever either moves, so a session log shows which half of an
    // A/B each stretch was, and once at the start
    int logged = ((ctx->sharpenMode * 3 + ctx->supersampleMode) * 4 + ctx->layerSamplingMode) + 1;
    if (logged != ctx->layerFlagsLogged) {
        ctx->layerFlagsLogged = logged;
        LOGEV("layer flags: sharpen %d supersample %d sampling %s%s", ctx->sharpenMode,
              ctx->supersampleMode, depthLayerSamplingName(ctx->layerSamplingMode),
              ctx->layerSettingsSupported ? "" : " (not offered, ignored)");
    }
    layers->settingsChain = NULL;
    layers->videoSettingsChain = NULL;
    if (!ctx->layerSettingsSupported) {
        return;
    }
    XrCompositionLayerSettingsFlagsFB flags = 0;
    if (ctx->sharpenMode == 1) {
        flags |= XR_COMPOSITION_LAYER_SETTINGS_NORMAL_SHARPENING_BIT_FB;
    }
    else if (ctx->sharpenMode == 2) {
        flags |= XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SHARPENING_BIT_FB;
    }
    if (ctx->supersampleMode == 1) {
        flags |= XR_COMPOSITION_LAYER_SETTINGS_NORMAL_SUPER_SAMPLING_BIT_FB;
    }
    else if (ctx->supersampleMode == 2) {
        flags |= XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SUPER_SAMPLING_BIT_FB;
    }
    if (flags != 0) {
        memset(&layers->settings, 0, sizeof(layers->settings));
        layers->settings.type = XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB;
        layers->settings.layerFlags = flags;
        layers->settingsChain = &layers->settings;
    }

    // S5: debug.dreama.layer.sampling applies to the video layer only.
    if (ctx->layerSamplingMode == LAYER_SAMPLING_AUTO) {
        layers->videoSettingsChain = layers->settingsChain;
    }
    else if (ctx->layerSamplingMode == LAYER_SAMPLING_NONE) {
        layers->videoSettingsChain = NULL;
    }
    else {
        XrCompositionLayerSettingsFlagsFB vFlags = 0;
        if (ctx->layerSamplingMode == LAYER_SAMPLING_SUPER) {
            vFlags = XR_COMPOSITION_LAYER_SETTINGS_NORMAL_SUPER_SAMPLING_BIT_FB;
        }
        else if (ctx->layerSamplingMode == LAYER_SAMPLING_SHARP) {
            vFlags = ctx->sharpenMode == 1
                    ? XR_COMPOSITION_LAYER_SETTINGS_NORMAL_SHARPENING_BIT_FB
                    : XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SHARPENING_BIT_FB;
        }
        if (vFlags != 0) {
            memset(&layers->videoSettings, 0, sizeof(layers->videoSettings));
            layers->videoSettings.type = XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB;
            layers->videoSettings.layerFlags = vFlags;
            layers->videoSettingsChain = &layers->videoSettings;
        }
    }
}

// The 3d room, drawn per eye into its projection layer. When a passthrough
// window is active in a room, the cutout was blended directly into roomSwapchain
// and the layer is submitted with source alpha blending.
static void addRoomLayer(XrCtx* ctx, const FrameView* view, FrameLayers* layers,
                         int* outRoomCutAdded) {
    if (outRoomCutAdded != NULL) {
        *outRoomCutAdded = 0;
    }
    if (overlayShowRoomLayer(view->roomOn, ctx->roomRendered, ctx->roomViewsValid, ctx->passthrough)
            && ctx->roomSwapchain != XR_NULL_HANDLE) {
        int useAlpha = ((ptWinShowsCutout(ctx) || ptWinShowsOutline(ctx)
                         || ptWinHeadFadeActive(ctx))
                        && ctx->ptWinRoomHasCut) ? 1 : 0;
        XrCompositionLayerProjection* room = &layers->room;
        memset(room, 0, sizeof(*room));
        memset(layers->roomViews, 0, sizeof(layers->roomViews));
        room->type = XR_TYPE_COMPOSITION_LAYER_PROJECTION;
        room->layerFlags = useAlpha
                ? XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT : 0;
        // World locked, even when the screen is head locked, or the room would
        // swing about with the viewer
        room->space = ctx->localSpace;
        room->viewCount = ROOM_EYES;
        room->views = layers->roomViews;
        for (int eye = 0; eye < ROOM_EYES; eye++) {
            XrCompositionLayerProjectionView* projView = &layers->roomViews[eye];
            projView->type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
            // The poses the image was actually drawn from, so the compositor
            // reprojects it rather than being told a pose it does not match
            projView->pose = ctx->roomViews[eye].pose;
            projView->fov = ctx->roomViews[eye].fov;
            projView->subImage.swapchain = ctx->roomSwapchain;
            projView->subImage.imageRect.offset.x = eye * ctx->roomEyeWidth;
            projView->subImage.imageRect.offset.y = 0;
            projView->subImage.imageRect.extent.width = ctx->roomEyeWidth;
            projView->subImage.imageRect.extent.height = ctx->roomEyeHeight;
            projView->subImage.imageArrayIndex = 0;
        }
        uint32_t before = layers->count;
        pushLayer(ctx, layers, room);
        if (useAlpha && layers->count > before && outRoomCutAdded != NULL) {
            *outRoomCutAdded = 1;
        }
    }
}

// Dedicated lightweight half-res no-depth backdrop layer for passthrough window
// in Void, Dim, or Full-Passthrough-Edit (M1b). Never touches roomSwapchain.
static void addPtBackdropLayer(XrCtx* ctx, FrameLayers* layers, int* outBackdropAdded) {
    if (outBackdropAdded != NULL) {
        *outBackdropAdded = 0;
    }
    if (!ctx->shouldRender
            || !ptWinUsesBackdropSwapchain(ctx)
            || !ctx->ptBackdropRendered || !ctx->ptBackdropViewsValid
            || ctx->ptBackdropSwapchain == XR_NULL_HANDLE) {
        return;
    }
    XrCompositionLayerProjection* bd = &layers->ptBackdrop;
    memset(bd, 0, sizeof(*bd));
    memset(layers->ptBackdropViews, 0, sizeof(layers->ptBackdropViews));
    bd->type = XR_TYPE_COMPOSITION_LAYER_PROJECTION;
    bd->layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    bd->space = ctx->localSpace;
    bd->viewCount = ROOM_EYES;
    bd->views = layers->ptBackdropViews;
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        XrCompositionLayerProjectionView* pv = &layers->ptBackdropViews[eye];
        pv->type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
        pv->pose = ctx->ptBackdropViews[eye].pose;
        pv->fov = ctx->ptBackdropViews[eye].fov;
        pv->subImage.swapchain = ctx->ptBackdropSwapchain;
        pv->subImage.imageRect.offset.x = eye * ctx->ptBackdropEyeW;
        pv->subImage.imageRect.offset.y = 0;
        pv->subImage.imageRect.extent.width = ctx->ptBackdropEyeW;
        pv->subImage.imageRect.extent.height = ctx->ptBackdropEyeH;
        pv->subImage.imageArrayIndex = 0;
    }
    uint32_t before = layers->count;
    pushLayer(ctx, layers, bd);
    if (layers->count > before && outBackdropAdded != NULL) {
        *outBackdropAdded = 1;
    }
}

// Part C / R3: Lightweight floor-reference quad layers (1 m world-locked floor grid +
// under-screen line & contact glow), submitted ONLY in non-room local playback while adjusting
// (+ 600 ms hold + 250 ms fade) from the dedicated static 1024x1280 swapchain (zero full-eye
// render pass, zero depth buffer). Floor always stays world-fixed in ctx->localSpace even when
// the screen is head-locked.
static void addGroundRefLayer(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    if (!overlayShowGroundRefLayer(ctx->sessionKind, view->roomOn, ctx->groundRefOut.visible,
                                   ctx->groundArtReady,
                                   ctx->groundSwapchain != XR_NULL_HANDLE)) {
        return;
    }
    XrPosef headWorld = ctx->headWorldPoseValid ? ctx->headWorldPose : (XrPosef){
        { 0.0f, 0.0f, 0.0f, 1.0f },
        { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z }
    };
    Vec3 viewerWorld = { headWorld.position.x, headWorld.position.y, headWorld.position.z };
    int hasStageFloor = 0;
    float stageFloorY = 0.0f;
    if (ctx->stageSpace != XR_NULL_HANDLE) {
        XrSpaceLocation loc = { XR_TYPE_SPACE_LOCATION };
        if (XR_SUCCEEDED(xrLocateSpace(ctx->stageSpace, ctx->localSpace,
                                       ctx->predictedDisplayTime, &loc))
                && (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0) {
            float y = loc.pose.position.y;
            if (y < viewerWorld.y - 0.30f && y > viewerWorld.y - 3.00f) {
                hasStageFloor = 1;
                stageFloorY = y;
            }
        }
    }
    float floorY = screenComputeGroundFloorY(hasStageFloor, stageFloorY, viewerWorld.y);
    XrPosef groundPose = view->screenPose;
    float groundW = view->screenWidth;
    float groundH = view->screenHeight;
    float groundR = ctx->screenRadius;
    int groundCurved = view->screenCurved;
    if (ctx->sessionKind == SESSION_KIND_DREAMA_HOST && ctx->activeScreenId > 0) {
        for (int i = 0; i < view->extraCount; i++) {
            if (view->extraPlacements[i].screenIndex == ctx->activeScreenId) {
                groundPose = view->extraPlacements[i].pose;
                groundW = view->extraPlacements[i].width;
                groundH = view->extraPlacements[i].height;
                groundR = view->extraPlacements[i].radius;
                groundCurved = view->extraPlacements[i].curved;
                break;
            }
        }
    }
    ScreenGroundQuads gq;
    screenComputeGroundQuads(&ctx->groundCache,
                             groundPose, view->headLocked, headWorld,
                             groundW, groundH,
                             groundR, groundCurved,
                             viewerWorld, floorY, &gq);

    float alpha = ctx->groundRefOut.alpha;
    if (ctx->groundRefOut.showGrid) {
        const void* gridNext = fadeNext(ctx, layers, FADE_SLOT_GROUND_GRID, 0, alpha);
        quadLayerRect(&layers->groundGrid, gridNext,
                      XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                      ctx->groundSwapchain, 0, 0, GROUND_GRID_TEX, GROUND_GRID_TEX,
                      ctx->localSpace, gq.gridPose, gq.gridSizeM, gq.gridSizeM);
        pushLayer(ctx, layers, &layers->groundGrid);
    }
    if (ctx->groundRefOut.showLineAndGlow) {
        float contactAlpha = alpha * gq.contactAlphaScale;
        const void* glowNext = fadeNext(ctx, layers, FADE_SLOT_GROUND_GLOW, 0, contactAlpha);
        quadLayerRect(&layers->groundContact, glowNext,
                      XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                      ctx->groundSwapchain, 0, GROUND_GRID_TEX,
                      GROUND_CONTACT_TEX_W, GROUND_CONTACT_TEX_H,
                      ctx->localSpace, gq.contactPose, gq.contactWidthM, gq.contactDepthM);
        pushLayer(ctx, layers, &layers->groundContact);
    }
}

// depth3d G2: passthrough dimmer ("调暗" environment), mutually exclusive with
// the 3D room layer and gated on palette sessions so Moonlight streaming is unaffected.
static void addDimmerLayer(XrCtx* ctx, const FrameView* view, FrameLayers* layers,
                           int ptBackdropAdded) {
    // When the dedicated passthrough-window backdrop layer was actually submitted
    // in Dim mode, it already draws the dimmed backdrop with the world-space cut.
    // Otherwise (e.g. feature off or backdrop creation failed), fall back cleanly.
    if (ptBackdropAdded) {
        return;
    }
    if (paletteShowDimmerLayer(sessionHasPalette(ctx), view->roomOn, ctx->passthrough,
                               ctx->passthroughDim, ctx->dimmerArtReady)
            && ctx->dimmerSwapchain != XR_NULL_HANDLE) {
        XrPosef pose;
        memset(&pose, 0, sizeof(pose));
        pose.orientation.w = 1.0f;
        pose.position.z = -1.5f;
        quadLayer(&layers->dimmer, NULL, XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                  ctx->dimmerSwapchain, DIMMER_TEX, DIMMER_TEX, ctx->viewSpace, pose,
                  6.0f, 6.0f);
        pushLayer(ctx, layers, &layers->dimmer);
    }
}

// depth3d G2/G5b: single-quad VR Quick Palette layer (1024x768 -> 20x15 cm, 0.96->1.0 fade-in scale).
static void addPaletteLayer(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    if (!paletteShowLayer(sessionHasPalette(ctx), ctx->palettePose.visible,
                          ctx->paletteArtReady, ctx->palettePose.alpha)
            || ctx->paletteSwapchain == XR_NULL_HANDLE) {
        return;
    }
    float s = ctx->palettePose.scale > 0.5f ? ctx->palettePose.scale : 1.0f;
    float palW = paletteWidthM(&ctx->palette);
    float palH = paletteHeightM(&ctx->palette);
    const void* next = fadeNext(ctx, layers, FADE_SLOT_PALETTE, 1, ctx->palettePose.alpha);
    quadLayer(&layers->palette, next, XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
              ctx->paletteSwapchain, PALETTE_TEX_W, PALETTE_TEX_H, view->space,
              ctx->palettePose.pose, palW * s, palH * s);
    pushLayer(ctx, layers, &layers->palette);
}

// The transport dock strip over the palette's top edge (both flat and immersive
// local playback), in its plane, as wide as it and DOCK_TEX_H of its texels tall,
// so a point on it is the palette's own px and a py above 0 (paletteFaceVMin). It
// fades and grows with the palette, whose colour scale it shares.
static void addDockLayer(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    if (!paletteDockShown(ctx)) {
        return;
    }
    float s = ctx->palettePose.scale > 0.5f ? ctx->palettePose.scale : 1.0f;
    float palW = paletteWidthM(&ctx->palette) * s;
    float palH = paletteHeightM(&ctx->palette) * s;
    float dockH = paletteDockHeightM(&ctx->palette) * s;
    Vec3 up = { 0.0f, 0.5f * (palH + dockH), 0.0f };
    const void* next = fadeNext(ctx, layers, FADE_SLOT_PALETTE, 1, ctx->palettePose.alpha);
    quadLayer(&layers->dock, next, XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
              ctx->dockSwapchain, DOCK_TEX_W, DOCK_TEX_H, view->space,
              poseOffset(ctx->palettePose.pose, up), palW, dockH);
    pushLayer(ctx, layers, &layers->dock);
}

// G1: Controller-attached stick badge (9 cm round disc, 256x256, palette sessions only).
static void addStickBadgeLayer(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    if (!overlayShowStickBadgeLayer(ctx->sessionKind, ctx->stickBadgeVisible,
                                    ctx->stickBadgeArtReady, ctx->stickBadgeAlpha,
                                    ctx->stickBadgeSwapchain != XR_NULL_HANDLE)) {
        return;
    }
    const void* next = fadeNext(ctx, layers, FADE_SLOT_STICK_BADGE, 1, ctx->stickBadgeAlpha);
    quadLayer(&layers->stickBadge, next, XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
              ctx->stickBadgeSwapchain, STICK_BADGE_TEX_SIZE, STICK_BADGE_TEX_SIZE,
              view->space, ctx->stickBadgePose, STICK_BADGE_DIAMETER_M, STICK_BADGE_DIAMETER_M);
    pushLayer(ctx, layers, &layers->stickBadge);
}

// The ambilight glow behind the picture
static void addGlowLayer(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    // The glow, over the environment and under the picture. Deliberately not
    // sharpened: being soft is the whole of the effect.
    int glowOn;
    float glowLevel;
    ambiEffective(ctx, &glowOn, &glowLevel);
    if (glowOn && ctx->glowRendered && ctx->everRendered && ctx->shouldRender) {
        // A curved picture's sides come round toward the viewer and would
        // cover a flat glow's, leaving it only above and below, so the glow
        // curves with it: the same axis, a little inside the same radius,
        // around the picture as drawn
        // How proud of it is the viewer's distance's business: a near picture's
        // glow comes in toward it (glowProudM)
        float viewDist = ctx->screenPlacedDistM >= 0.25f
                ? ctx->screenPlacedDistM : overlayViewerDistM(view->screenPose, view->headLocked,
                                                              view->roomOn, (Vec3){ ctx->headPos.x,
                                                              ctx->headPos.y, ctx->headPos.z });
        float proud = glowProudM(viewDist);
        GlowCylinder shape;
        float fit = cylinderFit(view->screenWidth, ctx->screenRadius);
        if (view->screenCurved
                && glowCylinderForProud(view->screenWidth * fit, view->screenHeight * fit,
                                        ctx->screenRadius, proud, &shape)) {
            XrCompositionLayerCylinderKHR* cyl = &layers->glowCylinder;
            memset(cyl, 0, sizeof(*cyl));
            cyl->type = XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR;
            cyl->layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            cyl->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            cyl->subImage.swapchain = ctx->glowSwapchain;
            cyl->subImage.imageRect.offset.x = shape.rectX;
            cyl->subImage.imageRect.offset.y = 0;
            cyl->subImage.imageRect.extent.width = shape.rectWidth;
            cyl->subImage.imageRect.extent.height = GLOW_TEX;
            cyl->subImage.imageArrayIndex = 0;
            cyl->space = view->space;
            Vec3 axisLocal = { 0.0f, 0.0f, ctx->screenRadius };
            cyl->pose = poseOffset(view->screenPose, axisLocal);
            cyl->radius = shape.radius;
            cyl->centralAngle = shape.centralAngle;
            cyl->aspectRatio = shape.aspectRatio;
            pushLayer(ctx, layers, cyl);
            return;
        }
        // Local +z is toward the viewer, the side the cylinder puts its axis,
        // so this sits just proud of the picture. The layer order is what
        // keeps it under the picture, not the depth.
        Vec3 proudLocal = { 0.0f, 0.0f, proud };
        quadLayer(&layers->glow, NULL, XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                  ctx->glowSwapchain, GLOW_TEX, GLOW_TEX, view->space,
                  poseOffset(view->screenPose, proudLocal),
                  view->screenWidth * GLOW_SCALE, view->screenHeight * GLOW_SCALE);
        pushLayer(ctx, layers, &layers->glow);
    }
}

// The picture, one layer per eye, on a cylinder when it is curved. With the 3D
// switched off the left half alone is drawn, flat, and goes to both eyes as
// one layer. What was last drawn decides, not the switch, so a press that
// lands between two frames never shows an eye the draw has not caught up with.
static void addVideoLayers(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    // Guard against submitting a freshly upgraded swapchain whose first acquire failed
    if (!ctx->swapchainHasFrame) {
        return;
    }
    int viewCount = view->stereo && ctx->drawnEyes == 2 ? 2 : 1;
    for (int eye = 0; eye < viewCount; eye++) {
        XrSwapchainSubImage subImage;
        subImage.swapchain = ctx->swapchain;
        // The swap toggle reroutes which half each eye sees. Any stereo
        // inversion bug found later is then depth or warp, not routing
        int half = viewCount == 2 && view->eyeSwap ? (1 - eye) : eye;
        int x = view->stereo ? half * ctx->chainEyeW : 0;
        int w = ctx->chainEyeW;
        // Both eyes share one chain, side by side, and the compositor's filter
        // reads a texel past the rectangle it is given, which at the seam is
        // the other eye's picture. Both ends come in by a texel, so the two
        // eyes lose the same columns and the crop brings no disparity with it.
        // The flat picture keeps the same crop, so switching moves nothing.
        if (view->stereo && ctx->seamInset && w > 2 * SEAM_INSET_TEXELS) {
            x += SEAM_INSET_TEXELS;
            w -= 2 * SEAM_INSET_TEXELS;
        }
        subImage.imageRect.offset.x = x;
        subImage.imageRect.offset.y = 0;
        subImage.imageRect.extent.width = w;
        subImage.imageRect.extent.height = ctx->chainEyeH;
        subImage.imageArrayIndex = 0;

        XrEyeVisibility visibility = viewCount == 1 ? XR_EYE_VISIBILITY_BOTH :
                (eye == 0 ? XR_EYE_VISIBILITY_LEFT : XR_EYE_VISIBILITY_RIGHT);

        if (view->curve > SCREEN_CURVE_EPS && ctx->cylinderSupported) {
            XrCompositionLayerCylinderKHR* cyl = &layers->cylinder[eye];
            memset(cyl, 0, sizeof(*cyl));
            cyl->type = XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR;
            cyl->next = layers->videoSettingsChain;
            // Radius runs from 4x distance (slightly curved) down to the
            // distance itself (wrapped around the viewer) as curvature rises
            float radius = ctx->screenRadius;
            cyl->eyeVisibility = visibility;
            cyl->subImage = subImage;
            cyl->space = view->space;
            // The layer pose is the axis, which sits a radius behind the
            // surface the placement tracks
            Vec3 axisLocal = { 0.0f, 0.0f, radius };
            cyl->pose = poseOffset(view->screenPose, axisLocal);
            cyl->radius = radius;
            // Under a full turn, or the runtime can refuse the frame. The
            // aspect ratio holds, so a picture that would wrap further comes
            // out smaller rather than squashed.
            cyl->centralAngle = cylinderAngle(view->screenWidth, radius);
            cyl->aspectRatio = 1.0f / view->aspect;
            int clamped = cyl->centralAngle < view->screenWidth / radius;
            if (eye == 0 && clamped != ctx->cylinderClampSaid) {
                ctx->cylinderClampSaid = clamped;
                LOGI("screen cylinder %.2f rad, %s %.2f rad at %.0f percent size",
                     view->screenWidth / radius, clamped ? "held to" : "back to",
                     cyl->centralAngle, 100.0f * cylinderFit(view->screenWidth, radius));
            }
            pushLayer(ctx, layers, cyl);
        }
        else {
            XrCompositionLayerQuad* quad = &layers->video[eye];
            quadLayer(quad, layers->videoSettingsChain, 0, ctx->swapchain, ctx->chainEyeW,
                      ctx->chainEyeH, view->space, view->screenPose, view->screenWidth,
                      view->screenHeight);
            quad->eyeVisibility = visibility;
            quad->subImage = subImage;
            pushLayer(ctx, layers, quad);
        }
    }
}

// Computes the frame's Dreama Host extra virtual screen placements (canonical
// auto arc + world-locked placed overrides) once per frame so ground-ref,
// video layers, and handle layers all share the exact same geometry.
static void computeFrameExtraPlacements(XrCtx* ctx, FrameView* view) {
    view->extraCount = 0;
    if (ctx->sessionKind != SESSION_KIND_DREAMA_HOST) {
        return;
    }
    XrMultiScreenDesc descs[XR_MAX_EXTRA_SCREENS];
    int slotByScreen[256];
    for (int i = 0; i < 256; i++) {
        slotByScreen[i] = -1;
    }
    int n = 0;
    for (int i = 0; i < XR_MAX_EXTRA_SCREENS; i++) {
        if (ctx->extraScreens[i].active && ctx->extraScreens[i].screenIndex > 0
                && ctx->extraScreens[i].screenIndex < 256
                && ctx->extraScreens[i].width > 0 && ctx->extraScreens[i].height > 0) {
            int sIdx = ctx->extraScreens[i].screenIndex;
            descs[n].screenIndex = sIdx;
            descs[n].aspect = (float)ctx->extraScreens[i].width
                    / (float)ctx->extraScreens[i].height;
            slotByScreen[sIdx] = i;
            n++;
        }
    }
    if (n <= 0) {
        return;
    }

    float arcR = view->placedDistM >= 0.5f
            ? view->placedDistM : screenPlacedDistanceFromOrigin(view->screenPose);
    if (arcR < 0.5f) {
        arcR = 3.0f;
    }
    int curved = (view->curve > SCREEN_CURVE_EPS && ctx->cylinderSupported) ? 1 : 0;
    Vec3 viewerPos = view->headLocked
            ? (Vec3){ 0.0f, 0.0f, 0.0f }
            : (Vec3){ ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
    int placed = xrMultiScreenComputeLayoutWithOverrides(
            view->screenPose, view->screenWidth, view->screenHeight,
            arcR, ctx->screenRadius, curved, view->curve, ctx->cylinderSupported,
            viewerPos, descs, n, &ctx->extraPlacements,
            view->extraPlacements, XR_MAX_EXTRA_SCREENS);
    if (placed <= 0) {
        return;
    }
    view->extraCount = placed;
    for (int i = 0; i < placed; i++) {
        int sIdx = view->extraPlacements[i].screenIndex;
        view->extraSlot[i] = (sIdx > 0 && sIdx < 256) ? slotByScreen[sIdx] : -1;
    }
}

// Submits primary + all Dreama Host extra virtual screens in strict back-to-front
// order by distance from the viewer so nearer screens always draw over farther
// ones (including primary relative to placed extras), while tagging each extra
// screen with its gaze-priority rank so overlayApplyLayerBudgetWithPriority trims
// screens farthest outside FOV first without breaking draw order.
static void addDreamaHostVideoLayers(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    if (ctx->sessionKind != SESSION_KIND_DREAMA_HOST || view->extraCount <= 0) {
        addVideoLayers(ctx, view, layers);
        return;
    }

    Vec3 headPos = view->headLocked
            ? (Vec3){ 0.0f, 0.0f, 0.0f }
            : (Vec3){ ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
    Vec3 headFwd = view->headLocked
            ? (Vec3){ 0.0f, 0.0f, -1.0f }
            : (ctx->headWorldOriValid
               ? quatRotate(ctx->headWorldOri, (Vec3){ 0.0f, 0.0f, -1.0f })
               : quatRotate(view->screenPose.orientation, (Vec3){ 0.0f, 0.0f, -1.0f }));

    XrMultiScreenDrawItem drawList[1 + XR_MAX_EXTRA_SCREENS];
    int drawCount = xrMultiScreenOrderBackToFront(
            headPos, headFwd, ctx->hoverScreenIndex, ctx->activeScreenId,
            view->screenPose, view->extraPlacements, view->extraCount,
            drawList, 1 + XR_MAX_EXTRA_SCREENS);

    int hoveredExtra = ctx->hoverScreenIndex > 0
            ? ctx->hoverScreenIndex
            : (ctx->barScreenShown > 0 ? ctx->barScreenShown : -1);
    int outlineScreen = (hoveredExtra > 0 && !view->roomOn
            && !ctx->screenAdjustActive)
            ? hoveredExtra : -1;
    int extraUsed = 0;

    for (int d = 0; d < drawCount; d++) {
        const XrMultiScreenDrawItem* item = &drawList[d];
        if (item->isPrimary) {
            addVideoLayers(ctx, view, layers);
            continue;
        }
        int pi = item->placementIndex;
        if (pi < 0 || pi >= view->extraCount || extraUsed >= XR_MAX_EXTRA_SCREENS) {
            continue;
        }
        const XrMultiScreenPlacement* p = &view->extraPlacements[pi];
        int slot = view->extraSlot[pi];
        if (slot < 0 || !ctx->extraScreens[slot].hasFrame
                || ctx->extraScreens[slot].swapchain == XR_NULL_HANDLE) {
            continue;
        }
        int sw = ctx->extraScreens[slot].width;
        int sh = ctx->extraScreens[slot].height;
        int layerIdx = extraUsed++;

        if (p->curved && p->radius > 0.05f) {
            XrCompositionLayerCylinderKHR* cyl = &layers->extraCylinder[layerIdx];
            memset(cyl, 0, sizeof(*cyl));
            cyl->type = XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR;
            cyl->next = layers->videoSettingsChain;
            cyl->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            cyl->subImage.swapchain = ctx->extraScreens[slot].swapchain;
            cyl->subImage.imageRect.offset.x = 0;
            cyl->subImage.imageRect.offset.y = 0;
            cyl->subImage.imageRect.extent.width = sw;
            cyl->subImage.imageRect.extent.height = sh;
            cyl->subImage.imageArrayIndex = 0;
            cyl->space = view->space;
            Vec3 axisLocal = { 0.0f, 0.0f, p->radius };
            cyl->pose = poseOffset(p->pose, axisLocal);
            cyl->radius = p->radius;
            cyl->centralAngle = cylinderAngle(p->width, p->radius);
            cyl->aspectRatio = p->width / p->height;
            pushLayerWithPriority(ctx, layers, cyl, item->gazePriority);
        }
        else {
            XrCompositionLayerQuad* quad = &layers->extraVideo[layerIdx];
            quadLayer(quad, layers->videoSettingsChain, 0,
                      ctx->extraScreens[slot].swapchain, sw, sh,
                      view->space, p->pose, p->width, p->height);
            quad->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            pushLayerWithPriority(ctx, layers, quad, item->gazePriority);
        }

        // Thin, subtle hover hairline right over the hovered secondary screen (Tile 0
        // of ctx->outlineSwapchain; drawn immediately after its screen so closer
        // overlapping screens still properly occlude it).
        if (p->screenIndex == outlineScreen && ctx->outlineReady
                && ctx->outlineSwapchain != XR_NULL_HANDLE) {
            float pad = p->height * 0.010f;
            float ow = p->width + 2.0f * pad;
            float oh = p->height + 2.0f * pad;
            if (p->curved && p->radius > 0.05f) {
                XrCompositionLayerCylinderKHR* oc = &layers->extraOutlineCyl;
                memset(oc, 0, sizeof(*oc));
                oc->type = XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR;
                oc->next = NULL;
                oc->layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
                oc->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                oc->subImage.swapchain = ctx->outlineSwapchain;
                oc->subImage.imageRect.offset.x = 0;
                oc->subImage.imageRect.offset.y = 0;
                oc->subImage.imageRect.extent.width = HOST_OUTLINE_TEX_W;
                oc->subImage.imageRect.extent.height = HOST_OUTLINE_TEX_H;
                oc->subImage.imageArrayIndex = 0;
                oc->space = view->space;
                Vec3 axisLocal = { 0.0f, 0.0f, p->radius };
                oc->pose = poseOffset(p->pose, axisLocal);
                oc->radius = p->radius > 0.01f ? p->radius - 0.004f : p->radius;
                oc->centralAngle = cylinderAngle(ow, oc->radius);
                oc->aspectRatio = ow / oh;
                pushLayer(ctx, layers, oc);
            }
            else {
                Vec3 proudLocal = { 0.0f, 0.0f, 0.004f };
                quadLayerRect(&layers->extraOutlineQuad, NULL,
                              XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                              ctx->outlineSwapchain, 0, 0,
                              HOST_OUTLINE_TEX_W, HOST_OUTLINE_TEX_H,
                              view->space, poseOffset(p->pose, proudLocal), ow, oh);
                layers->extraOutlineQuad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                pushLayer(ctx, layers, &layers->extraOutlineQuad);
            }
        }
    }
}

// The picture round the viewer, backmost and opaque, in place of the screen.
// No sampling settings chained on: the layer is new to the runtimes this runs
// on, and one that turned the chain down would cost the sphere for nothing.
static void addImmersiveLayers(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    if (ctx->imm.path == IMMERSIVE_PATH_MESH) {
        if (immersiveProjectionLayer(ctx, &layers->immersiveProj, layers->immersiveViews)) {
            pushLayer(ctx, layers, &layers->immersiveProj);
        }
        return;
    }
    int n = immersiveEquirectLayers(ctx, view->eyeSwap, layers->immersiveEquirect);
    for (int i = 0; i < n; i++) {
        pushLayer(ctx, layers, &layers->immersiveEquirect[i]);
    }
}

_Static_assert(IMMERSIVE_DIM_ALPHA_BYTE == DIMMER_ALPHA_BYTE,
               "the dim's depth is the dimmer art's alpha");

// The dim's level for the frame, heading for what is up over the picture: the
// input pass's word on whether something is up to point at, the notice
// board's on whether a notice is. Straight back to none whenever the picture
// is not round the viewer, so it never comes back dimmed.
static void stepImmersiveDim(XrCtx* ctx, int imm, int64_t now) {
    XrImmersive* im = &ctx->imm;
    if (!imm) {
        im->dimLevel = 0.0f;
        im->dimLastNs = 0;
        im->dimSaid = 0;
        return;
    }
    int noticeUp = ctx->localMedia && ctx->toastArtReady && noticeShowing(&ctx->notices, now);
    float target = immersiveDimTarget(im->uiShown, noticeUp);
    int64_t dt = im->dimLastNs != 0 ? now - im->dimLastNs : 0;
    im->dimLastNs = now;
    im->dimLevel = immersiveDimStep(im->dimLevel, target, dt);
    int said = target >= IMMERSIVE_DIM_UI ? 2 : (target > 0.0f ? 1 : 0);
    if (said != im->dimSaid) {
        LOGI("immersive dim %s (%s)", said == 2 ? "full" : (said == 1 ? "half" : "off"),
             im->path == IMMERSIVE_PATH_MESH ? "own pass"
             : (ctx->colorScaleSupported ? "quad, faded" : "quad, cut"));
        im->dimSaid = said;
    }
}

// The dim over the compositor's sphere: the dimmer art hung off the head
// between the sphere and everything over it, faded by a colour scale where
// the runtime has one and otherwise all or nothing (immersiveDimQuadScale).
// Our own pass dims as it draws instead. Not a colour scale chained onto the
// sphere's own layers: one the runtime turned down would count against the
// sphere, and the sphere would be given up for a dim, while a quad behind a
// colour scale is what every fade here already goes up as.
static void addImmersiveDimLayer(XrCtx* ctx, FrameLayers* layers) {
    XrImmersive* im = &ctx->imm;
    if (im->path == IMMERSIVE_PATH_MESH || !ctx->dimmerArtReady
            || ctx->dimmerSwapchain == XR_NULL_HANDLE) {
        return;
    }
    float scale = immersiveDimQuadScaleAt(im->dimLevel, immersiveDimDepth(ctx),
                                          ctx->colorScaleSupported);
    if (scale <= 0.0f) {
        return;
    }
    const void* next = NULL;
    if (scale < 1.0f) {
        XrCompositionLayerColorScaleBiasKHR* cs = &layers->immersiveDimScale;
        memset(cs, 0, sizeof(*cs));
        cs->type = XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR;
        // Every channel, the art's alpha being premultiplied
        cs->colorScale.r = scale;
        cs->colorScale.g = scale;
        cs->colorScale.b = scale;
        cs->colorScale.a = scale;
        next = cs;
    }
    XrPosef pose;
    memset(&pose, 0, sizeof(pose));
    pose.orientation.w = 1.0f;
    pose.position.z = -IMMERSIVE_DIM_QUAD_DIST_M;
    float side = immersiveDimQuadSizeM();
    quadLayer(&layers->immersiveDim, next, XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
              ctx->dimmerSwapchain, DIMMER_TEX, DIMMER_TEX, ctx->viewSpace, pose, side, side);
    pushLayer(ctx, layers, &layers->immersiveDim);
}

// depth3d G4/G5a: optional screen-plane drop shadow (0 or 1 layer, default OFF) +
// per-eye danmaku composition layers physically placed at real mid distance d_mid
// (0 layers when idle/empty, 1 shared layer when flat mono, 2 eye-split layers
// when layered 3D spread is active). Uses the pre-resolved surface from
// danmakuRenderEyes() so hit-testing in xr_input.c and submission match 1:1.
static void addDanmakuLayers(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    if (!ctx->localMedia) {
        return;
    }
    DanmakuState* dm = &ctx->danmaku;
    int eyeCount = dm->drawnEyes;
    int hasAnyLayer = (dm->drawnSurroundProj || eyeCount > 0) ? 1 : 0;
    if (!hasAnyLayer || dm->drawnTexW <= 0 || dm->drawnTexH <= 0 || !dm->lastSurfaceValid) {
        return;
    }
    if (eyeCount > 2) eyeCount = 2;

    // 1. Optional screen-plane drop shadow behind the danmaku (default OFF; clipped to picture)
    if (dm->drawnShadow && dm->shadowSwapchain != XR_NULL_HANDLE
            && dm->lastLayout.picOverlapBotFrac > dm->lastLayout.picOverlapTopFrac + 0.001f) {
        float screenDist = ctx->screenPlacedDistM >= 0.25f
                ? ctx->screenPlacedDistM : overlayViewerDistM(view->screenPose, view->headLocked,
                                                              view->roomOn, (Vec3){ ctx->headPos.x,
                                                              ctx->headPos.y, ctx->headPos.z });
        OverlaySurfaceGeom shSurf;
        if (overlayComputeSurface(view->screenPose, view->screenWidth, view->screenHeight,
                                  ctx->screenRadius, view->screenCurved, ctx->cylinderSupported,
                                  view->roomOn, OVERLAY_CURVE_FOLLOW, 0.0f,
                                  screenDist, dm->lastLayout.picOverlapTopFrac,
                                  dm->lastLayout.picOverlapBotFrac, 0.0f, &shSurf)) {
            if (shSurf.useCylinder) {
                XrCompositionLayerCylinderKHR* cyl = &layers->danmakuShadowCyl;
                memset(cyl, 0, sizeof(*cyl));
                cyl->type = XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR;
                cyl->next = NULL;
                cyl->layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
                cyl->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                cyl->subImage.swapchain = dm->shadowSwapchain;
                cyl->subImage.imageRect.offset.x = 0;
                cyl->subImage.imageRect.offset.y = 0;
                cyl->subImage.imageRect.extent.width = DANMAKU_SHADOW_TEX_W;
                cyl->subImage.imageRect.extent.height = DANMAKU_SHADOW_TEX_H;
                cyl->subImage.imageArrayIndex = 0;
                cyl->space = view->space;
                cyl->pose = shSurf.axisPose;
                cyl->radius = shSurf.radius;
                cyl->centralAngle = shSurf.centralAngle;
                cyl->aspectRatio = shSurf.aspectRatio;
                pushLayer(ctx, layers, cyl);
            }
            else {
                XrCompositionLayerQuad* quad = &layers->danmakuShadowQuad;
                quadLayerRect(quad, NULL,
                              XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                              dm->shadowSwapchain, 0, 0,
                              DANMAKU_SHADOW_TEX_W, DANMAKU_SHADOW_TEX_H,
                              view->space, shSurf.quadPose, shSurf.quadWidth, shSurf.quadHeight);
                quad->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                pushLayer(ctx, layers, quad);
            }
        }
    }

    // 2. Segmented projection layer (hinged curved ABOVE/BELOW strips, and cylinderless SURROUND):
    //    1 stereo projection layer of watertight flat segments with per-eye narrowed FOV
    //    and native-density dynamic imageRects.
    if (dm->drawnSurroundProj
            && dm->surroundProjSwapchain[0] != XR_NULL_HANDLE
            && dm->surroundProjSwapchain[1] != XR_NULL_HANDLE
            && dm->surroundProjDrawW[0] > 0 && dm->surroundProjDrawH[0] > 0
            && dm->surroundProjDrawW[1] > 0 && dm->surroundProjDrawH[1] > 0) {
        XrCompositionLayerProjection* proj = &layers->danmakuSurroundProj;
        memset(proj, 0, sizeof(*proj));
        proj->type = XR_TYPE_COMPOSITION_LAYER_PROJECTION;
        proj->next = layers->settingsChain;
        proj->layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        proj->space = view->space;
        proj->viewCount = ROOM_EYES;
        proj->views = layers->danmakuSurroundViews;
        for (int eye = 0; eye < ROOM_EYES; eye++) {
            XrCompositionLayerProjectionView* pv = &layers->danmakuSurroundViews[eye];
            memset(pv, 0, sizeof(*pv));
            pv->type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
            pv->pose = dm->surroundProjViews[eye].pose;
            pv->fov = dm->surroundProjViews[eye].fov;
            pv->subImage.swapchain = dm->surroundProjSwapchain[eye];
            pv->subImage.imageRect.offset.x = 0;
            pv->subImage.imageRect.offset.y = 0;
            pv->subImage.imageRect.extent.width = dm->surroundProjDrawW[eye];
            pv->subImage.imageRect.extent.height = dm->surroundProjDrawH[eye];
            pv->subImage.imageArrayIndex = 0;
        }
        pushLayer(ctx, layers, proj);
        return;
    }

    // 3. Direct cylinder / quad eye layer(s) physically positioned at d_mid.
    //    Never enter this branch when the surface uses conical projection (even if off-FOV culled).
    const OverlaySurfaceGeom* surf = &dm->lastSurface;
    if (surf->useConicalProjection || eyeCount <= 0) {
        return;
    }
    for (int eye = 0; eye < eyeCount; eye++) {
        if (dm->eyeSwapchain[eye] == XR_NULL_HANDLE) {
            continue;
        }
        XrEyeVisibility vis = eyeCount == 1 ? XR_EYE_VISIBILITY_BOTH
                : (eye == 0 ? XR_EYE_VISIBILITY_LEFT : XR_EYE_VISIBILITY_RIGHT);
        if (surf->useCylinder) {
            XrCompositionLayerCylinderKHR* cyl = &layers->danmakuCyl[eye];
            memset(cyl, 0, sizeof(*cyl));
            cyl->type = XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR;
            cyl->next = layers->settingsChain;
            cyl->layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            cyl->eyeVisibility = vis;
            cyl->subImage.swapchain = dm->eyeSwapchain[eye];
            cyl->subImage.imageRect.offset.x = 0;
            cyl->subImage.imageRect.offset.y = 0;
            cyl->subImage.imageRect.extent.width = dm->drawnTexW;
            cyl->subImage.imageRect.extent.height = dm->drawnTexH;
            cyl->subImage.imageArrayIndex = 0;
            cyl->space = view->space;
            cyl->pose = surf->axisPose;
            cyl->radius = surf->radius;
            cyl->centralAngle = surf->centralAngle;
            cyl->aspectRatio = surf->aspectRatio;
            pushLayer(ctx, layers, cyl);
        }
        else {
            XrCompositionLayerQuad* quad = &layers->danmakuQuad[eye];
            quadLayerRect(quad, layers->settingsChain,
                          XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                          dm->eyeSwapchain[eye], 0, 0, dm->drawnTexW, dm->drawnTexH,
                          view->space, surf->quadPose, surf->quadWidth, surf->quadHeight);
            quad->eyeVisibility = vis;
            pushLayer(ctx, layers, quad);
        }
    }
}

// §6.11 / T7 avoidance helper shared by BELOW and INSIDE subtitle placement:
// ONLY pinned palette triggers subtitle avoidance; hand-mounted palette NEVER does.
static void computePinnedPaletteOccluder(const XrCtx* ctx, const FrameView* view,
                                         Vec3 head, float curFov,
                                         int* outActive, float* outTopElev,
                                         float* outBotElev, int* outHoriz) {
    int occActive = 0;
    float occTopElev = -90.0f;
    float occBotElev = -90.0f;
    int occHoriz = 0;
    if (!(view->headLocked && !view->roomOn)
            && ctx->palette.open && ctx->palette.pinned && ctx->palettePose.visible
            && ctx->palettePose.alpha > 0.05f) {
        Vec3 scrPos = { view->screenPose.position.x, view->screenPose.position.y,
                        view->screenPose.position.z };
        Vec3 toScr = vecSub(scrPos, head);
        float scrHoriz = sqrtf(toScr.x * toScr.x + toScr.z * toScr.z);
        float palW = paletteWidthM(&ctx->palette);
        float palH = paletteHeightM(&ctx->palette);
        Vec3 topLocal = { 0.0f, palH * 0.5f, 0.0f };
        Vec3 botLocal = { 0.0f, -palH * 0.5f, 0.0f };
        XrPosef topPose = poseOffset(ctx->palettePose.pose, topLocal);
        XrPosef botPose = poseOffset(ctx->palettePose.pose, botLocal);
        Vec3 toTop = vecSub((Vec3){ topPose.position.x, topPose.position.y, topPose.position.z }, head);
        Vec3 toBot = vecSub((Vec3){ botPose.position.x, botPose.position.y, botPose.position.z }, head);
        Vec3 toMid = vecSub((Vec3){ ctx->palettePose.pose.position.x,
                                    ctx->palettePose.pose.position.y,
                                    ctx->palettePose.pose.position.z }, head);
        float hTop = sqrtf(toTop.x * toTop.x + toTop.z * toTop.z);
        float hBot = sqrtf(toBot.x * toBot.x + toBot.z * toBot.z);
        if (hTop > 1e-3f && hBot > 1e-3f && scrHoriz > 1e-3f) {
            float eTop = atan2f(toTop.y, hTop) * (180.0f / (float)M_PI);
            float eBot = atan2f(toBot.y, hBot) * (180.0f / (float)M_PI);
            occTopElev = fmaxf(eTop, eBot);
            occBotElev = fminf(eTop, eBot);
            float scrYaw = atan2f(toScr.x, -toScr.z);
            float palYaw = atan2f(toMid.x, -toMid.z);
            float dYaw = fabsf(palYaw - scrYaw) * (180.0f / (float)M_PI);
            if (dYaw > 180.0f) dYaw = 360.0f - dYaw;
            float palHalfYawDeg = atan2f(palW * 0.5f,
                                         sqrtf(toMid.x * toMid.x + toMid.z * toMid.z) + 1e-3f)
                    * (180.0f / (float)M_PI);
            occHoriz = dYaw <= (curFov * 0.42f + palHalfYawDeg) ? 1 : 0;
            occActive = 1;
        }
    }
    *outActive = occActive;
    *outTopElev = occTopElev;
    *outBotElev = occBotElev;
    *outHoriz = occHoriz;
}

// depth3d G3: single-layer static subtitle (1440x400, both eyes, real geometric pop-out depth
// shared with danmaku Far layer, pinned-palette avoidance, and shared curved/flat placement).
// Strictly gated on ctx->localMedia so PC streaming is completely untouched.
static void addSubtitleLayer(XrCtx* ctx, const FrameView* view, FrameLayers* layers,
                             int64_t frameNs) {
    if (!ctx->localMedia || !ctx->subtitleVisible
            || ctx->subtitleSwapchain == XR_NULL_HANDLE
            || ctx->subtitleCueId == 0u
            || ctx->subtitleArtReady != (int)ctx->subtitleCueId) {
        ctx->lastSubtitleSurfaceValid = 0;
        // Where they were last drawn stays for the next cue's first frame, so the comments over
        // that place go straight down as it is drawn (not their motion: nothing is on its way)
        overlayGiveWaySubtitleHold(&ctx->subtitleGiveWay);
        // The next cue is drawn where it is solved, never glided in from an old place
        overlaySubtitleSlotEaseReset(&ctx->subtitleSlotEase);
        return;
    }

    float subDt = 0.0f;
    if (ctx->lastSubtitleFrameNs != 0 && frameNs > ctx->lastSubtitleFrameNs) {
        subDt = (float)(frameNs - ctx->lastSubtitleFrameNs) / 1e9f;
        if (subDt > 0.10f) subDt = 0.10f;
    }
    ctx->lastSubtitleFrameNs = frameNs;

    Vec3 head = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
    float screenDist = 3.0f, curFov = 50.0f, vFov = 28.125f;
    float scrCenterElevDeg = 0.0f, scrPitchDeg = 0.0f;
    overlayComputeSubtitleScreenContext(view->screenPose, view->headLocked, view->roomOn,
                                        head, view->screenWidth, view->aspect,
                                        ctx->screenRadius, view->screenCurved,
                                        view->placedDistM,
                                        &screenDist, &curFov, &vFov,
                                        &scrCenterElevDeg, &scrPitchDeg);

    OverlaySurfaceGeom surf;
    int subRectOffsetY = 0;
    int subRectExtentH = SUBTITLE_TEX_H;
    int useInsidePath = (ctx->subtitlePosMode != SUBTITLE_POS_BELOW) ? 1 : 0;
    int isFallbackInside = 0;
    OverlaySubtitlePlacementLayout subLay;
    memset(&subLay, 0, sizeof(subLay));

    if (!useInsidePath) {
        if (ctx->lastSubtitleLayoutValid) {
            subLay = ctx->lastSubtitleLayout;
        }
        else {
            OverlaySubtitlePlacementConfig scfg;
            memset(&scfg, 0, sizeof(scfg));
            scfg.posMode = SUBTITLE_POS_BELOW;
            scfg.active = (ctx->subtitleTrackActive || ctx->subtitleVisible) ? 1 : 0;
            scfg.visible = ctx->subtitleVisible;
            scfg.screenFovDeg = curFov;
            scfg.screenVFovDeg = vFov;
            scfg.screenCenterElevDeg = scrCenterElevDeg;
            scfg.screenPitchDeg = scrPitchDeg;
            scfg.screenDistM = screenDist;
            scfg.contentHeightFrac = ctx->subtitleContentFrac;
            scfg.reserveHeightFrac = ctx->subtitleReserveFrac;
            scfg.inPicturePosDeg = ctx->subtitlePosDeg;
            scfg.aboveDanmakuActive = (ctx->lastDanmakuAvoidance.active
                    && ctx->lastDanmakuAvoidance.effectivePos == DANMAKU_POS_ABOVE) ? 1 : 0;
            scfg.aboveDanmakuTopElevDeg = ctx->lastDanmakuAvoidance.topElevDeg;
            scfg.belowDanmakuOccActive = ctx->lastDanmakuAvoidance.belowSubOccActive;
            scfg.belowDanmakuOccTopRelDeg = ctx->lastDanmakuAvoidance.belowSubOccTopRelDeg;
            scfg.belowDanmakuOccBotRelDeg = ctx->lastDanmakuAvoidance.belowSubOccBotRelDeg;
            scfg.prevBelowDanmakuAvoid = ctx->subtitleBelowDanmakuAvoiding;
            overlayResolveSubtitleBelowPlacement(&scfg, &subLay);
        }
        if (subLay.fallbackInside) {
            // U3: T8 fallback-inside runs the REAL in-picture path (band bits published,
            // stereoscopic pop-out measurement, pinned-palette avoidance, and R9 size floor),
            // cropping the top-aligned BELOW texture slice so visible text sits at bottom.
            useInsidePath = 1;
            isFallbackInside = 1;
        }
    }

    if (!useInsidePath) {
        // S2: a solved place that changes (a band or screen dragged) is glided to, the screen
        // edge followed exactly; a change of side is taken at once
        overlaySubtitleSlotEaseStep(&ctx->subtitleSlotEase, vFov, subDt, &subLay);
    }
    else {
        overlaySubtitleSlotEaseReset(&ctx->subtitleSlotEase);
    }

    if (!useInsidePath) {
        // Default SUBTITLE_POS_BELOW (and fallbackAbove): sits strictly in its below/above slot
        // (0.6 deg gap, screen plane orientation, zero extra pop-out, width == screen width).
        // U1: NEVER lifted into the picture over a pinned palette (the nearer palette sits in front).
        uint32_t zeroBits = 0;
        atomic_store_explicit(&ctx->subtitleBandTopBits, zeroBits, memory_order_relaxed);
        atomic_store_explicit(&ctx->subtitleBandBotBits, zeroBits, memory_order_relaxed);
        if (!overlayComputeSubtitlePlaneSurface(view->screenPose, view->screenWidth, view->screenHeight,
                                                ctx->screenRadius, view->screenCurved,
                                                ctx->cylinderSupported, view->roomOn,
                                                screenDist, &subLay, &surf)) {
            ctx->lastSubtitleSurfaceValid = 0;
            overlayGiveWaySubtitleReset(&ctx->subtitleGiveWay);
            return;
        }
    }
    else {
        // T4 + U1 + U3: Real 画面内 path (also entered on T8 fallbackInside): pinned-palette
        // avoidance (never danmaku avoidance), band bits published for 3D foreground depth
        // measurement, stereoscopic pop-out, and R9 size floor, keeping the fixed
        // centre-of-screen elevation/floor bug fix.
        int occActive = 0, occHoriz = 0;
        float occTopElev = -90.0f, occBotElev = -90.0f;
        computePinnedPaletteOccluder(ctx, view, head, curFov,
                                     &occActive, &occTopElev, &occBotElev, &occHoriz);
        // A manual band crossing the picture does not lift the subtitles: they stay at the
        // user's position and the comments crossing them fade (overlayDanmakuGiveWayStep).
        if (isFallbackInside) {
            overlayComputeSubtitleFallbackInsideRect(ctx->subtitleContentFrac,
                                                     &subRectOffsetY, &subRectExtentH);
        }
        // The box and the user's position as the picture is drawn (C4: kept where it is on the
        // screen through a distance push)
        float boxH = 1.0f, effUserPosDeg = ctx->subtitlePosDeg;
        overlaySubtitleInsideBox(curFov, vFov, view->aspect, view->screenWidth, ctx->screenRadius,
                                 view->screenCurved, screenDist, subRectExtentH,
                                 ctx->subtitlePosDeg, &boxH, &effUserPosDeg);
        float vTopFrac = 0.72f, vBotFrac = 0.96f;
        overlayStepSubtitlePlacement(&ctx->subtitleAvoid, curFov, vFov, scrCenterElevDeg,
                                     effUserPosDeg, boxH,
                                     occActive, occTopElev, occBotElev, occHoriz, subDt,
                                     &vTopFrac, &vBotFrac, NULL);

        // Publish active subtitle vertical band atomically to xr_depth.c for 98th-percentile measurement
        uint32_t topBits = 0, botBits = 0;
        memcpy(&topBits, &vTopFrac, sizeof(topBits));
        memcpy(&botBits, &vBotFrac, sizeof(botBits));
        atomic_store_explicit(&ctx->subtitleBandTopBits, topBits, memory_order_relaxed);
        atomic_store_explicit(&ctx->subtitleBandBotBits, botBits, memory_order_relaxed);

        // Compute per-cue 3-depth-map median + 200 ms forward-only stereoscopic pop-out (§6.11, S3)
        uint32_t phiSeq = atomic_load_explicit(&ctx->subtitleContentPhiSeq, memory_order_acquire);
        uint32_t phiBits = atomic_load_explicit(&ctx->subtitleContentPhiBits, memory_order_relaxed);
        float measuredSubPhi = 0.0f;
        memcpy(&measuredSubPhi, &phiBits, sizeof(measuredSubPhi));
        float farPhiDeg = 0.0f, popOutM = 0.0f;
        subtitleDepthStep(&ctx->subtitleDepth, ctx->subtitleCueId,
                          view->stereo, ctx->stereoSourceFormat, measuredSubPhi, phiSeq,
                          ctx->subtitleFloatAuto, ctx->subtitleFloatAutoOffset,
                          ctx->subtitleFloatFixedSteps, screenDist,
                          ctx->subtitleDepthAnimFlag, subDt,
                          &farPhiDeg, &popOutM);
        ctx->subtitleDepthAnimFlag = 0;
        // Round the viewer they stay on the panel. The margin they keep over a
        // 3d picture's content would bring them in from 8 m to about 6.5 and
        // still clear nothing: it goes by the flat picture's depth, not by the
        // film's own, whose near subjects can be nearer than the panel and
        // are drawn over all the same, a known trade (IMMERSIVE_PANEL_DIST_M).
        int imm = immersiveActive(ctx);
        if (imm) {
            popOutM = 0.0f;
        }

        if (!overlayComputeSurface(view->screenPose, view->screenWidth, view->screenHeight,
                                   ctx->screenRadius, view->screenCurved, ctx->cylinderSupported,
                                   view->roomOn, ctx->subtitleCurveMode, ctx->subtitleCustomCurvePct,
                                   screenDist, vTopFrac, vBotFrac, popOutM, &surf)) {
            ctx->lastSubtitleSurfaceValid = 0;
            overlayGiveWaySubtitleReset(&ctx->subtitleGiveWay);
            return;
        }
        // R9: Enforce >= 0.6x chosen angular text size on far distance pushes (~6..12 m).
        // Not round the viewer: the panel is far but keeps its 50 degrees, so the text is
        // already the size to the eye it is chosen at, and the floor would grow it by a fifth
        float subScale = imm ? 1.0f : screenSubtitlePhysicalScale(curFov, screenDist);
        overlayScaleSubtitleSurfaceBottomAnchored(view->screenPose, &surf, subScale);
    }

    ctx->lastSubtitleSurface = surf;
    ctx->lastSubtitleSurfaceValid = 1;

    // Danmaku gives way to the subtitles: the danmaku pass earlier this frame faded the comments
    // crossing them where they were last drawn (a new cue: where the last one was), carried on
    // by their motion, and put those over them down at once. This is what the next frame's pass
    // gives way to. A cue is drawn on its first frame whatever the comments are doing.
    int gwKind = isFallbackInside ? OVERLAY_GIVEWAY_SUB_CROPPED
            : (useInsidePath ? OVERLAY_GIVEWAY_SUB_PANEL : OVERLAY_GIVEWAY_SUB_SLOT);
    overlayGiveWaySubtitleRecord(&ctx->subtitleGiveWay, &surf, gwKind, ctx->subtitleContentFrac);

    if (surf.useCylinder) {
        XrCompositionLayerCylinderKHR* cyl = &layers->subtitleCyl;
        memset(cyl, 0, sizeof(*cyl));
        cyl->type = XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR;
        cyl->next = layers->settingsChain;
        cyl->layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        cyl->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        cyl->subImage.swapchain = ctx->subtitleSwapchain;
        cyl->subImage.imageRect.offset.x = 0;
        cyl->subImage.imageRect.offset.y = subRectOffsetY;
        cyl->subImage.imageRect.extent.width = SUBTITLE_TEX_W;
        cyl->subImage.imageRect.extent.height = subRectExtentH;
        cyl->subImage.imageArrayIndex = 0;
        cyl->space = view->space;
        cyl->pose = surf.axisPose;
        cyl->radius = surf.radius;
        cyl->centralAngle = surf.centralAngle;
        cyl->aspectRatio = surf.aspectRatio;
        pushLayer(ctx, layers, cyl);
    }
    else {
        XrCompositionLayerQuad* quad = &layers->subtitleQuad;
        quadLayerRect(quad, layers->settingsChain,
                      XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                      ctx->subtitleSwapchain, 0, subRectOffsetY, SUBTITLE_TEX_W, subRectExtentH,
                      view->space, surf.quadPose, surf.quadWidth, surf.quadHeight);
        quad->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        pushLayer(ctx, layers, quad);
    }
}

// The stats overlay in the corner of the picture
static void addOverlayLayer(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    // Stats sit in the top left corner of the screen, same space and
    // distance, both eyes, so they read at screen depth with no disparity.
    // Visibility is the gate rather than the content: switching them off
    // leaves the last text sitting in the swapchain, since nothing comes
    // along to overwrite it.
    if (overlayShowStatsLayer(ctx->overlayHasContent, ctx->overlayVisible,
                              ctx->overlaySwapchain != XR_NULL_HANDLE)) {
        float overlayW = view->screenWidth * 0.30f;
        float overlayH = overlayW * (float)OVERLAY_HEIGHT / (float)OVERLAY_WIDTH;
        float margin = view->screenWidth * 0.02f;

        // Pinned to the top left of the screen in the screen's own frame,
        // so it follows wherever the screen has been moved to
        Vec3 statsLocal = { -view->screenWidth * 0.5f + overlayW * 0.5f + margin,
                            view->screenHeight * 0.5f - overlayH * 0.5f - margin,
                            // A little in front so the two never z fight
                            0.01f };
        quadLayer(&layers->overlay, layers->settingsChain,
                  XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT, ctx->overlaySwapchain,
                  OVERLAY_WIDTH, OVERLAY_HEIGHT, view->space,
                  poseOffset(view->screenPose, statsLocal), overlayW, overlayH);
        pushLayer(ctx, layers, &layers->overlay);
    }
}

// depth3d: the transport / streaming status strip along the bottom of the
// picture, in front of it like the stats. In local playback Java controls its
// visibility explicitly; in PC streaming it shows automatically whenever the
// VR control bar is visible (view->barArea) AND whenever Java turns it on for
// a red network-degradation warning (ctx->transportVisible). Round the viewer
// it stands down while the ray is on the palette, unless Java holds it up
// (immersiveTransportShown).
static void addTransportLayer(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    if (!screenShowTransportLayerForSession(ctx->sessionKind,
                                            ctx->screenAdjustActive || ctx->dmZoneDrag.active,
                                            immersiveTransportShown(ctx), view->barArea,
                                            ctx->transportHasContent)
            || ctx->transportSwapchain == XR_NULL_HANDLE) {
        return;
    }
    float yieldV = ctx->localMedia ? screenClampTransportYieldVFrac(ctx->transportYieldVFrac) : 0.0f;
    // R9: Keep transport bar physical size relative to the screen on distance pushes, while
    // enforcing a >= 2.2 deg angular height floor beyond ~6 m in local playback.
    float barScale = 1.0f;
    if (ctx->localMedia) {
        Vec3 headRef = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
        float dist = view->headLocked
                ? screenPlacedDistanceFromOrigin(view->screenPose)
                : screenDistanceFrom(view->screenPose, headRef);
        barScale = screenTransportScaleForDistance(view->screenWidth, dist);
    }
    if (view->screenCurved) {
        CurvedStrip strip;
        float texAspect = (float)TRANSPORT_WIDTH / (float)TRANSPORT_HEIGHT;
        if (screenCurvedStripScaled(view->screenPose, view->screenWidth, view->screenHeight,
                                    ctx->screenRadius, TRANSPORT_MARGIN_FRAC, texAspect,
                                    TRANSPORT_PROUD_M, yieldV, barScale, &strip)) {
            XrCompositionLayerCylinderKHR* cyl = &layers->transportCylinder;
            memset(cyl, 0, sizeof(*cyl));
            cyl->type = XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR;
            cyl->next = layers->settingsChain;
            cyl->layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            cyl->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            cyl->subImage.swapchain = ctx->transportSwapchain;
            cyl->subImage.imageRect.offset.x = 0;
            cyl->subImage.imageRect.offset.y = 0;
            cyl->subImage.imageRect.extent.width = TRANSPORT_WIDTH;
            cyl->subImage.imageRect.extent.height = TRANSPORT_HEIGHT;
            cyl->subImage.imageArrayIndex = 0;
            cyl->space = view->space;
            cyl->pose = strip.axisPose;
            cyl->radius = strip.radius;
            cyl->centralAngle = strip.centralAngle;
            cyl->aspectRatio = strip.aspectRatio;
            pushLayer(ctx, layers, cyl);
            return;
        }
    }
    float margin = view->screenWidth * TRANSPORT_MARGIN_FRAC;
    float w = (view->screenWidth - 2.0f * margin) * barScale;
    float h = w * (float)TRANSPORT_HEIGHT / (float)TRANSPORT_WIDTH;
    float yShift = yieldV > 0.0f ? yieldV * view->screenHeight : 0.0f;
    Vec3 local = { 0.0f, -view->screenHeight * 0.5f + h * 0.5f + margin - yShift,
                   TRANSPORT_PROUD_M };
    quadLayer(&layers->transport, layers->settingsChain,
              XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT, ctx->transportSwapchain,
              TRANSPORT_WIDTH, TRANSPORT_HEIGHT, view->space,
              poseOffset(view->screenPose, local), w, h);
    pushLayer(ctx, layers, &layers->transport);
}

// Resolves pose and geometry of screenId (0 = primary, >= 1 = extra virtual screen)
// within the current frame view. Returns 1 if found.
static int resolveFrameScreenGeom(XrCtx* ctx, const FrameView* view, int screenId,
                                  XrPosef* outPose, float* outW, float* outH,
                                  float* outRadius, int* outCurved) {
    if (screenId <= 0) {
        *outPose = view->screenPose;
        *outW = view->screenWidth;
        *outH = view->screenHeight;
        *outRadius = ctx->screenRadius;
        *outCurved = view->screenCurved;
        return 1;
    }
    for (int i = 0; i < view->extraCount; i++) {
        if (view->extraPlacements[i].screenIndex == screenId) {
            *outPose = view->extraPlacements[i].pose;
            *outW = view->extraPlacements[i].width;
            *outH = view->extraPlacements[i].height;
            *outRadius = view->extraPlacements[i].radius;
            *outCurved = view->extraPlacements[i].curved;
            return 1;
        }
    }
    return 0;
}

// The move bar or the resize corner, whichever the ray is over
static void addHandleLayer(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    // Dreama Host: every screen (primary and each extra virtual display) gets its own
    // move bar (with screen name label, drawn from Tile 1 of ctx->outlineSwapchain) and
    // 4 corner resize brackets, using the exact same screen-frame geometry as primary.
    if (ctx->sessionKind == SESSION_KIND_DREAMA_HOST) {
        int modalOrFading = ctx->pickerOpen || ctx->cogOpen || ctx->kbOpen
                || ctx->exitConfirmOpen || ctx->reportOpen || ctx->hintOpen
                || ctx->panelFadingOut;
        int cornerScreen = ctx->grabMode == GRAB_RESIZE
                ? ctx->activeScreenId : ctx->hoverHandleScreen;
        XrPosef tPose;
        float tW = 0.0f, tH = 0.0f, tR = 0.0f;
        int tCurved = 0;
        int hasCornerTarget = resolveFrameScreenGeom(ctx, view, cornerScreen,
                                                     &tPose, &tW, &tH, &tR, &tCurved);
        float cSide = 0.0f;
        if (hasCornerTarget) {
            cSide = (cornerScreen == 0) ? cornerSide(ctx)
                    : (view->roomOn ? 0.0f : tW * CORNER_FRAC);
        }
        int isCorner = overlayShowHandleCorner(ctx->sessionKind, 0, ctx->screenAdjustActive,
                                               ctx->hoverKind == HOVER_CORNER, cSide > 0.0f);
        if (isCorner && hasCornerTarget && ctx->handleArtReady
                && ctx->cornerSwapchain != XR_NULL_HANDLE) {
            Vec3 local;
            float roll = 0.0f;
            int right = ctx->hoverCorner == 1 || ctx->hoverCorner == 3;
            int bottom = ctx->hoverCorner >= 2;
            local.x = (right ? 0.5f : -0.5f) * (tW + cSide);
            local.y = (bottom ? -0.5f : 0.5f) * (tH + cSide);
            local.z = 0.005f;
            if (ctx->hoverCorner == 1) roll = -1.5707963f;
            else if (ctx->hoverCorner == 2) roll = 1.5707963f;
            else if (ctx->hoverCorner == 3) roll = 3.1415927f;

            float yaw = 0.0f;
            curveLocal(&local, tR, tCurved, &yaw);
            XrQuaternionf rollQ = { 0.0f, 0.0f, sinf(roll * 0.5f), cosf(roll * 0.5f) };
            Vec3 yawAxis = { 0.0f, 1.0f, 0.0f };
            XrQuaternionf turnQ = quatMul(axisAngleQuat(yawAxis, yaw), rollQ);
            quadLayer(&layers->handle, NULL, XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                      ctx->cornerSwapchain, CORNER_TEX_W, CORNER_TEX_H,
                      view->space, poseOffset(tPose, local), cSide, cSide);
            layers->handle.pose.orientation = quatNorm(quatMul(tPose.orientation, turnQ));
            pushLayer(ctx, layers, &layers->handle);
            return;
        }

        int wantHostBar = (ctx->barScreenShown >= 0 && !modalOrFading
                && !ctx->screenAdjustActive && ctx->grabMode != GRAB_RESIZE
                && ctx->grabMode != GRAB_SPHERE);
        if (overlayShowHandleBar(ctx->sessionKind, wantHostBar, view->roomOn)
                && ctx->hostBarReady && ctx->outlineSwapchain != XR_NULL_HANDLE
                && resolveFrameScreenGeom(ctx, view, ctx->barScreenShown,
                                          &tPose, &tW, &tH, &tR, &tCurved)) {
            float quadW = tW * HOST_BAR_WIDTH_FRAC;
            float quadH = tW * HOST_BAR_QUAD_H_FRAC;
            Vec3 local = {
                0.0f,
                -(tH * 0.5f + tW * HOST_BAR_DROP_FRAC),
                0.005f
            };
            float yaw = 0.0f;
            curveLocal(&local, tR, tCurved, &yaw);
            Vec3 yawAxis = { 0.0f, 1.0f, 0.0f };
            XrQuaternionf turnQ = axisAngleQuat(yawAxis, yaw);
            quadLayerRect(&layers->handle, NULL,
                          XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                          ctx->outlineSwapchain,
                          HOST_OUTLINE_TEX_W, 0, HOST_BAR_TEX_W, HOST_ATLAS_H,
                          view->space, poseOffset(tPose, local), quadW, quadH);
            layers->handle.pose.orientation = quatNorm(quatMul(tPose.orientation, turnQ));
            pushLayer(ctx, layers, &layers->handle);
        }
        return;
    }

    // Move bar and resize corner, shown only while the ray is over them.
    // Both live in the screen's own frame, so they travel with it. The bar
    // never goes up in a room, where the wall holds the picture, though the
    // buttons beside it still come up on the same hover; the corners go up
    // in a room that lets its picture be resized, and nowhere else in one.
    int isBar = overlayShowHandleBar(ctx->sessionKind, view->barArea, view->roomOn);
    int isCorner = overlayShowHandleCorner(ctx->sessionKind, view->barArea,
                                           ctx->screenAdjustActive,
                                           ctx->hoverKind == HOVER_CORNER,
                                           cornerSide(ctx) > 0.0f);
    if (ctx->handleArtReady && (isBar || isCorner)) {
        Vec3 local;
        float sizeW, sizeH;
        float roll = 0.0f;

        if (isBar) {
            // Outside a room, where the bar is drawn, its frame is the picture
            // as drawn, which a cylinder held under a full turn shrinks
            sizeW = view->bar.width * BAR_WIDTH_FRAC;
            sizeH = view->bar.width * BAR_HEIGHT_FRAC;
            local.x = 0.0f;
            local.y = -(view->bar.height * 0.5f + view->bar.width * BAR_DROP_FRAC);
        }
        else {
            sizeW = sizeH = cornerSide(ctx);
            int right = ctx->hoverCorner == 1 || ctx->hoverCorner == 3;
            int bottom = ctx->hoverCorner >= 2;
            // Half a bracket outside the corner in both axes, so its inner
            // tip touches the corner and none of it covers the picture
            local.x = (right ? 0.5f : -0.5f) * (view->screenWidth + sizeW);
            local.y = (bottom ? -0.5f : 0.5f) * (view->screenHeight + sizeH);
            // The art is a top left bracket, so the other three are the
            // same picture rolled about the screen normal
            if (ctx->hoverCorner == 1) roll = -1.5707963f;
            else if (ctx->hoverCorner == 2) roll = 1.5707963f;
            else if (ctx->hoverCorner == 3) roll = 3.1415927f;
        }
        // Just off the surface so it never z fights the picture
        local.z = 0.005f;
        // On a curved screen the corners come a long way toward the
        // viewer, so both the place and the facing follow the surface
        float yaw = 0.0f;
        curveLocal(&local, ctx->screenRadius, view->screenCurved, &yaw);

        XrQuaternionf rollQ = { 0.0f, 0.0f, sinf(roll * 0.5f), cosf(roll * 0.5f) };
        Vec3 yawAxis = { 0.0f, 1.0f, 0.0f };
        XrQuaternionf turnQ = quatMul(axisAngleQuat(yawAxis, yaw), rollQ);

        quadLayer(&layers->handle, NULL, XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                  isBar ? ctx->barSwapchain : ctx->cornerSwapchain,
                  isBar ? BAR_TEX_W : CORNER_TEX_W, isBar ? BAR_TEX_H : CORNER_TEX_H,
                  view->space, poseOffset(view->screenPose, local), sizeW, sizeH);
        layers->handle.pose.orientation = quatNorm(quatMul(view->screenPose.orientation, turnQ));
        pushLayer(ctx, layers, &layers->handle);
    }
}

// Where the bar's row hangs, said when it moves by a centimetre or more: the
// middle of the picture's bottom edge and of the bar under it, each with its
// distance from the origin, which is the seat in a room. Not while a handle
// is held or the Size row dragged, which move it every frame.
static void logBarPlacement(XrCtx* ctx, const BarFrame* frame) {
    if (ctx->grabMode != GRAB_NONE || ctx->cogDragSlider >= 0) {
        return;
    }
    Vec3 edgeLocal = { 0.0f, -frame->height * 0.5f, 0.0f };
    Vec3 barLocal = { 0.0f, -(frame->height * 0.5f + frame->width * BAR_DROP_FRAC), 0.0f };
    XrPosef edge = poseOffset(frame->pose, edgeLocal);
    XrPosef bar = poseOffset(frame->pose, barLocal);
    Vec3 e = { edge.position.x, edge.position.y, edge.position.z };
    Vec3 b = { bar.position.x, bar.position.y, bar.position.z };
    Vec3 moved = vecSub(e, ctx->barSaidEdge);
    if (fabsf(frame->width - ctx->barSaidWidth) < 0.01f && vecDot(moved, moved) < 1e-4f) {
        return;
    }
    ctx->barSaidWidth = frame->width;
    ctx->barSaidEdge = e;
    LOGI("bar row: picture's bottom edge at %.2f %.2f %.2f, %.2f m off; bar at %.2f %.2f %.2f, "
         "%.2f m off, %.2f m wide, buttons %.3f m, %s",
         e.x, e.y, e.z, sqrtf(vecDot(e, e)), b.x, b.y, b.z, sqrtf(vecDot(b, b)),
         frame->width * BAR_WIDTH_FRAC, frame->width * COG_BUTTON_FRAC,
         roomEffective(ctx) > 0 ? "a room's picture at the stand in's size"
                                : frame->curved ? "on the curved picture" : "on the picture");
}

// One of the buttons beside the move bar, in its place in the bar's row under
// the picture, showing its face's cell of the buttons' texture. On a curved
// picture the row follows the surface, the way the move bar does, so the
// outer buttons sit on it rather than behind it and land where the ray's hit
// on the cylinder says they are.
static void addBarButton(XrCtx* ctx, const FrameView* view, FrameLayers* layers,
                         XrCompositionLayerQuad* quad, int cell, int slot, int hot,
                         const void* next) {
    const BarFrame* frame = &view->bar;
    Vec3 local;
    float side;
    barSlotPlacement(slot, frame->width, frame->height, &local, &side);
    float yaw = 0.0f;
    curveLocal(&local, frame->radius, frame->curved, &yaw);
    // Grows a little when the ray is on it, which is the only feedback
    // a quad layer can give without a second texture
    float scale = hot ? 1.18f : 1.0f;
    int cellX, cellY;
    buttonCellOrigin(cell, &cellX, &cellY);
    quadLayerRect(quad, next, XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                  ctx->buttonSwapchain, cellX, cellY, BUTTON_TEX, BUTTON_TEX, view->space,
                  poseOffset(frame->pose, local), side * scale, side * scale);
    if (yaw != 0.0f) {
        Vec3 up = { 0.0f, 1.0f, 0.0f };
        quad->pose.orientation = quatNorm(quatMul(frame->pose.orientation,
                                                  axisAngleQuat(up, yaw)));
    }
    pushLayer(ctx, layers, quad);
}

// Whether a button that stays up with its panel is up, and what it chains on:
// nothing extra while the bar or the panel holds it up, and the panel's fade
// while the panel is on its way out, so the two go together
static int panelButton(XrCtx* ctx, const FrameView* view, FrameLayers* layers, int panel,
                       int open, const void** next) {
    float level = ctx->panelFades[panel].level;
    *next = NULL;
    if (view->barArea || open) {
        return 1;
    }
    if (level > 0.0f) {
        *next = fadeNext(ctx, layers, panel, 0, level);
        return 1;
    }
    return 0;
}

// The environment, settings, keyboard and exit buttons beside the move bar
static void addBarButtonLayers(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    if (!sessionHasLegacyBar(ctx)) {
        return;
    }
    const void* next = NULL;
    // The button that opens the environment grid, left of the move bar.
    // Stays up while the grid is open so it reads as the thing that
    // opened it.
    if (ctx->envButtonReady
            && panelButton(ctx, view, layers, FADE_PICKER, ctx->pickerOpen, &next)) {
        addBarButton(ctx, view, layers, &layers->envButton, BTN_CELL_ENV,
                     BAR_SLOT_ENV, ctx->envButtonHot, next);
    }

    // The cog that opens the settings panel, right of the move bar. Same
    // rules as the environment button on the other side.
    if (ctx->cogButtonReady
            && panelButton(ctx, view, layers, FADE_COG, ctx->cogOpen, &next)) {
        addBarButton(ctx, view, layers, &layers->cogButton, BTN_CELL_COG,
                     BAR_SLOT_COG, ctx->cogButtonHot || ctx->cogOpen, next);
    }

    // The keyboard button, one place further out. Unlike the cog it goes
    // away while its panel is up, since the panel covers the bar anyway and
    // the hide key is what puts it away.
    if (ctx->kbButtonReady && view->barArea && !ctx->localMedia) {
        addBarButton(ctx, view, layers, &layers->kbButton, BTN_CELL_KB,
                     BAR_SLOT_KB, ctx->kbButtonHot, NULL);
    }

    // The button that ends the stream, furthest out on the left. Stays up
    // while its prompt is open, like the environment button does, so it
    // reads as the thing that asked the question.
    if (ctx->exitButtonReady
            && panelButton(ctx, view, layers, FADE_EXIT, ctx->exitConfirmOpen, &next)) {
        addBarButton(ctx, view, layers, &layers->exitButton, BTN_CELL_EXIT,
                     BAR_SLOT_EXIT, ctx->exitButtonHot || ctx->exitConfirmOpen, next);
    }

    // Gamepad mode's switch, past the exit button, lit while the controllers
    // are the pad
    if (ctx->padButtonReady && view->barArea && !ctx->localMedia) {
        addBarButton(ctx, view, layers, &layers->padButton,
                     BTN_CELL_PAD + (ctx->padMode ? 1 : 0),
                     BAR_SLOT_PAD, ctx->padButtonHot, NULL);
    }

    // Head aim's switch, past that, showing which way it is set. Only where
    // head aim can act, so it is never a button that does nothing.
    if (ctx->aimButtonReady && view->barArea && headAimCanAct(ctx)) {
        addBarButton(ctx, view, layers, &layers->aimButton,
                     BTN_CELL_AIM + (headAimSwitchOn(ctx->headAimSetting,
                                                     ctx->headAimFlipped) ? 1 : 0),
                     BAR_SLOT_AIM, ctx->aimButtonHot, NULL);
    }

    // The ray's switch, past the keyboard, showing which way it is set
    if (ctx->rayButtonReady && view->barArea) {
        addBarButton(ctx, view, layers, &layers->rayButton,
                     BTN_CELL_RAY + (raySwitchOn(ctx->raySetting, ctx->rayFlipped) ? 1 : 0),
                     BAR_SLOT_RAY, ctx->rayButtonHot, NULL);
    }

    // The 3D switch, furthest out on the right, showing which way it is set.
    // Never ready in a session without stereo.
    if (ctx->stereoButtonReady && view->barArea) {
        addBarButton(ctx, view, layers, &layers->stereoButton,
                     BTN_CELL_STEREO + (ctx->stereoLive ? 1 : 0),
                     BAR_SLOT_STEREO, ctx->stereoButtonHot, NULL);
    }
}

// The prompt the exit button opens
static void addExitPromptLayer(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    // The prompt itself, on the pose frozen when it opened. Which sheet is
    // up is which of its buttons the ray is on, put up out of memory the
    // frame that changes. Sharpened like the grid, since what it carries is
    // text.
    float level = ctx->panelFades[FADE_EXIT].level;
    if (level > 0.0f && showExitSheet(ctx, ctx->exitHoverZone)) {
        quadLayer(&layers->exitPrompt, fadeNext(ctx, layers, FADE_EXIT, 1, level),
                  XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                  ctx->exitPromptSwapchain, EXIT_TEX_W, EXIT_TEX_H,
                  view->space, ctx->exitPose, ctx->exitW, ctx->exitH);
        pushLayer(ctx, layers, &layers->exitPrompt);
    }
}

// The report sheet, on the pose frozen when it opened, once Java has drawn it
// for this opening. Sharpened, since it is all text.
static void addReportLayer(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    float level = ctx->panelFades[FADE_REPORT].level;
    if (level > 0.0f && ctx->reportReady) {
        quadLayer(&layers->report, fadeNext(ctx, layers, FADE_REPORT, 1, level),
                  XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                  ctx->reportSwapchain, REPORT_TEX_W, REPORT_TEX_H, view->space,
                  ctx->reportPose, ctx->reportW, ctx->reportH);
        pushLayer(ctx, layers, &layers->report);
    }
}

// The hand lock hint, on the pose frozen when it opened, and the ring on the
// button under the ray in the hover ring's slot. Sharpened, since it is text.
static void addHandHintLayers(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    float level = ctx->panelFades[FADE_HINT].level;
    if (level <= 0.0f || !ctx->hintReady) {
        return;
    }
    quadLayer(&layers->hint, fadeNext(ctx, layers, FADE_HINT, 1, level),
              XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT, ctx->hintSwapchain,
              HINT_TEX_W, HINT_TEX_H, view->space, ctx->hintPose, ctx->hintW, ctx->hintH);
    pushLayer(ctx, layers, &layers->hint);

    int zone = ctx->hintHoverZone;
    if (!ctx->hintOpen || zone == HINT_ZONE_NONE || !ctx->outlineReady) {
        return;
    }
    float l = zone == HINT_ZONE_OK ? HINT_OK_L : HINT_NEVER_L;
    float r = zone == HINT_ZONE_OK ? HINT_OK_R : HINT_NEVER_R;
    Vec3 local;
    local.x = ((l + r) * 0.5f - 0.5f) * ctx->hintW;
    local.y = (0.5f - (HINT_BTN_T + HINT_BTN_B) * 0.5f) * ctx->hintH;
    local.z = 0.004f;
    XrCompositionLayerQuad* mark = &layers->cogMark[COG_OPTION_COUNT];
    int hintOutlineW = ctx->sessionKind == SESSION_KIND_DREAMA_HOST ? HOST_OUTLINE_TEX_W : OUTLINE_TEX;
    int hintOutlineH = ctx->sessionKind == SESSION_KIND_DREAMA_HOST ? HOST_OUTLINE_TEX_H : OUTLINE_TEX;
    quadLayerRect(mark, fadeNext(ctx, layers, FADE_HINT, 0, level),
                  XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT, ctx->outlineSwapchain,
                  0, 0, hintOutlineW, hintOutlineH, view->space, poseOffset(ctx->hintPose, local),
                  (r - l) * ctx->hintW * 1.04f, (HINT_BTN_B - HINT_BTN_T) * ctx->hintH * 1.12f);
    pushLayer(ctx, layers, mark);
}

// The environment grid and the rings on its hovered and chosen cells
static void addPickerLayers(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    // The environment grid, floating in front of the screen, with the
    // hovered and the chosen cell ringed
    float level = ctx->panelFades[FADE_PICKER].level;
    if (level > 0.0f && ctx->pickerReady) {
        float pickW, pickH;
        XrPosef pickPose = pickerPose(ctx, &pickW, &pickH);
        int effH = ctx->alphaBlendSupported ? PICKER_TEX_H : PICKER_BASE_TEX_H;
        // Bitmap rows are uploaded bottom-up, so hiding the bottom footer crops from y=PICKER_FOOTER_PX.
        int subY = ctx->alphaBlendSupported ? 0 : PICKER_FOOTER_PX;

        quadLayerRect(&layers->picker, fadeNext(ctx, layers, FADE_PICKER, 1, level),
                      XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT, ctx->pickerSwapchain,
                      0, subY, PICKER_TEX_W, effH, view->space, pickPose, pickW, pickH);
        pushLayer(ctx, layers, &layers->picker);

        if (ctx->outlineReady) {
            float cellW = pickW / (float)PICKER_COLS;
            float cellH = pickH * (float)PICKER_CELL_PX / (float)effH;
            // Hover rings the cell, the choice sits inside it, so both
            // read at once when the ray is over what is already selected
            int marks[2] = { ctx->pickerHover, ctx->pickerChoice };
            float scales[2] = { 1.0f, 0.84f };

            for (int m = 0; m < 2; m++) {
                int cell = marks[m];
                // A blank tile is not a cell, so nothing is ringed on one
                if (cell < 0 || cell >= ctx->pickerCells) {
                    continue;
                }
                int col = cell % PICKER_COLS;
                int row = cell / PICKER_COLS;
                // Down the texture past this band's header to the middle
                // of its row of cells
                float centreV = (row * PICKER_BAND_PX + PICKER_HEADER_PX
                                 + PICKER_CELL_PX * 0.5f) / (float)effH;
                Vec3 local;
                local.x = ((col + 0.5f) / PICKER_COLS - 0.5f) * pickW;
                local.y = (0.5f - centreV) * pickH;
                local.z = 0.004f;

                XrCompositionLayerQuad* mark = &layers->outline[m];
                quadLayer(mark, fadeNext(ctx, layers, FADE_PICKER, 0, level),
                          XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                          ctx->outlineSwapchain, OUTLINE_TEX, OUTLINE_TEX, view->space,
                          poseOffset(pickPose, local), cellW * scales[m], cellH * scales[m]);
                pushLayer(ctx, layers, mark);
            }

            // Highlight ring on the passthrough-window footer pill when hovered
            if (ctx->alphaBlendSupported && ctx->ptWinPickerHover >= 0 && ctx->pickerHover < 0) {
                float u0 = ctx->ptWinPickerHover == 0 ? PICKER_PT_TOGGLE_L : PICKER_PT_EDIT_L;
                float u1 = ctx->ptWinPickerHover == 0 ? PICKER_PT_TOGGLE_R : PICKER_PT_EDIT_R;
                float centreV = ((float)PICKER_BASE_TEX_H + (float)PICKER_FOOTER_PX * 0.5f)
                        / (float)effH;
                Vec3 local;
                local.x = (0.5f * (u0 + u1) - 0.5f) * pickW;
                local.y = (0.5f - centreV) * pickH;
                local.z = 0.004f;
                XrCompositionLayerQuad* mark = &layers->outline[0];
                quadLayer(mark, fadeNext(ctx, layers, FADE_PICKER, 0, level),
                          XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                          ctx->outlineSwapchain, OUTLINE_TEX, OUTLINE_TEX, view->space,
                          poseOffset(pickPose, local), (u1 - u0) * pickW,
                          ((float)(PICKER_FOOTER_PX - 14) / (float)effH) * pickH);
                pushLayer(ctx, layers, mark);
            }
        }
    }
}

// A ring over one cell of a row on the settings panel, the same trick the
// picker uses to mark cells without an upload
static void addCogRing(XrCtx* ctx, const FrameView* view, FrameLayers* layers,
                       XrCompositionLayerQuad* mark, int face, int row, int cell, int cells,
                       float scale) {
    float span = (COG_TRACK_R - COG_TRACK_L) / cells;
    Vec3 local;
    local.x = (COG_TRACK_L + (cell + 0.5f) * span - 0.5f) * ctx->cogW;
    local.y = (0.5f - cogRowV(face, row)) * ctx->cogH;
    local.z = 0.004f;
    quadLayer(mark, fadeNext(ctx, layers, FADE_COG, 0, ctx->panelFades[FADE_COG].level),
              XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
              ctx->outlineSwapchain, OUTLINE_TEX, OUTLINE_TEX, view->space,
              poseOffset(ctx->cogPose, local), span * ctx->cogW * scale,
              2.0f * cogCellHalf(face) * ctx->cogH * scale);
    pushLayer(ctx, layers, mark);
}

// The settings panel, the rings on its rows of cells, the thumbs on its
// sliders, and on the Room, Picture and Screen tabs the values beside them
static void addCogLayers(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    // The settings panel, at the pose it was opened with. The tab is a
    // choice of sheet, all kept since startup and put up out of memory the
    // frame the tab changes, and a room has its own. Sharpened: it carries
    // text.
    int art = cogArt(ctx);
    int face = cogFace(ctx);
    float level = ctx->panelFades[FADE_COG].level;
    if (level > 0.0f && showCogArt(ctx, art)) {
        quadLayer(&layers->cogPanel, fadeNext(ctx, layers, FADE_COG, 1, level),
                  XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                  ctx->cogPanelSwapchain, COG_TEX_W, COG_TEX_H, view->space,
                  ctx->cogPose, ctx->cogW, ctx->cogH);
        pushLayer(ctx, layers, &layers->cogPanel);

        // The time and the battery, on a strip just over the top edge, so a
        // long session has a clock somewhere without the stats up
        if (ctx->cogClockReady) {
            float stripW = (float)COG_CLOCK_TEX_W / (float)COG_TEX_W * ctx->cogW;
            float stripH = (float)COG_CLOCK_TEX_H / (float)COG_TEX_H * ctx->cogH;
            Vec3 local = { 0.0f, ctx->cogH * 0.5f + stripH * 0.75f, 0.0f };
            quadLayer(&layers->cogClock, fadeNext(ctx, layers, FADE_COG, 1, level),
                      XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                      ctx->cogClockSwapchain, COG_CLOCK_TEX_W, COG_CLOCK_TEX_H, view->space,
                      poseOffset(ctx->cogPose, local), stripW, stripH);
            pushLayer(ctx, layers, &layers->cogClock);
        }

        // The cells are drawn into the texture, so what is chosen and what is
        // under the ray are marks over them. On the display tab the choices
        // are one strip Java draws for every row at once, then a ring for the
        // hover.
        if (face == COG_TAB_DISPLAY) {
            if (ctx->cogMarksReady) {
                float stripW = (float)COG_MARKS_TEX_W / (float)COG_TEX_W;
                float stripH = (float)COG_MARKS_TEX_H / (float)COG_TEX_H;
                Vec3 local;
                local.x = (COG_MARKS_L + stripW * 0.5f - 0.5f) * ctx->cogW;
                local.y = (0.5f - (COG_MARKS_T + stripH * 0.5f)) * ctx->cogH;
                local.z = 0.003f;
                quadLayer(&layers->cogMarks, fadeNext(ctx, layers, FADE_COG, 0, level),
                          XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                          ctx->cogMarksSwapchain, COG_MARKS_TEX_W, COG_MARKS_TEX_H, view->space,
                          poseOffset(ctx->cogPose, local), stripW * ctx->cogW,
                          stripH * ctx->cogH);
                pushLayer(ctx, layers, &layers->cogMarks);
            }
            int option = ctx->cogHoverSlider;
            if (ctx->outlineReady && option >= 0 && option < COG_OPTION_COUNT
                    && ctx->cogHoverCell >= 0) {
                addCogRing(ctx, view, layers, &layers->cogMark[COG_OPTION_COUNT], face, option,
                           ctx->cogHoverCell, cogOptionCells(option), 1.12f);
            }
        }
        else if ((face == COG_FACE_ROOM || face == COG_TAB_3D || face == COG_TAB_ABOUT)
                && ctx->outlineReady) {
            // The Room, 3D and Stream tabs ring each live cell row in force
            // (and the hovered cell, if any).
            int marks = 0;
            int rowCount = cogTabRowCount(face);
            for (int row = 0; row < rowCount && marks < COG_OPTION_COUNT; row++) {
                if (cogRowIsTrack(face, row) || !cogRowLive(ctx, face, row)) {
                    continue;
                }
                int cell = cogCellInForce(ctx, face, row);
                if (cell >= 0) {
                    addCogRing(ctx, view, layers, &layers->cogMark[marks++], face, row, cell,
                               cogRowCells(face, row), 1.0f);
                }
            }
            int hoverRow = ctx->cogHoverSlider;
            if (hoverRow >= 0 && !cogRowIsTrack(face, hoverRow) && ctx->cogHoverCell >= 0) {
                addCogRing(ctx, view, layers, &layers->cogMark[COG_OPTION_COUNT], face,
                           hoverRow, ctx->cogHoverCell, cogRowCells(face, hoverRow), 1.12f);
            }
        }

        // A step button under the ray gets the same hover ring a cell does,
        // in the slot the cells' hover uses, since the ray is on one or the
        // other
        int stepRow = ctx->cogHoverSlider;
        if (ctx->outlineReady && ctx->cogHoverStep != 0 && stepRow >= 0
                && cogRowIsTrack(face, stepRow)) {
            float centre = ctx->cogHoverStep > 0 ? COG_TRACK_R - COG_CHEVRON_W * 0.5f
                                                 : COG_TRACK_L + COG_CHEVRON_W * 0.5f;
            Vec3 local;
            local.x = (centre - 0.5f) * ctx->cogW;
            local.y = (0.5f - cogRowV(face, stepRow)) * ctx->cogH;
            local.z = 0.004f;
            XrCompositionLayerQuad* mark = &layers->cogMark[COG_OPTION_COUNT];
            quadLayer(mark, fadeNext(ctx, layers, FADE_COG, 0, level),
                      XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                      ctx->outlineSwapchain, OUTLINE_TEX, OUTLINE_TEX, view->space,
                      poseOffset(ctx->cogPose, local), COG_CHEVRON_W * ctx->cogW * 1.12f,
                      2.0f * cogCellHalf(face) * ctx->cogH * 1.12f);
            pushLayer(ctx, layers, mark);
        }

        // The Room tab's percents, the Picture tab's values or head aim's on
        // the Screen tab, once the strip says what the rows do now. A strip
        // still showing another tab's or another room's values, or a value a
        // drag has just moved past, stays down until Java has drawn it again.
        if ((face == COG_FACE_ROOM || face == COG_TAB_PICTURE || face == COG_TAB_SCREEN)
                && ctx->cogReadoutReady) {
            int readouts[READOUT_VALUES];
            cogReadouts(ctx, readouts);
            if (readouts[0] >= 0
                    && memcmp(readouts, ctx->cogReadoutDrawn, sizeof(readouts)) == 0) {
                float stripW = (float)COG_READOUT_TEX_W / (float)COG_TEX_W;
                float stripH = (float)COG_READOUT_TEX_H / (float)COG_TEX_H;
                Vec3 local;
                local.x = (COG_READOUT_L + stripW * 0.5f - 0.5f) * ctx->cogW;
                local.y = (0.5f - (COG_READOUT_T + stripH * 0.5f)) * ctx->cogH;
                local.z = 0.003f;
                quadLayer(&layers->cogReadout, fadeNext(ctx, layers, FADE_COG, 1, level),
                          XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                          ctx->cogReadoutSwapchain, COG_READOUT_TEX_W, COG_READOUT_TEX_H,
                          view->space, poseOffset(ctx->cogPose, local), stripW * ctx->cogW,
                          stripH * ctx->cogH);
                pushLayer(ctx, layers, &layers->cogReadout);
            }
        }

        if (ctx->cogThumbReady) {
            float thumbSize = ctx->cogH * cogThumbSize(face);
            int rowCount = cogTabRowCount(face);
            for (int s = 0; s < rowCount; s++) {
                // No thumb on a row that cannot be dragged, or on a row of
                // cells, which has rings over it instead
                if (!cogRowLive(ctx, face, s) || !cogRowIsTrack(face, s)) {
                    continue;
                }
                float t = cogSliderValue(ctx, face, s);
                Vec3 local;
                local.x = (cogRunU(t) - 0.5f) * ctx->cogW;
                local.y = (0.5f - cogRowV(face, s)) * ctx->cogH;
                local.z = 0.004f;
                // Grows under the ray, the same feedback the buttons give,
                // though not while the ray is on a step button instead
                float grow = ((ctx->cogHoverSlider == s && ctx->cogHoverStep == 0)
                              || ctx->cogDragSlider == s) ? 1.25f : 1.0f;

                XrCompositionLayerQuad* thumb = &layers->cogThumb[s];
                quadLayer(thumb, fadeNext(ctx, layers, FADE_COG, 0, level),
                          XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                          ctx->cogThumbSwapchain, COG_THUMB_TEX, COG_THUMB_TEX, view->space,
                          poseOffset(ctx->cogPose, local), thumbSize * grow, thumbSize * grow);
                pushLayer(ctx, layers, thumb);
            }
        }
    }
}

// The keyboard and the ring on the key under the ray
static void addKeyboardLayers(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    // The keyboard, at the pose it was opened with, with the key under the
    // ray ringed. Sharpened, since it is all text. It stands down while a
    // modal is up rather than stacking under one: the two together would
    // crowd the runtime's layer ceiling, and the modal has the ray anyway.
    // The report sheet is the exception, being what it types into.
    float level = ctx->panelFades[FADE_KB].level;
    if (level > 0.0f && showKbSheet(ctx, ctx->kbState)) {
        quadLayer(&layers->kbPanel, fadeNext(ctx, layers, FADE_KB, 1, level),
                  XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                  ctx->kbPanelSwapchain, KB_TEX_W, KB_TEX_H, view->space,
                  ctx->kbPose, ctx->kbW, ctx->kbH);
        pushLayer(ctx, layers, &layers->kbPanel);

        if (ctx->outlineReady && ctx->kbHoverKey >= 0
                && ctx->kbHoverKey < ctx->kbKeyCount) {
            const float* r = &ctx->kbKeyRects[ctx->kbHoverKey * 4];
            Vec3 local;
            local.x = ((r[0] + r[2]) * 0.5f - 0.5f) * ctx->kbW;
            local.y = (0.5f - (r[1] + r[3]) * 0.5f) * ctx->kbH;
            local.z = 0.004f;
            // Swells while the trigger is held, which is the only press
            // feedback a quad layer can give
            float grow = ctx->kbKeyDown ? 1.12f : 1.0f;

            quadLayer(&layers->kbMark, fadeNext(ctx, layers, FADE_KB, 0, level),
                      XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                      ctx->outlineSwapchain, OUTLINE_TEX, OUTLINE_TEX, view->space,
                      poseOffset(ctx->kbPose, local), (r[2] - r[0]) * ctx->kbW * grow,
                      (r[3] - r[1]) * ctx->kbH * grow);
            pushLayer(ctx, layers, &layers->kbMark);
        }
    }
}

// The controller models' own projection layer, alpha blended over everything
// in the room before it: a controller is nearer than the picture and the
// panels, so it is drawn over them wherever the two cross, and the palette
// and the dock are in its depth so a hand behind them is hidden. World
// locked, with the poses its image was drawn from, the ray and its dot in it
// where the pass could draw them.
static void addModelLayer(XrCtx* ctx, FrameLayers* layers) {
    if (!overlayShowModelLayer(ctx->modelsShowing, ctx->modelRendered, ctx->passthrough)) {
        return;
    }
    XrCompositionLayerProjection* models = &layers->models;
    memset(models, 0, sizeof(*models));
    memset(layers->modelViews, 0, sizeof(layers->modelViews));
    models->type = XR_TYPE_COMPOSITION_LAYER_PROJECTION;
    models->layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    models->space = ctx->localSpace;
    models->viewCount = ROOM_EYES;
    models->views = layers->modelViews;
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        XrCompositionLayerProjectionView* projView = &layers->modelViews[eye];
        projView->type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
        projView->pose = ctx->modelViews[eye].pose;
        projView->fov = ctx->modelViews[eye].fov;
        projView->subImage.swapchain = ctx->modelSwapchain;
        projView->subImage.imageRect.offset.x = eye * ctx->modelEyeWidth;
        projView->subImage.imageRect.offset.y = 0;
        projView->subImage.imageRect.extent.width = ctx->modelEyeWidth;
        projView->subImage.imageRect.extent.height = ctx->modelEyeHeight;
        projView->subImage.imageArrayIndex = 0;
    }
    layers->modelsCarryPointer = ctx->modelImagePointer ? 1 : 0;
    uint32_t before = layers->count;
    pushLayer(ctx, layers, models);
    layers->modelsUp = layers->count > before;
    if (!layers->modelsUp) {
        layers->modelsCarryPointer = 0;
    }
}

// The ray, its dot and the near panels' depth this frame, from where the
// input pass left the ray and the palette: worked out once, before the
// models' pass, which draws them into its image where it can (xr_model.c,
// xr_pointer_geom.h), and read again by the quads, which draw them where it
// cannot (addPointerLayers)
static void buildPointerScene(XrCtx* ctx, const FrameView* view) {
    PointerScene* sc = &ctx->pointerScene;
    memset(sc, 0, sizeof(*sc));
    sc->headPose.orientation.w = 1.0f;
    sc->inHeadFrame = view->space == ctx->viewSpace;
    sc->placed = !sc->inHeadFrame || ctx->headWorldPoseValid;
    if (sc->inHeadFrame && ctx->headWorldPoseValid) {
        sc->headPose = ctx->headWorldPose;
    }

    int hasPal = sessionHasPalette(ctx);
    // The beam goes when the ray is switched off, the hands' as well, unless
    // a panel is up or C5 screen adjust is active. Only the beam: the dot stays.
    int beamShown = rayDrawn(ctx->raySetting, ctx->rayFlipped,
                             panelUp(ctx) || (hasPal && ctx->screenAdjustActive));
    if (beamShown != ctx->rayDrawnSaid) {
        if (ctx->rayDrawnSaid >= 0 || !beamShown) {
            LOGI("ray %s", beamShown ? (raySwitchOn(ctx->raySetting, ctx->rayFlipped)
                                        ? "drawn" : "drawn while a panel is up")
                                     : "hidden, the dot stays");
        }
        ctx->rayDrawnSaid = beamShown;
    }

    if (ctx->beamVisible && !ctx->beamGaze && ctx->pointerArtReady) {
        Vec3 start = { ctx->beamStart.x, ctx->beamStart.y, ctx->beamStart.z };
        Vec3 end = { ctx->beamEnd.x, ctx->beamEnd.y, ctx->beamEnd.z };
        Vec3 head = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
        Vec3 along = vecSub(end, start);
        float length = sqrtf(vecDot(along, along));
        int nearPalette = hasPal && ctx->paletteNearRayActive
                && (ctx->hoverKind == HOVER_PALETTE || ctx->hoverKind == HOVER_PALETTE_DEADZONE);
        float minBeamLen = nearPalette ? 0.015f : 0.10f;
        sc->start = start;
        sc->end = end;
        sc->head = head;
        sc->nearPalette = nearPalette;
        sc->beamWidthM = nearPalette ? ctx->beamWidth * PALETTE_NEAR_BEAM_WIDTH_SCALE
                                     : ctx->beamWidth;
        sc->beam = length > minBeamLen && beamShown && !ctx->beamDotOnly
                && !(nearPalette && ctx->paletteHit.isPoke);
        // The palette's near ray dims toward the panel as its strip of art
        // does; any other comes in off the hand, runs at full light into the
        // dot, and aimed at nothing fades out over its far end
        sc->profile = nearPalette
                ? pointerNearBeamProfile(length, PTR_NEAR_BEAM_START_FRAC,
                                         PALETTE_NEAR_BEAM_TIP_ALPHA)
                : pointerBeamProfile(length, ctx->beamFree,
                                     ctx->localMedia && immersiveActive(ctx));

        // Cursor sits just off the surface facing the viewer, which works
        // on the cylinder as well as the flat screen. In G5b near-ray mode,
        // the 0.6 cm dot sits flush on the palette plane instead.
        if (!ctx->beamFree) {
            sc->dot = 1;
            if (nearPalette && ctx->palettePose.visible) {
                sc->paletteDot = 1;
                sc->dotSizeM = PALETTE_NEAR_CURSOR_M;
                sc->dotPose = pointerPaletteDotPose(end, ctx->palettePose.pose.orientation,
                                                    PTR_PALETTE_DOT_LIFT_M);
            }
            else {
                // C5: During screen adjust the cursor dot scales like a real physical object
                // (1.5 cm at 2 m, min 0.35 deg); otherwise constant angular width.
                Vec3 toHeadDot = vecSub(head, end);
                float away = sqrtf(vecDot(toHeadDot, toHeadDot));
                sc->dotSizeM = (hasPal && ctx->screenAdjustActive)
                        ? pointerDotSizeAdjust(away) : pointerDotSize(away);
                if (fabsf(sc->dotSizeM - ctx->dotSizeSaid) > 0.2f * ctx->dotSizeSaid) {
                    LOGI("cursor dot %.1f cm across at %.2f m", sc->dotSizeM * 100.0f, away);
                    ctx->dotSizeSaid = sc->dotSizeM;
                }
                sc->dotPose = pointerDotPose(end, head, PTR_DOT_LIFT_M);
            }
        }
    }

    // The palette, held or pinned, and the strip over it (transport dock in local playback,
    // session strip in Dreama Host): the panels near enough to have a hand behind them
    int paletteUp = paletteShowLayer(hasPal, ctx->palettePose.visible,
                                     ctx->paletteArtReady, ctx->palettePose.alpha)
            && ctx->paletteSwapchain != XR_NULL_HANDLE;
    if (sc->placed && pointerProxyShown(paletteUp, ctx->palettePose.alpha,
                                        ctx->palettePose.dimFallback)) {
        float s = ctx->palettePose.scale > 0.5f ? ctx->palettePose.scale : 1.0f;
        float palW = paletteWidthM(&ctx->palette) * s;
        float palH = paletteHeightM(&ctx->palette) * s;
        sc->proxy[sc->proxyCount++] = pointerPaletteProxy(ctx->palettePose.pose, palW, palH,
                                                          PALETTE_CORNER_PX, PALETTE_TEX_W);
        if (paletteDockShown(ctx)) {
            float dockH = paletteDockHeightM(&ctx->palette) * s;
            Vec3 up = { 0.0f, 0.5f * (palH + dockH), 0.0f };
            sc->proxy[sc->proxyCount++] = pointerDockProxy(
                    poseOffset(ctx->palettePose.pose, up), palW, dockH, DOCK_TEX_W, DOCK_TEX_H,
                    DOCK_GAP_H, PTR_DOCK_CARD_RADIUS_PX);
        }
    }
}

// The laser and the cursor at the end of it as two quad layers, over the
// models' layer, where that layer does not draw them itself
static void addPointerLayers(XrCtx* ctx, const FrameView* view, FrameLayers* layers) {
    const PointerScene* sc = &ctx->pointerScene;
    if (pointerInModels(layers->modelsUp, layers->modelsCarryPointer)) {
        return;
    }

    // Submitted last so they sit over the picture. Two quad layers, so this
    // costs no drawing at all: the art was uploaded once and the compositor
    // places it from these poses.
    if (sc->beam) {
        if (sc->nearPalette) {
            // Q8/S9 (§6.3): Orientation-independent near-ray beam — quad +X runs explicitly
            // from start (hand) to end (panel tip) while the strip is Y-symmetric, so any
            // runtime vertical texture flip leaves the hand->tip 10% fade bit-identical.
            XrPosef beamPose;
            float quadW = 0.0f, quadH = 0.0f;
            paletteBuildNearBeamQuad(sc->start, sc->end, sc->head, sc->beamWidthM, &beamPose,
                                     &quadW, &quadH);
            quadLayer(&layers->beam, NULL, XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                      ctx->pointerSwapchain, PTR_TEX_W, PTR_NEAR_BEAM_H, view->space,
                      beamPose, quadW, quadH);
            layers->beam.subImage.imageRect.offset.y = PTR_NEAR_BEAM_Y;
        }
        else {
            // A quad has one orientation, so the ribbon is turned to face the
            // head (pointerBeamSide). This used to give up looking along the
            // line of sight, which is why the ray vanished over the lower half
            // of the screen.
            Vec3 along = vecSub(sc->end, sc->start);
            float length = sqrtf(vecDot(along, along));
            Vec3 mid = { (sc->start.x + sc->end.x) * 0.5f, (sc->start.y + sc->end.y) * 0.5f,
                         (sc->start.z + sc->end.z) * 0.5f };
            Vec3 beamY = vecNorm(along);
            Vec3 beamX = pointerBeamSide(sc->start, sc->end, sc->head);
            Vec3 beamZ = vecCross(beamX, beamY);
            XrPosef beamPose = { quatFromBasis(beamX, beamY, beamZ), { mid.x, mid.y, mid.z } };
            quadLayer(&layers->beam, NULL, XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                      ctx->pointerSwapchain, PTR_TEX_W, PTR_BEAM_H, view->space, beamPose,
                      sc->beamWidthM, length);
            layers->beam.subImage.imageRect.offset.y = 0;
        }
        pushLayer(ctx, layers, &layers->beam);
    }

    if (sc->dot) {
        quadLayer(&layers->dot, NULL, XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                  ctx->pointerSwapchain, PTR_TEX_W, PTR_DOT_H, view->space, sc->dotPose,
                  sc->dotSizeM, sc->dotSizeM);
        // The dot is the strip under the beam in the swapchain they share
        layers->dot.subImage.imageRect.offset.y = PTR_BEAM_H;
        pushLayer(ctx, layers, &layers->dot);
    }
}

// The toast, hung off the eyes ahead and a little below where they look, so
// it reads wherever the picture is and never covers its middle. Nothing hit
// tests it: a press aimed through it lands on whatever is behind. It shows
// while the notice it was drawn for is the one up, and fades out after. A
// screen nearer than it brings it in ahead of the picture, the same size to the
// eye.
static void addToastLayer(XrCtx* ctx, FrameLayers* layers, int64_t now,
                          float screenViewerDistM) {
    int imm = immersiveActive(ctx);
    int dmActive = ctx->localMedia && ctx->lastDanmakuAvoidance.active;
    int dmEffPos = ctx->lastDanmakuAvoidance.effectivePos;
    float dmTopElev = ctx->lastDanmakuAvoidance.topElevDeg;
    float dmBotElev = ctx->lastDanmakuAvoidance.botElevDeg;
    int subActive = ctx->localMedia && ctx->lastSubtitleLayoutValid
            && ctx->subtitlePosMode == SUBTITLE_POS_BELOW
            && (ctx->subtitleTrackActive || ctx->subtitleVisible);
    int subBelowActive = subActive && ctx->lastSubtitleLayout.placedBelow;
    float subSlotBotElev = ctx->lastSubtitleLayout.slotBotElevDeg;
    int subAboveActive = subActive && ctx->lastSubtitleLayout.fallbackAbove;
    float subAboveTopElev = ctx->lastSubtitleLayout.contentTopElevDeg;
    float scrVFov = ctx->lastScreenVFovDeg > 2.0f ? ctx->lastScreenVFovDeg : 28.125f;
    int anyReadout = ctx->screenAdjustActive || ctx->dmZoneDrag.active;

    // §6.7, §6.12, §6.13, T2 & U5: screen-adjust / danmaku-zone readout reuses the toast
    // swapchain/slot at exact spec dimensions (960x112 sub-region, 24 deg x 2.8 deg),
    // clearing BOTH the below-screen subtitle slot and any BELOW danmaku strip, and staying
    // latched at the elevation chosen at the start of the adjust gesture (zero mid-gesture jump).
    int readoutUp = screenShowReadoutLayer(sessionHasPalette(ctx), anyReadout,
                                           ctx->toastArtReady, ctx->toastDrawnKind);
    float readoutElevDeg = overlayStepReadoutElevDeg(
            &ctx->toastPlacement, anyReadout || readoutUp,
            dmActive, dmEffPos, dmTopElev, dmBotElev,
            subBelowActive, subSlotBotElev, subAboveActive, subAboveTopElev,
            scrVFov, SCREEN_READOUT_DROP_DEG, SCREEN_READOUT_FOV_H_DEG * 0.5f);
    if (readoutUp) {
        fadeStep(&ctx->toastFade, 1, now, ctx->fadeNs, ctx->colorScaleSupported);
        float level = ctx->toastFade.level;
        if (level <= 0.0f) {
            return;
        }
        XrPosef pose;
        memset(&pose, 0, sizeof(pose));
        pose.orientation.w = 1.0f;
        // Sized by its angles, so out at the panel it is as big to the eye
        float dist = imm ? immersiveUiDistM(ctx)
                         : screenHeadUiDistM(SCREEN_READOUT_DIST_M, screenViewerDistM);
        pose.position.y = dist * tanf(readoutElevDeg * (float)M_PI / 180.0f);
        pose.position.z = -dist;
        float w = 2.0f * dist * tanf(SCREEN_READOUT_FOV_W_DEG * (float)M_PI / 360.0f);
        float h = 2.0f * dist * tanf(SCREEN_READOUT_FOV_H_DEG * (float)M_PI / 360.0f);
        quadLayerRect(&layers->toast, fadeNext(ctx, layers, FADE_SLOT_TOAST, 1, level),
                      XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT, ctx->toastSwapchain,
                      0, 0, READOUT_TEX_W, READOUT_TEX_H, ctx->viewSpace, pose, w, h);
        pushLayer(ctx, layers, &layers->toast);
        return;
    }
    int noticeMatch = ctx->toastDrawnKind == ctx->notices.current.kind
            && ctx->toastDrawnArg == ctx->notices.current.arg;
    int shown = screenShowNoticeToastLayer(sessionHasPalette(ctx), anyReadout,
                                           ctx->toastArtReady, ctx->toastDrawnKind,
                                           noticeShowing(&ctx->notices, now), noticeMatch);
    fadeStep(&ctx->toastFade, shown, now, ctx->fadeNs, ctx->colorScaleSupported);
    float level = ctx->toastFade.level;
    int toastVisible = (level > 0.0f && ctx->toastArtReady
            && ctx->toastDrawnKind != TOAST_SCREEN_READOUT
            && ctx->toastDrawnKind != TOAST_DMZONE_READOUT) ? 1 : 0;
    // Round the viewer as far as the panel, the eyes staying where the picture
    // has them, and the same size to the eye
    float toastDist = imm ? immersiveUiDistM(ctx)
                          : screenHeadUiDistM(TOAST_DISTANCE_M, screenViewerDistM);
    float toastW = imm ? immersiveHeadUiWidthM(TOAST_W_M, TOAST_DISTANCE_M, toastDist)
                       : TOAST_W_M * (toastDist / TOAST_DISTANCE_M);
    float toastH = toastW * (float)TOAST_TEX_H / (float)TOAST_TEX_W;
    float toastHalfH = atanf((toastH * 0.5f) / toastDist) * (180.0f / (float)M_PI);
    float defaultToastDropDeg = atan2f(TOAST_DROP_M, TOAST_DISTANCE_M) * (180.0f / (float)M_PI);
    float elevDeg = overlayStepNoticeToastElevDeg(
            &ctx->toastPlacement, toastVisible, (toastVisible && !shown) ? 1 : 0,
            ctx->toastDrawnKind, ctx->toastDrawnArg,
            dmActive, dmEffPos, dmTopElev, dmBotElev,
            subBelowActive, subSlotBotElev, subAboveActive, subAboveTopElev,
            scrVFov, defaultToastDropDeg, toastHalfH);
    if (!toastVisible) {
        return;
    }
    XrPosef pose;
    memset(&pose, 0, sizeof(pose));
    pose.orientation.w = 1.0f;
    pose.position.y = toastDist * tanf(elevDeg * (float)M_PI / 180.0f);
    pose.position.z = -toastDist;
    quadLayer(&layers->toast, fadeNext(ctx, layers, FADE_SLOT_TOAST, 1, level),
              XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT, ctx->toastSwapchain,
              TOAST_TEX_W, TOAST_TEX_H, ctx->viewSpace, pose, toastW, toastH);
    pushLayer(ctx, layers, &layers->toast);
}

// Steps each panel's fade toward whether it is showing. A panel opening takes
// any other still on its way out away at once, so two are never up together,
// and the keyboard stands down at once for a modal the way it always has.
static void stepPanelFades(XrCtx* ctx, int64_t now) {
    static const char* const NAMES[FADE_PANELS] = {
        "settings panel", "picker", "keyboard", "exit prompt", "report sheet", "hand lock hint"
    };
    int modal = ctx->pickerOpen || ctx->cogOpen || ctx->exitConfirmOpen || ctx->reportOpen
            || ctx->hintOpen;
    int shown[FADE_PANELS];
    shown[FADE_COG] = ctx->cogOpen;
    shown[FADE_PICKER] = ctx->pickerOpen;
    // Up under the report sheet, which is what it types into
    shown[FADE_KB] = ctx->kbOpen && (!modal || ctx->reportOpen);
    shown[FADE_EXIT] = ctx->exitConfirmOpen;
    shown[FADE_REPORT] = ctx->reportOpen;
    shown[FADE_HINT] = ctx->hintOpen;
    ctx->panelFadingOut = 0;
    for (int p = 0; p < FADE_PANELS; p++) {
        Fade* fade = &ctx->panelFades[p];
        if (modal && !shown[p]) {
            fade->level = 0.0f;
            fade->running = 0;
        }
        int landed = fadeStep(fade, shown[p], now, ctx->fadeNs, ctx->colorScaleSupported);
        if (landed != FADE_NONE) {
            LOGI("%s faded %s over %ld ms, %d frames", NAMES[p],
                 landed == FADE_IN_DONE ? "in" : "out", (long)((now - fade->fromNs) / 1000000L),
                 fade->frames);
        }
        if (!shown[p] && fade->level > 0.0f) {
            ctx->panelFadingOut = 1;
        }
    }
    // The hand lock hint is shown at most once per session; free its swapchain
    // as soon as it finishes fading out.
    if (ctx->hintShown && !ctx->hintOpen && ctx->panelFades[FADE_HINT].level <= 0.0f
            && ctx->hintSwapchain != XR_NULL_HANDLE) {
        destroyArtSwapchain(ctx, &ctx->hintSwapchain, &ctx->hintImages);
        ctx->hintImageCount = 0;
        ctx->hintReady = 0;
    }
}

// What the splash is still waiting on: the panels' art, the room the picker
// is on built and drawn, and the depth model's first map, each only where it
// is wanted at all. A room that failed or a model that gave up is not waited
// on, since nothing more is coming from either.
static int splashWaiting(XrCtx* ctx) {
    int waiting = 0;
    if (!ctx->panelArtArrived) {
        waiting |= SPLASH_WAIT_PANELS;
    }
    // Whether the picture goes round the viewer or on the screen, which a file
    // whose shape only its tracks say is not known at once
    if (immersivePictureHidden(ctx)) {
        waiting |= SPLASH_WAIT_SHAPE;
    }
    // A room is not drawn under a picture round the viewer, so it is not
    // waited on either
    int style = immersiveActive(ctx) ? 0 : roomEffective(ctx);
    if (style > 0 && !ctx->roomFailed
            && !(ctx->roomRendered && ctx->roomBuiltStyle == style)) {
        waiting |= SPLASH_WAIT_ROOM;
    }
    if (ctx->stereoMode == DEPTH_MODE_MODEL && ctx->stereoLive
            && ctx->stereoSourceFormat == STEREO_SRC_AUTO
            && atomic_load_explicit(&ctx->depthMapsStaged, memory_order_relaxed) == 0
            && !atomic_load_explicit(&ctx->depthGaveUp, memory_order_relaxed)) {
        waiting |= SPLASH_WAIT_DEPTH;
    }
    return waiting;
}

// The line that says when the splash went and why: the floor, everything
// being ready, or the ceiling with whatever it was still waiting on
static void logSplashLift(XrCtx* ctx) {
    static const char* const NAMES[SPLASH_WAIT_KINDS] = {
        "panels", "room", "depth model", "picture's shape"
    };
    long upMs = (long)((ctx->splash.liftNs - ctx->splash.firstNs) / 1000000L);
    char parts[200];
    parts[0] = '\0';
    for (int i = 0; i < SPLASH_WAIT_KINDS; i++) {
        int wanted = i == 0 || (i == 1 && roomEffective(ctx) > 0)
                || (i == 2 && ctx->stereoMode == DEPTH_MODE_MODEL)
                || (i == 3 && ctx->imm.holdSeen);
        if (!wanted) {
            continue;
        }
        size_t used = strlen(parts);
        if (ctx->splashReadyMs[i] >= 0) {
            snprintf(parts + used, sizeof(parts) - used, "%s%s at %d ms", used > 0 ? ", " : "",
                     NAMES[i], ctx->splashReadyMs[i]);
        }
        else {
            snprintf(parts + used, sizeof(parts) - used, "%s%s not ready", used > 0 ? ", " : "",
                     NAMES[i]);
        }
    }
    const char* why = ctx->splash.waitingAtLift != 0 ? "the ceiling"
            : upMs <= SPLASH_FLOOR_NS / 1000000L + 50 ? "the floor" : "ready";
    LOGEV("splash lifted after %ld ms (%s): %s, %s", upMs, why, parts,
          ctx->colorScaleSupported ? "fading" : "cut");
}

// One frame of the splash: what has become ready since the last, and whether
// it lifts now
static void stepSplash(XrCtx* ctx, int64_t now) {
    if (ctx->splash.phase == SPLASH_GONE) {
        return;
    }
    int waiting = splashWaiting(ctx);
    if (ctx->splash.firstNs != 0) {
        int bits[SPLASH_WAIT_KINDS] = {
            SPLASH_WAIT_PANELS, SPLASH_WAIT_ROOM, SPLASH_WAIT_DEPTH, SPLASH_WAIT_SHAPE
        };
        for (int i = 0; i < SPLASH_WAIT_KINDS; i++) {
            if (ctx->splashReadyMs[i] < 0 && !(waiting & bits[i])) {
                ctx->splashReadyMs[i] = (int)((now - ctx->splash.firstNs) / 1000000L);
            }
        }
    }
    int64_t fadeNs = ctx->colorScaleSupported ? 2 * ctx->fadeNs : 0;
    int phase = ctx->splash.phase;
    if (splashStep(&ctx->splash, now, waiting, fadeNs)) {
        logSplashLift(ctx);
    }
    if (phase == SPLASH_FADING && ctx->splash.phase == SPLASH_GONE) {
        LOGI("splash gone, faded over %ld ms", (long)((now - ctx->splash.liftNs) / 1000000L));
    }
    if (phase != SPLASH_GONE && ctx->splash.phase == SPLASH_GONE
            && ctx->splashSwapchain != XR_NULL_HANDLE) {
        // The launch splash is never shown again this session; release its
        // swapchain immediately to keep live swapchain count well below runtime caps.
        destroyArtSwapchain(ctx, &ctx->splashSwapchain, &ctx->splashImages);
        ctx->splashImageCount = 0;
        ctx->splashArtReady = 0;
        LOGEV("splash swapchain released, swapchains alive %d", ctx->swapchainsAlive);
    }
}

// The splash, locked to the head and in front of everything: the ground, a
// quad wider than any view cut from the square under the sheet's rows, and
// the sheet itself on the row for the wedges open now. While it is fully up
// it is all the frame carries.
static void addSplashLayers(XrCtx* ctx, FrameLayers* layers, int64_t now) {
    if (ctx->splash.phase == SPLASH_GONE || !ctx->splashArtReady) {
        return;
    }
    float level = splashLevel(&ctx->splash, now, 2 * ctx->fadeNs);
    const void* next = fadeNext(ctx, layers, FADE_SLOT_SPLASH, 0, level);
    XrPosef pose;
    memset(&pose, 0, sizeof(pose));
    pose.orientation.w = 1.0f;

    pose.position.z = -SPLASH_GROUND_DISTANCE_M;
    quadLayer(&layers->splashGround, next, XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
              ctx->splashSwapchain, SPLASH_TEX_W, SPLASH_TEX_H, ctx->viewSpace, pose,
              SPLASH_GROUND_M, SPLASH_GROUND_M);
    // The ground's square arrives as the bottom left of the image
    XrRect2Di* ground = &layers->splashGround.subImage.imageRect;
    ground->offset.x = SPLASH_GROUND_INSET;
    ground->offset.y = SPLASH_GROUND_INSET;
    ground->extent.width = SPLASH_GROUND_PX - 2 * SPLASH_GROUND_INSET;
    ground->extent.height = SPLASH_GROUND_PX - 2 * SPLASH_GROUND_INSET;
    pushLayer(ctx, layers, &layers->splashGround);

    // The rows were drawn top down and arrive bottom up
    int row = splashWedges(&ctx->splash, now);
    if (row != ctx->splashWedgesShown) {
        ctx->splashWedgesShown = row;
        LOGI("splash wedges %d at %ld ms", row, (long)((now - ctx->splash.firstNs) / 1000000L));
    }
    pose.position.z = -SPLASH_SHEET_DISTANCE_M;
    quadLayer(&layers->splashSheet, next, XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
              ctx->splashSwapchain, SPLASH_TEX_W, SPLASH_ROW_H, ctx->viewSpace, pose,
              SPLASH_SHEET_W_M, SPLASH_SHEET_W_M * SPLASH_ROW_H / SPLASH_TEX_W);
    layers->splashSheet.subImage.imageRect.offset.y = SPLASH_TEX_H - (row + 1) * SPLASH_ROW_H;
    pushLayer(ctx, layers, &layers->splashSheet);
}

// Lightweight IPD lookup in viewSpace so safe disparity clamping knows the
// headset's real interocular distance even when no projection layer is active.
static void refreshEyeSeparationIfNeeded(XrCtx* ctx, int64_t now) {
    if (!ctx->shouldRender || ctx->predictedDisplayTime <= 0 || ctx->viewSpace == XR_NULL_HANDLE) {
        return;
    }
    if (ctx->eyeSeparationValid && (now - ctx->lastIpdLocateNs) < 5000000000LL) {
        return;
    }
    ctx->lastIpdLocateNs = now;
    XrViewLocateInfo info = { XR_TYPE_VIEW_LOCATE_INFO };
    info.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    info.displayTime = ctx->predictedDisplayTime;
    info.space = ctx->viewSpace;
    XrViewState state = { XR_TYPE_VIEW_STATE };
    XrView views[ROOM_EYES];
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        memset(&views[eye], 0, sizeof(views[eye]));
        views[eye].type = XR_TYPE_VIEW;
    }
    uint32_t count = 0;
    if (XR_SUCCEEDED(xrLocateViews(ctx->session, &info, &state, ROOM_EYES, &count, views))
            && count >= ROOM_EYES
            && (state.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) != 0) {
        updateEyeSeparationFromViews(ctx, views);
    }
}

static int64_t layerPixelArea(const XrCompositionLayerBaseHeader* base) {
    if (base == NULL) {
        return 0;
    }
    if (base->type == XR_TYPE_COMPOSITION_LAYER_QUAD) {
        const XrCompositionLayerQuad* q = (const XrCompositionLayerQuad*)base;
        return (int64_t)q->subImage.imageRect.extent.width
                * (int64_t)q->subImage.imageRect.extent.height;
    }
    if (base->type == XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR) {
        const XrCompositionLayerCylinderKHR* c = (const XrCompositionLayerCylinderKHR*)base;
        return (int64_t)c->subImage.imageRect.extent.width
                * (int64_t)c->subImage.imageRect.extent.height;
    }
    if (base->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
        const XrCompositionLayerProjection* p = (const XrCompositionLayerProjection*)base;
        int64_t sum = 0;
        for (uint32_t i = 0; i < p->viewCount; i++) {
            sum += (int64_t)p->views[i].subImage.imageRect.extent.width
                    * (int64_t)p->views[i].subImage.imageRect.extent.height;
        }
        return sum;
    }
    return 0;
}

static void computeSubmittedLayerAreas(const FrameLayers* layers,
                                       int64_t* outVideoPx, int64_t* outDanmakuPx,
                                       int64_t* outPanelPx) {
    int64_t vid = 0, dm = 0, pnl = 0;
    for (uint32_t i = 0; i < layers->count; i++) {
        const XrCompositionLayerBaseHeader* h = layers->order[i];
        int64_t area = layerPixelArea(h);
        if (h == (const XrCompositionLayerBaseHeader*)&layers->video[0]
                || h == (const XrCompositionLayerBaseHeader*)&layers->video[1]
                || h == (const XrCompositionLayerBaseHeader*)&layers->cylinder[0]
                || h == (const XrCompositionLayerBaseHeader*)&layers->cylinder[1]) {
            vid += area;
        }
        else if (layers->slotKind[i] == OVERLAY_SLOT_DANMAKU
                || layers->slotKind[i] == OVERLAY_SLOT_DANMAKU_SHADOW) {
            dm += area;
        }
        else {
            pnl += area;
        }
    }
    *outVideoPx = vid;
    *outDanmakuPx = dm;
    *outPanelPx = pnl;
}

static inline void stageStatAdd(FrameStageStatNs* s, int64_t ns) {
    if (ns < 0) {
        ns = 0;
    }
    s->sumNs += ns;
    if (ns > s->maxNs) {
        s->maxNs = ns;
    }
}

static void recordFrameStageProf(XrCtx* ctx, int64_t now,
                                 int64_t latchNs, int64_t warpNs,
                                 int64_t dmNs, int64_t restNs, int64_t endNs,
                                 const FrameLayers* layers,
                                 int didWarp, int didNewVideoFrame) {
    FrameStageProf* p = &ctx->frameProf;
    if (p->windowStartNs == 0) {
        p->windowStartNs = now;
    }
    p->frames++;
    stageStatAdd(&p->wait, p->curWaitNs);
    stageStatAdd(&p->waitToBegin, p->curWaitToBeginNs);
    stageStatAdd(&p->latch, latchNs);
    stageStatAdd(&p->warp, warpNs);
    stageStatAdd(&p->danmaku, dmNs);
    stageStatAdd(&p->rest, restNs);
    stageStatAdd(&p->endFrame, endNs);

    long lc = (long)layers->count;
    p->layerCountSum += lc;
    if (lc > p->layerCountMax) {
        p->layerCountMax = lc;
    }
    int64_t vidPx = 0, dmPx = 0, pnlPx = 0;
    computeSubmittedLayerAreas(layers, &vidPx, &dmPx, &pnlPx);
    p->videoAreaSumPx += vidPx;
    p->danmakuAreaSumPx += dmPx;
    p->panelAreaSumPx += pnlPx;

    if (ctx->shouldRender && ctx->everRendered) {
        if (didWarp) {
            p->warpRendered++;
        }
        else {
            p->warpReused++;
        }
        if (didNewVideoFrame) {
            if (p->haveVideoFrame && p->curVideoHoldRefreshes > 0) {
                int bin = p->curVideoHoldRefreshes - 1;
                if (bin >= FRAME_CADENCE_BINS) {
                    bin = FRAME_CADENCE_BINS - 1;
                }
                p->cadenceHist[bin]++;
            }
            p->curVideoHoldRefreshes = 1;
            p->haveVideoFrame = 1;
        }
        else if (p->haveVideoFrame) {
            p->curVideoHoldRefreshes++;
        }
    }

#ifdef XR_DEBUG_KNOBS
    if (now - p->windowStartNs >= FRAME_PROF_LOG_NS && p->frames > 0) {
        double nf = (double)p->frames;
        double gWarpRf = p->gpuWarpNs / nf / 1e6;
        double gDepthRf = p->gpuDepthNs / nf / 1e6;
        double gDmRf = p->gpuDanmakuNs / nf / 1e6;
        double gOtherRf = p->gpuOtherNs / nf / 1e6;
        double gSumRf = gWarpRf + gDepthRf + gDmRf + gOtherRf;
        double gWarpRun = p->gpuWarpFrames > 0 ? (p->gpuWarpNs / (double)p->gpuWarpFrames / 1e6) : 0.0;
        double gDepthRun = p->gpuDepthFrames > 0 ? (p->gpuDepthNs / (double)p->gpuDepthFrames / 1e6) : 0.0;
        double gDmRun = p->gpuDanmakuFrames > 0 ? (p->gpuDanmakuNs / (double)p->gpuDanmakuFrames / 1e6) : 0.0;
        double gOtherRun = p->gpuOtherFrames > 0 ? (p->gpuOtherNs / (double)p->gpuOtherFrames / 1e6) : 0.0;

        LOGEV("frame stages: frames=%ld wait=%.2f/%.2f w2b=%.2f/%.2f latch=%.2f/%.2f "
              "warp=%.2f/%.2f dm=%.2f/%.2f rest=%.2f/%.2f end=%.2f/%.2f ms "
              "gpu(warp=%.2f/%.2f depth=%.2f/%.2f dm=%.2f/%.2f other=%.2f/%.2f sum=%.2f) ms "
              "layers=%.1f/%ld area_mp(vid=%.2f dm=%.2f rest=%.2f) "
              "warp=%ld/%ld dm_reuse=%ld cadence=1:%ld,2:%ld,3:%ld,4:%ld,5+:%ld "
              "art_drain=%ld total=%.2f max=%.2f ms over=%ld",
              p->frames,
              p->wait.sumNs / nf / 1e6, p->wait.maxNs / 1e6,
              p->waitToBegin.sumNs / nf / 1e6, p->waitToBegin.maxNs / 1e6,
              p->latch.sumNs / nf / 1e6, p->latch.maxNs / 1e6,
              p->warp.sumNs / nf / 1e6, p->warp.maxNs / 1e6,
              p->danmaku.sumNs / nf / 1e6, p->danmaku.maxNs / 1e6,
              p->rest.sumNs / nf / 1e6, p->rest.maxNs / 1e6,
              p->endFrame.sumNs / nf / 1e6, p->endFrame.maxNs / 1e6,
              gWarpRf, gWarpRun, gDepthRf, gDepthRun,
              gDmRf, gDmRun, gOtherRf, gOtherRun, gSumRf,
              p->layerCountSum / nf, p->layerCountMax,
              p->videoAreaSumPx / nf / 1e6,
              p->danmakuAreaSumPx / nf / 1e6,
              p->panelAreaSumPx / nf / 1e6,
              p->warpRendered, p->warpReused, p->dmReused,
              p->cadenceHist[0], p->cadenceHist[1], p->cadenceHist[2],
              p->cadenceHist[3], p->cadenceHist[4],
              p->artDrainWindows, p->artDrainTotalNs / 1e6, p->artDrainMaxNs / 1e6,
              p->artDrainOver);

        int hold = p->curVideoHoldRefreshes;
        int have = p->haveVideoFrame;
        uint64_t savedOtherSeqs[GPU_TIMER_RING_SLOTS];
        memcpy(savedOtherSeqs, p->otherProfSeqs, sizeof(savedOtherSeqs));
        int savedOtherPos = p->otherProfSeqPos;
        memset(p, 0, sizeof(*p));
        p->windowStartNs = now;
        p->curVideoHoldRefreshes = hold;
        p->haveVideoFrame = have;
        memcpy(p->otherProfSeqs, savedOtherSeqs, sizeof(savedOtherSeqs));
        p->otherProfSeqPos = savedOtherPos;
    }
#else
    if (now - p->windowStartNs >= FRAME_PROF_LOG_NS) {
        int hold = p->curVideoHoldRefreshes;
        int have = p->haveVideoFrame;
        uint64_t savedOtherSeqs[GPU_TIMER_RING_SLOTS];
        memcpy(savedOtherSeqs, p->otherProfSeqs, sizeof(savedOtherSeqs));
        int savedOtherPos = p->otherProfSeqPos;
        memset(p, 0, sizeof(*p));
        p->windowStartNs = now;
        p->curVideoHoldRefreshes = hold;
        p->haveVideoFrame = have;
        memcpy(p->otherProfSeqs, savedOtherSeqs, sizeof(savedOtherSeqs));
        p->otherProfSeqPos = savedOtherPos;
    }
#endif
}

// One window of startup art after nativeEndFrame, as Java timed it, and what
// was left of the display period when it began. Only called for a window that
// ran a piece, so after startup this costs nothing.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeRecordArtDrain(JNIEnv* env, jobject thiz,
                                                                 jlong handle, jlong drainNs,
                                                                 jlong leftNs) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || drainNs < 0) {
        return;
    }
    FrameStageProf* p = &ctx->frameProf;
    p->artDrainWindows++;
    p->artDrainTotalNs += (int64_t)drainNs;
    if ((int64_t)drainNs > p->artDrainMaxNs) {
        p->artDrainMaxNs = (int64_t)drainNs;
    }
    if (drainNs > leftNs) {
        p->artDrainOver++;
    }
}

// The display period the runtime last predicted, 0 before the first frame,
// for the budget of the window after a frame
JNIEXPORT jlong JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeDisplayPeriodNs(JNIEnv* env, jobject thiz,
                                                                  jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    return ctx != NULL ? (jlong)ctx->displayPeriodNs : 0;
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeRecordVideoLatchNs(JNIEnv* env, jobject thiz,
                                                                     jlong handle, jlong latchNs) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx != NULL && latchNs > 0) {
        ctx->frameProf.curLatchJavaNs += (int64_t)latchNs;
    }
}

JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeEndFrame(JNIEnv* env, jobject thiz, jlong handle,
                                                           jboolean newFrame, jfloatArray texMatrixArr,
                                                           jfloat distance, jfloat quadWidth,
                                                           jfloat curvature, jboolean headLocked,
                                                           jfloat separation, jboolean eyeSwap,
                                                           jboolean passthrough) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    int64_t endFrameEnterNs = nowNs();

    // Drain cross-thread local playback / palette commands on the render thread
    // even when nativeUpdateInput returned early (e.g. during splash).
    applyPendingLocalCmds(ctx, ctx->placementValid);

    ctx->passthrough = passthrough;
    ctx->prefCurvature = curvature;
    pollCaptureRequest(ctx);
    propFlag(PROP_PASSTHROUGH, &ctx->passthrough);
    // Java's switch for a picture round the viewer, taken before anything
    // below asks whether it is up. Up, it fills the view, so the cameras have
    // nothing to show through.
    immersiveFrameStep(ctx, newFrame ? 1 : 0, endFrameEnterNs);
    int imm = immersiveActive(ctx);
    // A new file's picture, held back until its shape is known
    int pictureHidden = immersivePictureHidden(ctx);
    if (imm) {
        ctx->passthrough = 0;
    }
    // Ahead of our own pass, which draws with it
    stepImmersiveDim(ctx, imm, endFrameEnterNs);
    // The panel first, then the debug property over the top of it, so a blind
    // A/B still wins whatever the panel was left on
    if (ctx->panelSeparation >= 0.0f) {
        separation = ctx->panelSeparation;
    }
    if (ctx->separationOverride >= 0.0f) {
        separation = ctx->separationOverride;
    }
    // What is really in force, for the panel's thumb to read back (user request,
    // unchanged by safe disparity clamping so slider/readout reflects user setting).
    ctx->separationCurrent = separation;
    if (ctx->distanceOverride > 0.0f) {
        distance = ctx->distanceOverride;
    }
    if (ctx->screenOverride > 0.0f) {
        quadWidth = ctx->screenOverride;
    }

    // Back on and waiting flat: a map made since the switch has landed, or
    // the wait is over. Drawn again at once, like the switch itself, so a
    // picture standing still takes its depth without waiting for a new frame.
    if (ctx->stereoWaiting
            && (atomic_load_explicit(&ctx->depthStagedIndex, memory_order_acquire)
                    != ctx->stereoWaitIndex
                || nowNs() - ctx->stereoWaitNs > STEREO_WAIT_NS)) {
        ctx->stereoWaiting = 0;
        ctx->warpRedraw = 1;
        LOGI("3d warping again after %.0f ms", (nowNs() - ctx->stereoWaitNs) / 1e6);
    }
    if (ctx->stereoLive && ctx->stereoMode == DEPTH_MODE_MODEL
            && ctx->stereoSourceFormat == STEREO_SRC_AUTO
            && !ctx->depthReadyRendered && ctx->depthModelGlReady
            && atomic_load_explicit(&ctx->depthMapsStaged, memory_order_acquire) > 0) {
        ctx->depthReadyRendered = 1;
        ctx->warpRedraw = 1;
    }

    // Step smooth 150 ms head-inside-box full-passthrough fade once per display
    // frame before room/model passes so both see the same frame's fade state.
    updatePassthroughWindowHeadFade(ctx);

    // Where the controllers are this frame, before anything draws them
    updateControllerModels(ctx);

    // Lazily upgrade a local 2D single-wide swapchain to double-wide when 3D or
    // SBS/OU is turned on mid-session, BEFORE acquiring or drawing the frame.
    int depthGaveUpNow = atomic_load_explicit(&ctx->depthGaveUp, memory_order_relaxed);
    int wantStereoChain = !imm && paletteNeedStereoSwapchain(
            sessionHasPalette(ctx), ctx->stereoMode, ctx->stereoLive, ctx->stereoSourceFormat,
            depthGaveUpNow);
    // Round the viewer, the chain the sphere wants (the decoded frame's own
    // size, single wide); back on the screen, the session's again
    syncVideoSwapchainShape(ctx, imm, wantStereoChain);

    // Resolve actual screen placement BEFORE warping so S4 safe disparity clamping
    // uses this frame's exact screen width W and viewer distance D.
    FrameView view;
    view.aspect = screenHOverW(ctx);
    view.stereo = ctx->swapchainStereo && wantStereoChain;
    // The held room's, across a switch, so the picture stays on the wall drawn.
    // Round the viewer there is no wall, and the room comes back as it was.
    int roomStyle = imm ? 0 : roomPlaced(ctx);
    view.roomOn = roomStyle > 0;
    view.headLocked = headLocked;
    view.eyeSwap = eyeSwap;
    // A room hangs the picture on a wall, and a wall does not follow the head
    // about however the preference is set
    view.space = (headLocked && !view.roomOn) ? ctx->viewSpace : ctx->localSpace;

    if (!ctx->pointerArtReady && ctx->pointerSwapchain != XR_NULL_HANDLE && ctx->shouldRender) {
        uploadPointerArt(ctx);
    }

    // The panel's curve, if it has one, so a reseed keeps the curve in force
    // rather than snapping back to the preference
    view.curve = effectiveCurvature(ctx);
    int reseeded = updatePlacement(ctx, distance, quadWidth, view.curve);
    if (reseeded) {
        ctx->danmaku.surroundReanchorPending = 1;
    }
    // Then the wall has the last word on where the picture is, and a picture
    // flat on a wall is flat
    applyRoomPlacement(ctx, roomStyle, view.aspect, reseeded);
    if (view.roomOn) {
        view.curve = 0.0f;
    }
    view.screenPose = ctx->screenPose;
    view.screenWidth = ctx->screenWidth;
    view.screenHeight = view.screenWidth * view.aspect;
    // The same test the picture's own layer makes below, so the furniture that
    // is pinned to the picture sits on whichever surface actually goes up
    view.screenCurved = view.curve > SCREEN_CURVE_EPS && ctx->cylinderSupported;

    // S4 / S3: Compute effective separation bounded by uncrossed divergence <= 0.85*IPD
    // and visual angular disparity <= 1.0 deg for depth-warp 3D ONLY (never native
    // SBS/OU passthrough-stereo sources). Smoothing (~300 ms) applies only to clamp
    // limit transitions, never unclamped slider drags.
    int64_t alignNowNs = nowNs();
    int nativeStereoSrc = (ctx->stereoSourceFormat == STEREO_SRC_SBS
            || ctx->stereoSourceFormat == STEREO_SRC_OU);
    int depthWarp3D = view.stereo && !nativeStereoSrc
            && ctx->stereoMode != DEPTH_MODE_OFF
            && ctx->stereoMode != DEPTH_MODE_EYETEST;
    int sepClampOn = depthWarp3D && ctx->warpSepClampEnabled;
    if (sepClampOn) {
        refreshEyeSeparationIfNeeded(ctx, alignNowNs);
    }
    Vec3 origin = { 0.0f, 0.0f, 0.0f };
    Vec3 headNow = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
    Vec3 viewerPos = (view.headLocked && !view.roomOn) ? origin : headNow;
    float viewerDistForClamp = screenDistanceFrom(view.screenPose, viewerPos);
    if (!(viewerDistForClamp > 0.1f)) {
        viewerDistForClamp = distance > 0.1f ? distance : 3.0f;
    }
    // Where the screen was put, as a distance: the stick's detent value while the screen sits
    // where the stick left it, else the placement's from the origin; never the head's sway
    ctx->screenSetDistM = screenSetDistRead(screenSetDistInForce(ctx), view.screenPose);
    if (sessionHasPalette(ctx) && !view.roomOn && !view.headLocked && ctx->placementValid) {
        // What the overlays size against is the head's distance, held through its sway,
        // rather than the origin's, which is wrong by as much as the head is off it
        ctx->screenPlacedDistM = screenViewDistStep(&ctx->screenViewDist, view.screenPose,
                                                    headNow);
    }
    else {
        ctx->screenViewDist.valid = 0;
    }
    view.placedDistM = ctx->screenPlacedDistM;
    // Round the viewer the screen is not drawn, and what goes against it (the
    // subtitles, the bar, the panels) goes against a panel of its own at a
    // fixed, comfortable distance and size, whatever 巨幕 or a room had the
    // screen at. The screen's own placement is left as it was, for after.
    if (imm) {
        view.screenPose = immersivePanelPose(ctx, view.headLocked);
        view.screenWidth = immersiveUiPanelWidthM(ctx);
        view.screenHeight = view.screenWidth * view.aspect;
        view.curve = 0.0f;
        view.screenCurved = 0;
        view.placedDistM = immersiveUiDistM(ctx);
    }
    float effScreenWidthM = view.screenCurved
            ? view.screenWidth * cylinderFit(view.screenWidth, ctx->screenRadius)
            : view.screenWidth;
    float convForClamp = ctx->convergenceOverride >= 0.0f
            ? ctx->convergenceOverride : ctx->activeConvergence;
    float sepDt = 0.0f;
    if (ctx->lastSepClampNs != 0 && alignNowNs > ctx->lastSepClampNs) {
        sepDt = (float)(alignNowNs - ctx->lastSepClampNs) / 1e9f;
    }
    ctx->lastSepClampNs = alignNowNs;
    int sepClamped = 0;
    int sepReason = DEPTH_SEP_CLAMP_NONE;
    float sepTarget = separation;
    float pFarM = 0.0f, pNearM = 0.0f;
    float sepEff = depthSepClampStep(
            &ctx->sepClamp, separation, convForClamp, effScreenWidthM, viewerDistForClamp,
            ctx->eyeSeparationM, sepDt, sepClampOn,
            &sepClamped, &sepReason, &sepTarget, &pFarM, &pNearM);
    storeAtomicFloat(&ctx->separationEffBits, sepEff, memory_order_relaxed);
    // S3(b): Only force a warp redraw when the disparity delta exceeds 0.25 px at
    // swapchain eye width, and never drive redraws from clamp smoothing while paused
    // once the smoothed value has already reached target.
    int playbackPaused = ctx->alignRing.paused
            || (atomic_load_explicit(&ctx->depthPlaybackPaused, memory_order_relaxed) != 0);
    int sepReachedTarget = fabsf(sepEff - sepTarget) <= 1e-5f;
    if (ctx->everRendered && sepClampOn
            && depthSepChangeVisible(ctx->lastWarpedSepEff, sepEff, ctx->videoWidth)
            && !(playbackPaused && sepReachedTarget
                 && !depthSepChangeVisible(ctx->lastWarpedSepEff, sepTarget, ctx->videoWidth))) {
        ctx->warpRedraw = 1;
    }
    // S3(d): Log at most once per clamp on/off transition (plus limiting term),
    // never per target change and never for native SBS/OU sources.
    if (sepClampOn) {
        if (sepClamped && !ctx->sepClampLoggedActive) {
            ctx->sepClampLoggedActive = 1;
            LOGEV("warp sep clamp active (%s): req=%.4f eff=%.4f (W=%.2fm D=%.2fm c=%.2f ipd=%.1fmm "
                  "pFar=%.1fmm pNear=%.1fmm)",
                  depthSepClampReasonName(sepReason),
                  separation, sepTarget, effScreenWidthM, viewerDistForClamp, convForClamp,
                  ctx->eyeSeparationM * 1000.0f, pFarM * 1000.0f, pNearM * 1000.0f);
        }
        else if (!sepClamped && ctx->sepClampLoggedActive) {
            ctx->sepClampLoggedActive = 0;
            LOGEV("warp sep clamp released: req=%.4f (W=%.2fm D=%.2fm c=%.2f)",
                  separation, effScreenWidthM, viewerDistForClamp, convForClamp);
        }
    }
    else if (ctx->sepClampLoggedActive) {
        ctx->sepClampLoggedActive = 0;
    }

    // Reconcile per-frame depth alignment state for eligible local/DLNA/plugin VOD
    // sessions (never PC streaming, AirPlay, or live streams).
    // Dreama Host's live depth-gated ring is the one stream that joins in
    int stereoModelActive = (ctx->localMedia
                || atomic_load_explicit(&ctx->depthAlignedLiveGated, memory_order_relaxed))
            && ctx->stereoMode == DEPTH_MODE_MODEL
            && ctx->stereoLive
            && ctx->stereoSourceFormat == STEREO_SRC_AUTO
            && ctx->depthModelGlReady
            && !depthGaveUpNow
            && !imm;
    int64_t selectStartNs = nowNs();
    syncDepthAlignState(ctx, stereoModelActive, alignNowNs);
    int alignUseRing = depthAlignUseRing(&ctx->alignRing) && ctx->alignRingGlReady;
    int64_t selectWallNs = 0;
    int64_t warpWallNs = 0;
    int didWarp = 0;
    int didNewVideoFrame = 0;

    // A switch of the 3D redraws the frame already latched, since the decoder
    // sends nothing while the picture stands still
    int redraw = ctx->warpRedraw && ctx->everRendered;
    if (imm && ctx->imm.path == IMMERSIVE_PATH_MESH) {
        // Our own sphere pass draws each eye's view every display frame,
        // straight from the latched frame, so the flat picture's pass has
        // nothing to do. Its redraw stays asked for, for when it is back.
        selectWallNs = nowNs() - selectStartNs;
        if (ctx->shouldRender) {
            int64_t startNs = nowNs();
            float texMatrix[16];
            (*env)->GetFloatArrayRegion(env, texMatrixArr, 0, 16, texMatrix);
            if (newFrame) {
                ctx->imm.meshSawVideo = 1;
            }
            if (immersiveRender(ctx, texMatrix, eyeSwap ? 1 : 0)) {
                didWarp = 1;
                warpWallNs = nowNs() - startNs;
                if (newFrame) {
                    didNewVideoFrame = 1;
                }
                if (ctx->imm.meshSawVideo) {
                    ctx->everRendered = 1;
                }
            }
        }
    }
    else if (alignUseRing && ctx->shouldRender) {
        DepthAlignDecision dec;
        depthAlignSelectPresentAt(&ctx->alignRing, alignNowNs,
                                  ctx->predictedDisplayMonoNs, ctx->displayPeriodNs, &dec);
        selectWallNs = nowNs() - selectStartNs;
        int doPresent = dec.presentNow;
        if (dec.presentNow && dec.colorSlot >= 0) {
            didNewVideoFrame = 1;
        }
        if (!doPresent && redraw && ctx->alignRing.presentedSlot >= 0) {
            doPresent = 1;
            dec.colorSlot = ctx->alignRing.presentedSlot;
            if (ctx->alignRing.slots[dec.colorSlot].depthState == DEPTH_ALIGN_DEPTH_READY) {
                dec.depthSlotA = dec.colorSlot;
            }
            else {
                dec.depthSlotA = ctx->alignRing.lastReadyDepthSlot;
            }
            dec.depthSlotB = -1;
            dec.depthMix = 0.0f;
        }
        if (doPresent && dec.colorSlot >= 0) {
            int64_t startNs = nowNs();
            renderVideoFrameAligned(ctx, &dec, sepEff);
            int64_t elapsed = nowNs() - startNs;
            ctx->lastWarpedSepEff = sepEff;
            didWarp = 1;
            warpWallNs = elapsed - ctx->frameProf.curRoomWallNs;
            if (warpWallNs < 0) warpWallNs = 0;
            ctx->statFrames++;
            ctx->statTotalNs += elapsed;
            if (elapsed > ctx->statMaxNs) ctx->statMaxNs = elapsed;
            logWarpStats(ctx);
        }
        else if (redraw && ctx->alignRing.presentedSlot < 0) {
            // Toggled 3D on while paused before any aligned ring frame arrived:
            // draw immediately from the latched OES texture so screen updates.
            int64_t startNs = nowNs();
            float texMatrix[16];
            (*env)->GetFloatArrayRegion(env, texMatrixArr, 0, 16, texMatrix);
            renderVideoFrame(ctx, texMatrix, sepEff);
            int64_t elapsed = nowNs() - startNs;
            ctx->lastWarpedSepEff = sepEff;
            didWarp = 1;
            warpWallNs = elapsed - ctx->frameProf.curRoomWallNs;
            if (warpWallNs < 0) warpWallNs = 0;
            ctx->statFrames++;
            ctx->statTotalNs += elapsed;
            if (elapsed > ctx->statMaxNs) ctx->statMaxNs = elapsed;
            logWarpStats(ctx);
        }
        else if (ctx->everRendered && glowStale(ctx) && ctx->alignRing.presentedSlot >= 0) {
            int glowSlot = gpuTimerStageBegin(ctx, GPU_STAGE_OTHER);
            runFrameColorSample2D(ctx, ctx->alignColorTex[ctx->alignRing.presentedSlot]);
            runGlowRender(ctx);
            gpuTimerStageEnd(ctx, GPU_STAGE_OTHER, glowSlot);
            LOGI("glow redrawn on a still picture at %.2f", ctx->glowDrawnLevel);
        }
        if (newFrame) {
            float texMatrix[16];
            (*env)->GetFloatArrayRegion(env, texMatrixArr, 0, 16, texMatrix);
            int glowOn;
            float glowLevel;
            ambiEffective(ctx, &glowOn, &glowLevel);
            int sampled = glowOn || (roomEffective(ctx) > 0 && !imm);
            if (sampled && ctx->ambiBarDetect) {
                finishAmbiBarDetect(ctx);
                if (++ctx->ambiBarCounter >= AMBI_BAR_PERIOD) {
                    ctx->ambiBarCounter = 0;
                    int ambiSlot = gpuTimerStageBegin(ctx, GPU_STAGE_OTHER);
                    runAmbiBarDetect(ctx, texMatrix);
                    gpuTimerStageEnd(ctx, GPU_STAGE_OTHER, ambiSlot);
                }
            }
            stepDepthBarDetect(ctx, texMatrix, stereoModelActive && ctx->depthCropEnabled);
        }
    }
    else if ((newFrame || redraw) && ctx->shouldRender) {
        selectWallNs = nowNs() - selectStartNs;
        int64_t startNs = nowNs();

        float texMatrix[16];
        (*env)->GetFloatArrayRegion(env, texMatrixArr, 0, 16, texMatrix);
        renderVideoFrame(ctx, texMatrix, sepEff);

        int64_t elapsed = nowNs() - startNs;
        ctx->lastWarpedSepEff = sepEff;
        didWarp = 1;
        if (newFrame) {
            didNewVideoFrame = 1;
        }
        warpWallNs = elapsed - ctx->frameProf.curRoomWallNs;
        if (warpWallNs < 0) warpWallNs = 0;
        ctx->statFrames++;
        ctx->statTotalNs += elapsed;
        if (elapsed > ctx->statMaxNs) ctx->statMaxNs = elapsed;
        logWarpStats(ctx);
    }
    else if (ctx->shouldRender && ctx->everRendered && glowStale(ctx)) {
        selectWallNs = nowNs() - selectStartNs;
        // The glow's level or switch moved with nothing new from the decoder
        float texMatrix[16];
        (*env)->GetFloatArrayRegion(env, texMatrixArr, 0, 16, texMatrix);
        int glowSlot = gpuTimerStageBegin(ctx, GPU_STAGE_OTHER);
        redrawGlow(ctx, texMatrix);
        gpuTimerStageEnd(ctx, GPU_STAGE_OTHER, glowSlot);
        LOGI("glow redrawn on a still picture at %.2f", ctx->glowDrawnLevel);
    }
    else {
        selectWallNs = nowNs() - selectStartNs;
    }
    // The controller models on every frame, a new picture or not, since a
    // controller moves on its own. After the warp, so the picture never
    // waits on them. The ray and the near panels first, which the pass draws
    // with them and the quads read again if it cannot.
    buildPointerScene(ctx, &view);
    if (ctx->shouldRender && ctx->everRendered) {
        renderControllerModels(ctx);
    }

    view.bar = barFrame(ctx);
    logBarPlacement(ctx, &view.bar);
    // A panel on its way out keeps the furniture down until it has gone, the
    // way an open one does, so the two never stack up in one frame
    int64_t frameNs = nowNs();
    int64_t dmWallNs = 0;
    // depth3d G4/G5a: render instanced cross-screen stereoscopic danmaku layers strictly for local playback
    if (ctx->localMedia && ctx->shouldRender && ctx->everRendered) {
        // B2/M1: Use the held viewing distance (screenViewDistStep: the head's, through its
        // sway) for a stable angular layout, while passing the real viewer distance so the
        // 1.50 m comfort floor is always held.
        float refDist = view.placedDistM >= 0.25f ? view.placedDistM : viewerDistForClamp;
        float viewerDist = viewerDistForClamp;
        float curFov = screenFovFromPlacement(view.screenWidth, refDist, ctx->screenRadius,
                                              view.screenCurved);
        // B6a: Exact vertical FOV 2*atan(tan(H/2)*aspect) instead of linear H*aspect, and on a
        // curved screen the height it is drawn at (overlayPictureVFovDeg)
        float curVFov = overlayPictureVFovDeg(curFov, view.aspect > 0.1f ? view.aspect : (9.0f / 16.0f),
                                              view.screenWidth, ctx->screenRadius,
                                              view.screenCurved, refDist);
        ctx->lastScreenFovDeg = curFov;
        ctx->lastScreenVFovDeg = curVFov;
        // F3/A6: Compute canonical screen-centre elevation & plane pitch relative to (0, 0, 0).
        // In head-locked mode (viewSpace), screenPose is already head-relative, so level centered
        // screens yield (0, 0) while any tilted head-locked screen still reports its real pitch.
        float scrCenterElevDeg = 0.0f;
        float scrPitchDeg = 0.0f;
        {
            float sx = view.screenPose.position.x;
            float sy = view.screenPose.position.y;
            float sz = view.screenPose.position.z;
            float horiz = sqrtf(sx * sx + sz * sz);
            if (horiz > 1e-4f || fabsf(sy) > 1e-4f) {
                scrCenterElevDeg = atan2f(sy, horiz) * (180.0f / (float)M_PI);
            }
            scrPitchDeg = screenPosePitch(view.screenPose.orientation) * (180.0f / (float)M_PI);
        }
        int inRoomOrVoid = view.roomOn || !ctx->passthrough;
        float dimmerAlpha = (!view.roomOn && ctx->passthrough && ctx->passthroughDim)
                ? ((float)DIMMER_ALPHA_BYTE / 255.0f) : 0.0f;
        int outlineOverride = DANMAKU_OUTLINE_NONE;
        if (ctx->dmZoneDrag.active) {
            outlineOverride = DANMAKU_OUTLINE_GRAB;
        }
        else if (ctx->dmZoneDrag.hover) {
            outlineOverride = DANMAKU_OUTLINE_HOVER;
        }
        float roomMaxW = view.roomOn ? fmaxf(curFov, 60.0f) : 0.0f;
        float dmDt = 0.0f;
        if (ctx->lastDanmakuFrameNs != 0 && frameNs > ctx->lastDanmakuFrameNs) {
            dmDt = (float)(frameNs - ctx->lastDanmakuFrameNs) / 1e9f;
            if (dmDt > 0.10f) dmDt = 0.10f;
        }
        ctx->lastDanmakuFrameNs = frameNs;
        // Stack order below picture: subtitles -> BELOW danmaku strip -> transport bar.
        // Resolve preliminary below-screen subtitle layout first so BELOW danmaku stacks below it.
        int subBelowWanted = (ctx->subtitlePosMode == SUBTITLE_POS_BELOW
                && (ctx->subtitleTrackActive || ctx->subtitleVisible)) ? 1 : 0;
        OverlaySubtitlePlacementConfig subCfg;
        memset(&subCfg, 0, sizeof(subCfg));
        subCfg.posMode = ctx->subtitlePosMode;
        subCfg.active = subBelowWanted;
        subCfg.visible = ctx->subtitleVisible;
        subCfg.screenFovDeg = curFov;
        subCfg.screenVFovDeg = curVFov;
        subCfg.screenCenterElevDeg = scrCenterElevDeg;
        subCfg.screenPitchDeg = scrPitchDeg;
        subCfg.screenDistM = refDist;
        subCfg.contentHeightFrac = ctx->subtitleContentFrac;
        subCfg.reserveHeightFrac = ctx->subtitleReserveFrac;
        subCfg.inPicturePosDeg = ctx->subtitlePosDeg;
        OverlaySubtitlePlacementLayout subLay;
        overlayResolveSubtitleBelowPlacement(&subCfg, &subLay);

        int64_t dmStartNs = nowNs();
        if (!imm) {
            danmakuRenderEyes(ctx, view.screenPose, view.screenWidth, view.screenHeight,
                              ctx->screenRadius, view.screenCurved,
                              view.roomOn, roomMaxW,
                              curFov, curVFov, refDist, viewerDist, scrCenterElevDeg,
                              scrPitchDeg, subLay.belowReserveDeg,
                              view.headLocked, view.space,
                              dimmerAlpha, inRoomOrVoid, outlineOverride,
                              dmDt, frameNs, view.stereo);
        }
        else {
            // Round the viewer the comments stay down: a band across the
            // picture there would sit over whatever the viewer turns to, and
            // in a stereo picture at a depth that fights it. The subtitles
            // keep their place, on the 16:9 panel nobody sees, below the
            // middle where the screen would be.
            ctx->danmaku.zoneActive = 0;
            ctx->danmaku.drawnEyes = 0;
            ctx->danmaku.drawnSurroundProj = 0;
            ctx->danmaku.drawnShadow = 0;
        }
        dmWallNs = nowNs() - dmStartNs;

        // Compute unified avoidance inputs (including manual SURROUND projected per column onto
        // the real 3D flat/curved/tilted/rolled screen) BEFORE final subtitle placement so
        // below-screen subtitles shift under / avoid the manual band cleanly, then compute
        // control-bar yield after final subtitle placement.
        Vec3 dmSurroundAnchor = (ctx->danmaku.surroundAnchor.valid && !(view.headLocked && !view.roomOn))
                ? ctx->danmaku.surroundAnchor.pos : (Vec3){ 0.0f, 0.0f, 0.0f };
        // A manual band levelled at the head yaw is avoided over every yaw the head can view
        // the screen from, so what avoids it never moves when the head turns. Head locked (out
        // of a room) the band and the screen both ride the head, so its footprint is the one
        // straight ahead, as before
        overlayDanmakuAvoidanceCacheSetBandFollowsHead(
                &ctx->danmakuAvoidCache,
                ctx->danmaku.surroundHeadYawValid && !(view.headLocked && !view.roomOn));
        overlayComputeDanmakuAvoidanceInputsForScreenCached(
                &ctx->danmakuAvoidCache,
                ctx->danmaku.zoneActive, &ctx->danmaku.lastLayout,
                (subBelowWanted && subLay.placedBelow) ? 1 : 0, subLay.slotBotElevDeg,
                dmSurroundAnchor, view.screenPose, view.screenWidth, view.screenHeight,
                ctx->screenRadius, view.screenCurved, refDist,
                curFov, curVFov, scrCenterElevDeg, scrPitchDeg,
                &ctx->lastDanmakuAvoidance);

        if (subBelowWanted) {
            int needResolve = 0;
            if (ctx->lastDanmakuAvoidance.belowSubOccActive) {
                subCfg.belowDanmakuOccActive = 1;
                subCfg.belowDanmakuOccTopRelDeg = ctx->lastDanmakuAvoidance.belowSubOccTopRelDeg;
                subCfg.belowDanmakuOccBotRelDeg = ctx->lastDanmakuAvoidance.belowSubOccBotRelDeg;
                subCfg.prevBelowDanmakuAvoid = ctx->subtitleBelowDanmakuAvoiding;
                needResolve = 1;
            }
            else {
                ctx->subtitleBelowDanmakuAvoiding = 0;
            }
            if (ctx->lastDanmakuAvoidance.active
                    && ctx->lastDanmakuAvoidance.effectivePos == DANMAKU_POS_ABOVE) {
                subCfg.aboveDanmakuActive = 1;
                subCfg.aboveDanmakuTopElevDeg = ctx->lastDanmakuAvoidance.topElevDeg;
                if (subLay.fallbackAbove || subCfg.belowDanmakuOccActive) {
                    needResolve = 1;
                }
            }
            if (needResolve) {
                overlayResolveSubtitleBelowPlacement(&subCfg, &subLay);
                ctx->subtitleBelowDanmakuAvoiding = subLay.belowDanmakuAvoidState;
                overlayComputeDanmakuAvoidanceInputsForScreenCached(
                        &ctx->danmakuAvoidCache,
                        ctx->danmaku.zoneActive, &ctx->danmaku.lastLayout,
                        subLay.placedBelow ? 1 : 0, subLay.slotBotElevDeg,
                        dmSurroundAnchor, view.screenPose, view.screenWidth, view.screenHeight,
                        ctx->screenRadius, view.screenCurved, refDist,
                        curFov, curVFov, scrCenterElevDeg, scrPitchDeg,
                        &ctx->lastDanmakuAvoidance);
            }
        }
        else {
            ctx->subtitleBelowDanmakuAvoiding = 0;
        }
        ctx->lastSubtitleLayout = subLay;
        ctx->lastSubtitleLayoutValid = 1;

        ctx->transportYieldVFrac = overlayComputeControlBarYieldVFracWithSubtitle(
                ctx->lastDanmakuAvoidance.active,
                ctx->lastDanmakuAvoidance.effectivePos,
                ctx->lastDanmakuAvoidance.botElevDeg,
                (subBelowWanted && subLay.placedBelow) ? 1 : 0,
                subLay.slotBotElevDeg,
                curFov, curVFov, scrCenterElevDeg);
    }
    else if (ctx->localMedia) {
        ctx->danmaku.zoneActive = 0;
        ctx->danmaku.drawnEyes = 0;
        ctx->danmaku.drawnSurroundProj = 0;
        ctx->danmaku.drawnShadow = 0;
        ctx->lastSubtitleLayoutValid = 0;
        ctx->subtitleBelowDanmakuAvoiding = 0;
        ctx->lastSubtitleSurfaceValid = 0;
        overlayGiveWaySubtitleReset(&ctx->subtitleGiveWay);
        memset(&ctx->lastDanmakuAvoidance, 0, sizeof(ctx->lastDanmakuAvoidance));
        ctx->transportYieldVFrac = 0.0f;
    }
    stepPanelFades(ctx, frameNs);
    stepSplash(ctx, frameNs);
    int splashUp = ctx->splash.phase == SPLASH_UP;

    // Part C / R3: Step ground reference visibility (adjust + 600 ms hold + 250 ms fade).
    // Lightweight quad layers are submitted directly from the pre-rendered groundSwapchain with
    // zero per-frame eye projection pass and zero roomSwapchain allocation.
    screenGroundRefStep(&ctx->groundRef, sessionHasPalette(ctx), view.roomOn, ctx->passthrough,
                        ctx->screenAdjustActive, frameNs, &ctx->groundRefOut);
    if (!ctx->groundRefOut.visible) {
        ctx->groundCache.valid = 0;
    }
    int modalOrFading = ctx->pickerOpen || ctx->cogOpen || ctx->kbOpen
            || ctx->exitConfirmOpen || ctx->reportOpen || ctx->hintOpen
            || ctx->panelFadingOut;
    int hoverInBarArea = ctx->hoverKind == HOVER_BAR || ctx->hoverKind == HOVER_ENVBUTTON
            || ctx->hoverKind == HOVER_COGBUTTON
            || ctx->hoverKind == HOVER_KBBUTTON
            || ctx->hoverKind == HOVER_EXITBUTTON
            || ctx->hoverKind == HOVER_STEREOBUTTON
            || ctx->hoverKind == HOVER_RAYBUTTON
            || ctx->hoverKind == HOVER_AIMBUTTON
            || ctx->hoverKind == HOVER_PADBUTTON;
    view.barArea = screenShowBarArea(sessionHasPalette(ctx), ctx->screenAdjustActive,
                                     modalOrFading, hoverInBarArea);

    XrFrameEndInfo endInfo = { XR_TYPE_FRAME_END_INFO };
    endInfo.displayTime = ctx->predictedDisplayTime;
    int focusedFramesBefore = ctx->focusedFrames;
    if (ctx->sessionState == XR_SESSION_STATE_FOCUSED) {
        ctx->focusedFrames++;
    }

    FrameLayers layers;
    layers.count = 0;
    layers.modelsUp = 0;
    layers.modelsCarryPointer = 0;
    setLayerSettings(ctx, &layers);
    int toastAdded = 0;
    int roomCutAdded = 0;
    int ptBackdropAdded = 0;

    // Behind the splash while it is fully up there is nothing to see, so
    // nothing else goes up with it
    computeFrameExtraPlacements(ctx, &view);
    if (!splashUp && !imm) {
        updatePassthroughWindowLayersIfNeeded(ctx);
        addRoomLayer(ctx, &view, &layers, &roomCutAdded);
        addPtBackdropLayer(ctx, &layers, &ptBackdropAdded);
        addDimmerLayer(ctx, &view, &layers, ptBackdropAdded);
        addGroundRefLayer(ctx, &view, &layers);
        if (!pictureHidden) {
            addGlowLayer(ctx, &view, &layers);
        }
    }
    // Only the sphere's own layers, so what xrEndFrame says can be put down
    // to them
    ctx->imm.layersSubmitted = 0;
    ctx->imm.sphereAlone = 0;
    uint32_t sphereFrom = 0;
    uint32_t sphereTo = 0;
    if (!splashUp && ctx->everRendered && ctx->shouldRender) {
        if (pictureHidden) {
            // Nothing of the picture until its shape is known
        }
        else if (imm) {
            sphereFrom = layers.count;
            addImmersiveLayers(ctx, &view, &layers);
            sphereTo = layers.count;
            // Over the sphere and under everything else; outside its span, so
            // a probe of the sphere alone goes up undimmed
            if (sphereTo > sphereFrom) {
                addImmersiveDimLayer(ctx, &layers);
            }
        }
        else {
            // Dreama Host submits primary and extra screens back-to-front by distance
            // with per-layer gaze priorities; Moonlight & local playback submit primary only.
            addDreamaHostVideoLayers(ctx, &view, &layers);
            addDanmakuLayers(ctx, &view, &layers);
        }
        addSubtitleLayer(ctx, &view, &layers, frameNs);
        addOverlayLayer(ctx, &view, &layers);
        addTransportLayer(ctx, &view, &layers);
        if (!imm) {
            addHandleLayer(ctx, &view, &layers);
        }
        addBarButtonLayers(ctx, &view, &layers);
        addExitPromptLayer(ctx, &view, &layers);
        addPickerLayers(ctx, &view, &layers);
        addCogLayers(ctx, &view, &layers);
        addReportLayer(ctx, &view, &layers);
        addHandHintLayers(ctx, &view, &layers);
        addKeyboardLayers(ctx, &view, &layers);
        addPaletteLayer(ctx, &view, &layers);
        addDockLayer(ctx, &view, &layers);
        // Round the viewer the toast is out at the panel's distance, past
        // the hands and every end the ray has there, so they go over it: laid
        // over them it covered a hand at arm's length with something metres
        // off (pointerModelsOverToast)
        if (pointerModelsOverToast(imm)) {
            addToastLayer(ctx, &layers, frameNs, viewerDistForClamp);
            toastAdded = 1;
        }
        addModelLayer(ctx, &layers);
        addStickBadgeLayer(ctx, &view, &layers);
        addPointerLayers(ctx, &view, &layers);
    }
    // Over everything in the scene, since it hangs off the eyes 0.8 m out,
    // but under the splash, which keeps it back until it has gone
    if (!toastAdded) {
        addToastLayer(ctx, &layers, frameNs, viewerDistForClamp);
    }
    // Last, so it is in front of everything
    addSplashLayers(ctx, &layers, frameNs);

    // The frame after one the compositor turned down with the sphere in goes
    // up with the sphere alone, to tell whether it was the sphere's doing: for
    // that one frame the panels go, not the picture. Everything else was drawn
    // as ever and only left out of the list, so none of it falls behind; the
    // dim over the sphere goes with the rest (overlayKeepSphereAlone).
    int keep[FRAME_MAX_LAYERS];
    if (sphereTo > sphereFrom && ctx->imm.layersSubmitted > 0
            && immersiveSphereAloneWanted(ctx)) {
        overlayKeepSphereAlone(layers.slotKind, (int)layers.count, (int)sphereFrom,
                               (int)sphereTo, keep);
        keepLayers(&layers, keep);
        ctx->imm.sphereAlone = 1;
    }

    // Enforce hard <= 16 composition layer limit (OVERLAY_HARD_MAX_LAYERS) using
    // the shared host-tested production drop ladder: toast -> immersive dim ->
    // models -> cogHover -> cogButton -> cogClock -> danmaku -> ... -> stick
    // badge. The ray is never dropped, as its own quads or in the models'
    // layer carrying it. Never let xrEndFrame receive > 16 layers.
    int effectiveLimit = ctx->maxLayerCount;
    if (effectiveLimit <= 0 || effectiveLimit > OVERLAY_HARD_MAX_LAYERS) {
        effectiveLimit = OVERLAY_HARD_MAX_LAYERS;
    }
    int keptCount = overlayApplyLayerBudgetWithPriority(
            layers.slotKind, layers.slotPriority, (int)layers.count,
            effectiveLimit, keep);
    if (keptCount < (int)layers.count) {
        keepLayers(&layers, keep);
    }

    // Said once and only once, since a frame that crowds the limit is usually
    // every frame after it.
    if (layers.count >= (uint32_t)effectiveLimit && !ctx->layerLimitWarned) {
        ctx->layerLimitWarned = 1;
        LOGW("submitted %u composition layers against a limit of %d",
             layers.count, effectiveLimit);
    }

    // B2: Request ALPHA_BLEND only after confirming whether the room-cutout or
    // backdrop layer survived into the final submitted layer list; otherwise
    // an opaque environment (Void/Room) stays safely OPAQUE instead of turning
    // into full passthrough. First focused frame & splash stay opaque as before.
    int cutoutLayerSubmitted = 0;
    for (uint32_t i = 0; i < layers.count; i++) {
        if ((ptBackdropAdded && layers.order[i] == (const XrCompositionLayerBaseHeader*)&layers.ptBackdrop)
                || (roomCutAdded && layers.order[i] == (const XrCompositionLayerBaseHeader*)&layers.room)) {
            cutoutLayerSubmitted = 1;
            break;
        }
    }
    int ptWinWantsAlpha = (!imm && ptWinNeedsAlphaBlend(ctx)) ? 1 : 0;
    int blendNow = ptWinShouldRequestAlphaBlend(ctx->alphaBlendSupported,
                                                focusedFramesBefore,
                                                splashUp,
                                                ctx->passthrough,
                                                ptWinWantsAlpha,
                                                cutoutLayerSubmitted);
    endInfo.environmentBlendMode = blendNow
            ? XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND : XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    if (blendNow && !ctx->passthroughBlendSaid) {
        ctx->passthroughBlendSaid = 1;
        LOGI("passthrough blend enabled after %d focused frames", focusedFramesBefore);
        LOGEV("passthrough blend enabled after %d focused frames", focusedFramesBefore);
    }

    endInfo.layerCount = layers.count;
    endInfo.layers = layers.order;
    int64_t xrEndStartNs = nowNs();
    XrResult endRes = xrEndFrame(ctx->session, &endInfo);
    checkXr(endRes, "xrEndFrame");
    ctx->roomRenderedThisFrame = 0;
    immersiveFrameEnded(ctx, endRes);
    int64_t xrEndDoneNs = nowNs();

    // Drain all render-context GPU timer queries (warp, room, depth, danmaku, other)
    // BEFORE displayFrameEnded so rateBudgetTick sees the real summed GPU cost.
    gpuTimerDrainAll(ctx);
    displayFrameEnded(ctx);

    int64_t latchWallNs = ctx->frameProf.curLatchJavaNs
            + ctx->frameProf.curAlignIngestNs + selectWallNs;
    int64_t totalFrameSpanNs = ctx->frameProf.curBeginDoneNs > 0
            ? (xrEndStartNs - ctx->frameProf.curBeginDoneNs)
            : (xrEndStartNs - endFrameEnterNs);
    int64_t restWallNs = totalFrameSpanNs - latchWallNs - warpWallNs - dmWallNs;
    if (restWallNs < 0) {
        restWallNs = 0;
    }
    recordFrameStageProf(ctx, xrEndDoneNs, latchWallNs, warpWallNs, dmWallNs,
                         restWallNs, xrEndDoneNs - xrEndStartNs, &layers,
                         didWarp, didNewVideoFrame);
}
