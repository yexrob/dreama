// The 3d rooms: baked models, drawn per eye into the one projection layer
// this renderer has, with the picture hung on the far wall.
#include "xr_renderer.h"
#include "xr_shaders.h"
#include "xr_atlas.h"
#include "xr_roommesh.h"

// Everything a room's shape and lighting is made of, gathered in one place so
// the look can be changed without reading the model
typedef struct {
    float halfWidth;
    float floorY;
    // The floor under the picture, which is the one it must not hang through.
    // The same as floorY in a room with one level, lower in a raked one, where
    // floorY is the tier the viewer stands on.
    float screenFloorY;
    float ceilingY;
    // The wall the picture hangs on, and the one behind the viewer
    float screenZ;
    float backZ;
    // Where the picture hangs, which is what the light is baked from
    Vec3 screenAt;
    // The point in the model's own space that lands on the viewer's origin.
    // The geometry is built as (model - anchor) * scale.
    Vec3 anchor;
    // How high on the wall the picture is mounted, and how far off the wall it
    // stands so the two never fight for the same pixels
    float screenMountY;
    float screenProud;
    // How wide and how tall the room's screen anchor is, which is the largest
    // the picture is hung. The room sizes its own picture rather than taking
    // the size slider's, since the wall it goes on is a known size, and a
    // picture of another shape fits inside the two rather than running off it.
    float screenWidth;
    float screenHeight;
    // Whether the picture may hang past the walls, the floor and the ceiling,
    // which is the row's own flag
    int open;
    // Distance at which the screen's light is down to half
    float spillRadius;
    // How much of that light a fully lit vertex takes
    float spillGain;
    // How much of a textured part's colour comes off its atlas, and how far
    // down the whole room is turned on the way in
    float texMix;
    float dim;
    unsigned seed;
} RoomParams;

// A dither of about one 255th, from the seed and the vertex number. Without it
// the gradients the light lays over a wall are shallow enough over enough
// pixels to band.
static float roomDither(unsigned seed, unsigned index) {
    unsigned h = seed + index * 2654435761u;
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    h *= 3266489917u;
    h ^= h >> 16;
    return ((float)(h & 0xffffu) / 65535.0f - 0.5f) * (2.0f / 255.0f);
}

// How much of the picture's light reaches a point on the room. Baked from a
// single point where the screen sits by default: a distance and a facing term
// is as much of a light that size as a dark wall ever shows.
static float roomSpillWeight(const RoomParams* p, Vec3 pos, Vec3 normal) {
    Vec3 toScreen = vecSub(p->screenAt, pos);
    float dist = sqrtf(vecDot(toScreen, toScreen));
    if (dist < 1e-4f) {
        return 1.0f;
    }
    Vec3 dir = { toScreen.x / dist, toScreen.y / dist, toScreen.z / dist };
    float facing = vecDot(normal, dir);
    if (facing <= 0.0f) {
        return 0.0f;
    }

    float ratio = dist / p->spillRadius;
    float weight = facing / (1.0f + ratio * ratio);

    // Nothing behind the viewer catches any of it, faded in over the back half
    // of the room so the falloff has no edge in it
    if (pos.z > 0.0f && p->backZ > 0.0f) {
        float behind = 1.0f - pos.z / p->backZ;
        weight *= behind > 0.0f ? behind : 0.0f;
    }
    return weight;
}

// Writes one vertex in the layout the room's buffer is in
static void roomWriteVertex(const RoomParams* p, float* verts, int index, Vec3 pos,
                            const float* rgb, float spill, float u, float v) {
    float dither = roomDither(p->seed, (unsigned)index);
    float* out = verts + (size_t)index * ROOM_VERTEX_FLOATS;
    out[0] = pos.x;
    out[1] = pos.y;
    out[2] = pos.z;
    out[3] = rgb[0] + dither;
    out[4] = rgb[1] + dither;
    out[5] = rgb[2] + dither;
    out[6] = spill;
    out[7] = u;
    out[8] = v;
    out[9] = 0.0f;
}

// Which room is in force, the picker's unless the debug property has taken it
// over. 0 is no room at all, which is every other environment.
int roomEffective(XrCtx* ctx) {
    return ctx->roomOverride >= 0 ? ctx->roomOverride : ctx->roomStyle;
}

static int roomAssetsReady(XrCtx* ctx, int style);

// The room drawn now. Usually roomEffective's once its assets are in and the
// void until then; across a switch from one baked room to another, the one
// standing until the next is whole, for as long as it is coming
// (roomMeshShownStyle has the rule). The grace is read against the clock taken as this frame
// began, so every call in one frame gives the same room; before the first frame, the clock.
int roomShown(XrCtx* ctx) {
    return roomShownAt(ctx, ctx->roomFrameNs != 0 ? ctx->roomFrameNs : nowNs());
}

int roomShownAt(XrCtx* ctx, int64_t now) {
    int wanted = roomEffective(ctx);
    int built = ctx->roomBuiltStyle;
    // Only the room that was on screen as the pick moved off it is held
    int held = built == wanted || built == ctx->roomHoldStyle ? built : 0;
    return roomMeshShownStyle(wanted, wanted > 0 && roomAssetsReady(ctx, wanted), held,
                              held > 0 && roomAssetsReady(ctx, held), ctx->roomComingStyle,
                              ctx->roomWantedSinceNs, now, ROOM_HOLD_GRACE_NS);
}

// The room the picture hangs in, is resized against and glows for: the one
// drawn while one is, so a held room keeps its own wall, and otherwise the one
// asked for, as before the hold, so the picture is already on the next room's
// wall while the void stands in for it
int roomPlaced(XrCtx* ctx) {
    int shown = roomShown(ctx);
    return shown > 0 ? shown : roomEffective(ctx);
}

ScreenSetDist* screenSetDistInForce(XrCtx* ctx) {
    return roomPlaced(ctx) > 0 ? NULL : &ctx->screenSetDist;
}

// One room as it was measured off its model, in the model's own space and in
// metres. Every room ships this way: modelled around a Viewer_Seated node, with
// a ScreenAnchor empty giving the centre of the picture and the largest it may
// be hung, so a room is a row here and nothing else. Every number goes through
// the same (model - anchor) * scale as the geometry.
typedef struct {
    // The Viewer_Seated node the model carries, and where the viewer ends up
    // relative to it: up, and in toward the screen. Set by eye in a headset,
    // where the marked points sat too low and too far back to watch from.
    Vec3 eye;
    float eyeRaise;
    float eyeForward;
    // The ScreenAnchor's origin and its scale, which is the picture's largest
    // width and height. The room was lit and seated for that size.
    Vec3 screen;
    float screenWidth;
    float screenHeight;
    // How much of the anchor the picture hangs on to start with, a fraction of
    // its width with the picture's own shape kept
    float screenFraction;
    // The floor the architecture stands on, the ceiling over it, the side walls
    // and the wall behind the viewer
    float floorY;
    float ceilingY;
    float halfWidth;
    float backZ;
    // How far the picture's light carries, and how much of it a fully lit
    // vertex takes
    float spillRadius;
    float spillGain;
    // How bright the room starts, a factor over its atlases and colours as
    // they were baked. The Room tab's brightness row moves it from there.
    float dim;
    // The dither seed, which only has to differ room to room
    unsigned seed;
    // The size the room is drawn at, which is the size it was built
    float scale;
    // Whether the picture may be resized inside the anchor. A room is lit and
    // seated for the picture filling it, so that is only allowed where the
    // picture hangs in a space rather than on a wall built around it.
    int resizable;
    // Whether the picture may hang past the room's own walls, floor and
    // ceiling. A room built around its picture is clamped to them, so an anchor
    // wider than the wall cannot cut through it; a room in the open has
    // nothing behind the picture but sky.
    int open;
    // Whether the glow around the picture starts on in this room. A dark room
    // is spoiled by it.
    int glow;
} RoomModel;

// Every room that ships, indexed by its style less ROOM_STYLE_FIRST. The
// values the Room tab starts from are in xr_shared.h, where the preferences
// read their defaults off the same numbers.
static const RoomModel ROOM_MODELS[] = {
    // Home Theater: a small room with the picture flat on the front wall, four
    // fifths of the anchor, 2.88 m across, which sits better from the seat than
    // a picture filling the whole of it. The light is down to half about the
    // depth of the seating, and over a painted atlas less gain than this never
    // reads as light at all. A little over a third of the atlas as it was
    // baked, picked by eye in a headset.
    {
        .eye = { 0.0f, 1.15f, 1.12f }, .eyeRaise = 0.35f, .eyeForward = 0.10f,
        .screen = { 0.0f, 1.55f, -3.132f }, .screenWidth = 3.6f, .screenHeight = 2.025f,
        .screenFraction = ROOM_THEATER_SCREEN / 100.0f,
        .floorY = -0.14f, .ceilingY = 2.84f, .halfWidth = 2.8f, .backZ = 4.41f,
        .spillRadius = 3.0f, .spillGain = 0.55f, .dim = ROOM_THEATER_BRIGHTNESS / 100.0f,
        .seed = 0xc2b2ae35u, .scale = 1.0f, .resizable = ROOM_THEATER_RESIZABLE, .open = 0,
        .glow = ROOM_THEATER_GLOW,
    },
    // Grand Cinema: a raked auditorium, watched from partway up the rake, with
    // the picture filling the whole of its screen. Built around that picture,
    // so it cannot be resized, and dark enough that the glow spoils it.
    {
        .eye = { 0.0f, 4.8f, 6.0f }, .eyeRaise = 0.40f, .eyeForward = 0.0f,
        .screen = { 0.0f, 7.4f, -15.42f }, .screenWidth = 22.0f, .screenHeight = 12.375f,
        .screenFraction = ROOM_GRAND_CINEMA_SCREEN / 100.0f,
        .floorY = -0.3f, .ceilingY = 16.3f, .halfWidth = 14.3f, .backZ = 16.3f,
        .spillRadius = 8.0f, .spillGain = 0.55f, .dim = ROOM_GRAND_CINEMA_BRIGHTNESS / 100.0f,
        .seed = 0x85ebca6bu, .scale = 1.0f, .resizable = ROOM_GRAND_CINEMA_RESIZABLE,
        .open = 0, .glow = ROOM_GRAND_CINEMA_GLOW,
    },
    // Synthwave: no room at all, a ground and a sky that run to the horizon,
    // so the walls are put where nothing can reach them and the picture hangs
    // in the open. 14 m across and raised to y 4.5, which keeps its bottom edge
    // half a metre off the ground; the model's own anchor says 10 by 5.625 at
    // y 3.1. The light falls off slowly and little of it comes back.
    {
        .eye = { 0.0f, 1.2f, 0.0f }, .eyeRaise = 0.35f, .eyeForward = 0.10f,
        .screen = { 0.0f, 4.5f, -14.0f }, .screenWidth = 14.0f, .screenHeight = 7.875f,
        .screenFraction = ROOM_SYNTHWAVE_SCREEN / 100.0f,
        .floorY = 0.0f, .ceilingY = 1800.0f, .halfWidth = 1800.0f, .backZ = 1800.0f,
        .spillRadius = 6.0f, .spillGain = 0.4f, .dim = ROOM_SYNTHWAVE_BRIGHTNESS / 100.0f,
        .seed = 0x2545f491u, .scale = 1.0f, .resizable = ROOM_SYNTHWAVE_RESIZABLE,
        .open = 1, .glow = ROOM_SYNTHWAVE_GLOW,
    },
};

// A row a style, so the table and the list of styles cannot drift apart
_Static_assert(sizeof(ROOM_MODELS) / sizeof(ROOM_MODELS[0])
               == ROOM_STYLE_LAST - ROOM_STYLE_FIRST + 1, "a room style with no row");

// Whether a style is one of the rooms that ship as a model
static int bakedRoomStyle(int style) {
    return style >= ROOM_STYLE_FIRST && style <= ROOM_STYLE_LAST;
}

// The row a style reads. Anything unknown falls back to the first room rather
// than reading past the table.
static const RoomModel* roomModel(int style) {
    if (!bakedRoomStyle(style)) {
        return &ROOM_MODELS[0];
    }
    return &ROOM_MODELS[style - ROOM_STYLE_FIRST];
}

// Which room a style asks for, at the scale that style is drawn. The anchor is
// the model's seated eye point moved by the two offsets, and every number off
// the model goes through the same (model - anchor) * scale the geometry does,
// so moving the anchor moves the whole room around the viewer.
static RoomParams roomParams(int style, float scale) {
    const RoomModel* m = roomModel(style);

    RoomParams p;
    memset(&p, 0, sizeof(p));
    Vec3 anchor = { m->eye.x, m->eye.y + m->eyeRaise, m->eye.z - m->eyeForward };
    p.anchor = anchor;
    p.halfWidth = m->halfWidth * scale;
    p.floorY = (m->floorY - anchor.y) * scale;
    // One floor throughout in every room that ships, so the picture stands on
    // the same one the viewer does
    p.screenFloorY = p.floorY;
    p.ceilingY = (m->ceilingY - anchor.y) * scale;
    p.screenZ = (m->screen.z - anchor.z) * scale;
    p.backZ = (m->backZ - anchor.z) * scale;
    p.screenMountY = (m->screen.y - anchor.y) * scale;
    // The picture sits flat against the anchor, so nothing stands it off
    p.screenProud = 0.0f;
    p.screenWidth = m->screenWidth * scale;
    p.screenHeight = m->screenHeight * scale;
    p.open = m->open;
    Vec3 screenAt = { (m->screen.x - anchor.x) * scale, p.screenMountY, p.screenZ };
    p.screenAt = screenAt;
    p.spillRadius = m->spillRadius * scale;
    p.spillGain = m->spillGain;
    p.texMix = 1.0f;
    p.dim = m->dim;
    p.seed = m->seed;
    return p;
}

// Whether the picture may be resized in a style's room. Only a room answers
// here: outside one the picture is the user's to size however they like.
int roomResizable(int style) {
    return bakedRoomStyle(style) && roomModel(style)->resizable;
}

// Every room's own values as its row starts them, which is where they stay
// until the preferences are handed down. The light level starts at the same
// place in every room.
void roomLevelsFromTable(XrCtx* ctx) {
    for (int style = ROOM_STYLE_FIRST; style <= ROOM_STYLE_LAST; style++) {
        const RoomModel* m = roomModel(style);
        ctx->roomBrightness[style] = (int)roundf(m->dim * 100.0f);
        ctx->roomGlow[style] = m->glow != 0;
        ctx->roomLightLevel[style] = ROOM_LIGHT_DEFAULT;
        ctx->roomScreen[style] = (int)roundf(m->screenFraction * 100.0f);
    }
}

// How much of its anchor a style's room hangs the picture on, in whole
// percent. A room that cannot be resized hangs the whole of it whatever was
// saved for it.
int roomScreenPercent(XrCtx* ctx, int style) {
    if (!bakedRoomStyle(style)) {
        return ROOM_SCREEN_MAX;
    }
    return roomScreenClamp(ctx->roomScreen[style], roomResizable(style));
}

// Whether the glow goes up around the picture. In a room that is the room's
// own switch, and anywhere else the one app wide switch.
int roomGlowOn(XrCtx* ctx, int style) {
    return bakedRoomStyle(style) ? ctx->roomGlow[style] : ctx->ambilightOn;
}

// Whether the picture's size is under a hand or a thumb right now, which is
// when its every step would otherwise be a line in the log
static int roomSizeDragging(XrCtx* ctx) {
    return ctx->grabMode == GRAB_RESIZE
            || (ctx->cogDragSlider == COG_ROOM_ROW_SIZE && ctx->cogDragFace == COG_FACE_ROOM);
}

// How large a style is drawn, which is the size it was built at unless a
// property set inside the range says otherwise
static float roomScale(XrCtx* ctx, int style) {
    if (!bakedRoomStyle(style)) {
        return 1.0f;
    }
    float scale = ctx->roomScaleOverride > 0.0f ? ctx->roomScaleOverride
                                                : roomModel(style)->scale;
    if (scale < ROOM_SCALE_MIN) {
        scale = ROOM_SCALE_MIN;
    }
    if (scale > ROOM_SCALE_MAX) {
        scale = ROOM_SCALE_MAX;
    }
    return scale;
}

// How far the room's own pass has to see. Every room is drawn on its own, so
// the far plane is that room's rather than one number that has to suit all of
// them: the geometry's own reach with room to spare, the walls the table gives
// under that in case a model comes up short, and what every room was drawn with
// before as the floor, so a small room keeps the precision it had and a sky that
// runs to the horizon is inside the frustum.
static float roomFarPlane(const RoomParams* p, float reach) {
    float walls = p->halfWidth;
    if (fabsf(p->backZ) > walls) {
        walls = fabsf(p->backZ);
    }
    if (p->ceilingY > walls) {
        walls = p->ceilingY;
    }
    if (reach > walls) {
        walls = reach;
    }
    float far = walls * ROOM_FAR_MARGIN;
    return far < ROOM_FAR_MIN_M ? ROOM_FAR_MIN_M : far;
}

// How far down the room is turned as it draws, which is the room's own
// brightness row. Nothing is baked into the geometry from this, so the row and
// the property move it frame to frame with no rebuild behind them, and the
// property wins over the row.
static float roomDim(XrCtx* ctx) {
    if (ctx->roomDimOverride <= 0.0f) {
        int style = ctx->roomBuiltStyle;
        return bakedRoomStyle(style) ? ctx->roomBrightness[style] / 100.0f : ctx->roomDim;
    }
    float dim = ctx->roomDimOverride;
    if (dim < ROOM_DIM_MIN) {
        dim = ROOM_DIM_MIN;
    }
    if (dim > ROOM_DIM_MAX) {
        dim = ROOM_DIM_MAX;
    }
    return dim;
}

// In a 3d room the picture hangs on the far wall, so the placement the sliders
// and the grab produce is put aside on the way in and handed back on the way
// out. Nothing is written to preferences either way: what the user set up in a
// normal environment is still there when they come back to one.
void applyRoomPlacement(XrCtx* ctx, int style, float aspect, int reseeded) {
    int roomOn = style > 0;
    if (roomOn && !ctx->roomHoldingScreen) {
        // A drag, or the ease square after one, lands before the placement is
        // put aside, so what comes back on the way out is square to the head
        // rather than one frame of the ease (the wall's pose ends the ease)
        Vec3 headNow = { ctx->headPos.x, ctx->headPos.y, ctx->headPos.z };
        screenLevelSnap(&ctx->screenLevel, &ctx->screenPose, headNow);
        ctx->savedScreenPose = ctx->screenPose;
        ctx->savedScreenWidth = ctx->screenWidth;
        ctx->savedScreenRadius = ctx->screenRadius;
        ctx->savedScreenPlacedDistM = ctx->screenPlacedDistM;
        ctx->roomHoldingScreen = 1;
        // Anything held would spend the rest of the drag fighting the wall
        ctx->grabMode = GRAB_NONE;
    }
    else if (roomOn && reseeded) {
        // The panel's reset landed while the room had the screen. What it
        // seeded is the placement that should be waiting when the room ends.
        ctx->savedScreenPose = ctx->screenPose;
        ctx->savedScreenWidth = ctx->screenWidth;
        ctx->savedScreenRadius = ctx->screenRadius;
        ctx->savedScreenPlacedDistM = ctx->screenPlacedDistM;
    }
    else if (!roomOn && ctx->roomHoldingScreen) {
        ctx->screenPose = ctx->savedScreenPose;
        ctx->screenWidth = ctx->savedScreenWidth;
        ctx->screenRadius = ctx->savedScreenRadius;
        ctx->screenPlacedDistM = ctx->savedScreenPlacedDistM;
        ctx->roomHoldingScreen = 0;
        // A room's corner still held as the room went would carry on as a free
        // resize of the placement just handed back
        ctx->grabMode = GRAB_NONE;
        if (ctx->recentredInRoom) {
            ctx->recentredInRoom = 0;
            ctx->poseDirty = 1;
        }
    }
    if (!roomOn) {
        ctx->roomPlacedStyle = 0;
        return;
    }

    // The same scale the geometry was built at, so the picture and the walls
    // around it never disagree
    RoomParams p = roomParams(style, roomScale(ctx, style));
    // The room says how big its picture is, not the size slider: the anchor is
    // a known size and the picture is fitted inside it with its own shape
    // kept, so a taller film loses width rather than running up the wall, and
    // hung at the share of that the room's size row says
    float width = p.screenWidth;
    if (aspect > 0.0f && p.screenHeight > 0.0f && width * aspect > p.screenHeight) {
        width = p.screenHeight / aspect;
    }
    width *= roomScreenPercent(ctx, style) / 100.0f;
    // The clamps only catch a room whose own anchor does not fit its wall, and
    // an open room has no wall to fit: its anchor is hung as it is written
    if (!p.open) {
        float maxWidth = 2.0f * p.halfWidth - 0.4f;
        float maxHeight = (p.ceilingY - p.floorY) - 0.3f;
        if (width > maxWidth) {
            width = maxWidth;
        }
        if (width * aspect > maxHeight) {
            width = maxHeight / aspect;
        }
    }
    float height = width * aspect;
    // And hung where the whole of it is on the wall rather than through the
    // floor or the ceiling. The floor here is the one under the picture, not
    // the tier the viewer is on, which in a raked room is metres higher and
    // would push the picture back up the wall. An open room is left alone: its
    // picture is meant to stand above the room.
    float mount = p.screenMountY;
    if (!p.open) {
        float lowest = p.screenFloorY + height * 0.5f + 0.1f;
        float highest = p.ceilingY - height * 0.5f - 0.1f;
        if (mount < lowest) {
            mount = lowest;
        }
        if (mount > highest) {
            mount = highest;
        }
    }

    // Square to the wall and facing the viewer, the same identity orientation
    // the placement starts out with
    memset(&ctx->screenPose, 0, sizeof(ctx->screenPose));
    ctx->screenPose.orientation.w = 1.0f;
    ctx->screenPose.position.x = p.screenAt.x;
    ctx->screenPose.position.y = mount;
    ctx->screenPose.position.z = p.screenZ + p.screenProud;
    ctx->screenWidth = width;
    ctx->screenPlacedDistM = screenPlacedDistanceFromOrigin(ctx->screenPose);
    // Once per room and picture shape rather than every frame, and once for a
    // resize, when it lets go, rather than for every step of it
    if (style != ctx->roomPlacedStyle
            || (fabsf(width - ctx->roomPlacedWidth) > 0.001f && !roomSizeDragging(ctx))) {
        ctx->roomPlacedStyle = style;
        ctx->roomPlacedWidth = width;
        LOGEV("room %d hangs the picture %.2f by %.2f m, centre y %.2f z %.2f",
              style, width, height, mount, ctx->screenPose.position.z);
    }
}

// Whether everything a baked room is made of has arrived and belongs to the
// room being asked about: the model, and every atlas the model asks for. One
// room is resident, so a style whose turn it is waits here while its own set is
// read.
static int roomAssetsReady(XrCtx* ctx, int style) {
    if (!ctx->roomModelReady || ctx->roomModelStyle != style) {
        return 0;
    }
    for (int i = 0; i < ctx->roomAtlasCount; i++) {
        if (!ctx->roomTextureReady[i] || ctx->roomTextureStyle[i] != style) {
            return 0;
        }
    }
    return 1;
}

// Turns the loaded model into the layout the room's buffer is in. Nothing is
// generated here beyond the light: the shape, the texture coordinates and the
// colour all come off the model. A textured part carries no colour of its own
// and its atlas is mixed over the top of it as the part draws; a part painted
// from its vertex colours carries them here. The model arrives in its own
// space, so this is where the anchor and the scale go on. The normals are left
// alone, since a uniform scale does not turn them. Hands back how far the room
// runs from the viewer, which is what its far plane is worked out from, taken
// here because the vertices are being walked anyway.
static float buildModelRoomVertices(XrCtx* ctx, const RoomParams* p, float scale,
                                    float* verts) {
    float furthest = 0.0f;
    for (int i = 0; i < ctx->roomModelVertexCount; i++) {
        const float* src = ctx->roomModelVerts + (size_t)i * ROOM_MODEL_FLOATS;
        Vec3 pos = { (src[0] - p->anchor.x) * scale,
                     (src[1] - p->anchor.y) * scale,
                     (src[2] - p->anchor.z) * scale };
        float away = pos.x * pos.x + pos.y * pos.y + pos.z * pos.z;
        if (away > furthest) {
            furthest = away;
        }
        Vec3 normal = { src[3], src[4], src[5] };
        roomWriteVertex(p, verts, i, pos, src + 8, roomSpillWeight(p, pos, normal),
                        src[6], src[7]);
    }
    return sqrtf(furthest);
}

// Builds a style's room and hands it to the buffers. Called once for the first
// room and again whenever the picker moves to another: a one off pass over a
// few thousand vertices, which is cheaper than keeping every room resident for
// a switch that may never come.
static int uploadRoomGeometry(XrCtx* ctx, int style) {
    // No room, which is what a room whose assets have not arrived asks for. The
    // buffers empty and the layer clears black until they do.
    if (style <= 0) {
        ctx->roomVertexCount = 0;
        ctx->roomIndexCount = 0;
        ctx->roomPartCount = 0;
        ctx->roomFarZ = ROOM_FAR_MIN_M;
        ctx->roomClear[0] = 0.0f;
        ctx->roomClear[1] = 0.0f;
        ctx->roomClear[2] = 0.0f;
        return 1;
    }
    if (!bakedRoomStyle(style) || !roomAssetsReady(ctx, style)) {
        return 0;
    }
    float scale = roomScale(ctx, style);
    RoomParams params = roomParams(style, scale);
    int vertexCount = ctx->roomModelVertexCount;
    int indexCount = ctx->roomModelIndexCount;
    float* verts = malloc((size_t)vertexCount * ROOM_VERTEX_FLOATS * sizeof(float));
    if (verts == NULL) {
        LOGE("room geometry allocation failed");
        return 0;
    }
    float reach = buildModelRoomVertices(ctx, &params, scale, verts);
    if (ctx->roomVertexBuffer == 0) {
        glGenBuffers(1, &ctx->roomVertexBuffer);
    }
    glBindBuffer(GL_ARRAY_BUFFER, ctx->roomVertexBuffer);
    glBufferData(GL_ARRAY_BUFFER,
                 (GLsizeiptr)vertexCount * ROOM_VERTEX_FLOATS * sizeof(float),
                 verts, GL_STATIC_DRAW);
    if (ctx->roomIndexBuffer == 0) {
        glGenBuffers(1, &ctx->roomIndexBuffer);
    }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ctx->roomIndexBuffer);
    // The model's own indices, since the parts draw its vertices as they came
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)indexCount * sizeof(uint32_t),
                 ctx->roomModelIndices, GL_STATIC_DRAW);
    // Everything else in here draws from client arrays with no buffer bound,
    // so leaving one bound would turn their pointers into offsets
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    free(verts);

    ctx->roomVertexCount = vertexCount;
    ctx->roomIndexCount = indexCount;
    memcpy(ctx->roomParts, ctx->roomModelParts,
           (size_t)ctx->roomModelPartCount * sizeof(RoomMeshPart));
    ctx->roomPartCount = ctx->roomModelPartCount;
    ctx->roomFarZ = roomFarPlane(&params, reach);
    ctx->roomSpillGain = params.spillGain;
    ctx->roomTexMix = params.texMix;
    ctx->roomDim = params.dim;
    // A textured room has no wall shade to take this from, and its shell is
    // closed, so all this covers is the frame before the first draw
    ctx->roomClear[0] = 0.010f;
    ctx->roomClear[1] = 0.010f;
    ctx->roomClear[2] = 0.012f;
    LOGEV("room ready, style %d, scale %.2f, %d vertices, %d indices, %d parts, far %.0f m, "
          "open %d, resizable %d, screen %d percent of its anchor, glow %s, brightness %d, "
          "light level %d", style, scale, vertexCount, indexCount, ctx->roomPartCount,
          (double)ctx->roomFarZ, params.open, roomResizable(style),
          roomScreenPercent(ctx, style), ctx->roomGlow[style] ? "on" : "off",
          ctx->roomBrightness[style], ctx->roomLightLevel[style]);
    return 1;
}

// Which style can actually be built at this moment. A room cannot come up until
// its model and atlas have been read off the assets, so until they land there is
// nothing to draw and 0 comes back: the layer clears black and the picture hangs
// where the room will put it, which is a moment of void rather than a wrong room.
static int buildableRoomStyle(XrCtx* ctx, int style) {
    return roomAssetsReady(ctx, style) ? style : 0;
}

// How big each eye of the room's pass is drawn: what the runtime recommends per
// eye, capped by the chosen tier, so the room's edges are as sharp as the
// video layer sitting in front of them. A runtime that will not say what it
// wants gets a modest guess. Ultra takes a fixed size instead and only asks
// the runtime for its ceiling, since a recommendation is the one number it is
// trying to ignore. The controller models draw at the same size.
void worldEyeSize(XrCtx* ctx, int* outW, int* outH) {
    int tier = ctx->envResTier;
    int eyeW;
    int eyeH;
    if (tier == ENV_RES_ULTRA) {
        eyeW = ROOM_ULTRA_EYE;
        eyeH = ROOM_ULTRA_EYE;
        if (ctx->maxEyeWidth > 0 && eyeW > ctx->maxEyeWidth) {
            eyeW = ctx->maxEyeWidth;
        }
        if (ctx->maxEyeHeight > 0 && eyeH > ctx->maxEyeHeight) {
            eyeH = ctx->maxEyeHeight;
        }
    }
    else {
        int maxEye = tier == ENV_RES_LOW ? ROOM_MAX_EYE
                   : tier == ENV_RES_HIGH ? ROOM_MAX_EYE_FULL
                   : ROOM_MAX_EYE_STANDARD;
        eyeW = ctx->recommendedEyeWidth > 0 ? ctx->recommendedEyeWidth : 1024;
        eyeH = ctx->recommendedEyeHeight > 0 ? ctx->recommendedEyeHeight : 1024;
        if (tier == ENV_RES_LOW) {
            eyeW /= 2;
            eyeH /= 2;
        }
        if (eyeW > maxEye) {
            eyeW = maxEye;
        }
        if (eyeH > maxEye) {
            eyeH = maxEye;
        }
    }
    *outW = eyeW;
    *outH = eyeH;
}

// Creates the side-by-side eye swapchain + FBO + depth buffer ONLY when a baked 3D room is entered.
static int ensureRoomSwapchain(XrCtx* ctx) {
    if (ctx->roomSwapchain != XR_NULL_HANDLE && ctx->roomFbo != 0) {
        return 1;
    }
    if (ctx->session == XR_NULL_HANDLE) {
        return 0;
    }
    int eyeW = 0;
    int eyeH = 0;
    worldEyeSize(ctx, &eyeW, &eyeH);
    if (!createArtSwapchain(ctx, eyeW * ROOM_EYES, eyeH, "create room swapchain",
                            &ctx->roomSwapchain, &ctx->roomImages, &ctx->roomImageCount)) {
        return 0;
    }
    LOGEV("swapchains alive %d with the room's", ctx->swapchainsAlive);

    glGenRenderbuffers(1, &ctx->roomDepthBuffer);
    glBindRenderbuffer(GL_RENDERBUFFER, ctx->roomDepthBuffer);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, eyeW * ROOM_EYES, eyeH);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);

    glGenFramebuffers(1, &ctx->roomFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, ctx->roomFbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER,
                              ctx->roomDepthBuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    ctx->roomEyeWidth = eyeW;
    ctx->roomEyeHeight = eyeH;
    return 1;
}

// Frees the room eye swapchain and its FBO/depth buffer when no room is active
// or when swapchains must be reclaimed for a stereo video upgrade. The room
// shader, white stand-in, model, and atlases stay intact so re-entering a room
// recreates the swapchain cleanly via ensureRoomSwapchain().
void releaseRoomSwapchain(XrCtx* ctx) {
    if (ctx == NULL) {
        return;
    }
    destroyArtSwapchain(ctx, &ctx->roomSwapchain, &ctx->roomImages);
    ctx->roomImageCount = 0;
    if (ctx->roomFbo != 0) {
        glDeleteFramebuffers(1, &ctx->roomFbo);
        ctx->roomFbo = 0;
    }
    if (ctx->roomDepthBuffer != 0) {
        glDeleteRenderbuffers(1, &ctx->roomDepthBuffer);
        ctx->roomDepthBuffer = 0;
    }
    ctx->roomEyeWidth = 0;
    ctx->roomEyeHeight = 0;
    ctx->roomRendered = 0;
    ctx->ptWinLastRoomHeadValid = 0;
    ctx->ptWinLastRoomRenderNs = 0;
}

// Brings up everything the room draws with, the first frame that asks for it.
// A swapchain made mid session, the way the panels' art arrives.
static int initRoom(XrCtx* ctx) {
    if (ctx->roomReady) {
        return 1;
    }
    if (ctx->roomFailed || ctx->session == XR_NULL_HANDLE) {
        return 0;
    }
    ctx->roomFailed = 1;

    // The side by side colour swapchain and the depth buffer come to a couple
    // of hundred megabytes, which is the reason none of it exists until a room
    // is actually entered
    int tier = ctx->envResTier;
    if (!ensureRoomSwapchain(ctx)) {
        return 0;
    }
    int eyeW = ctx->roomEyeWidth;
    int eyeH = ctx->roomEyeHeight;

    GLuint vs = compileShader(GL_VERTEX_SHADER, ROOM_VERTEX_SRC);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, ROOM_FRAGMENT_SRC);
    if (vs == 0 || fs == 0) {
        return 0;
    }
    ctx->roomProgram = glCreateProgram();
    glAttachShader(ctx->roomProgram, vs);
    glAttachShader(ctx->roomProgram, fs);
    glBindAttribLocation(ctx->roomProgram, 0, "a_position");
    glBindAttribLocation(ctx->roomProgram, 1, "a_color");
    glBindAttribLocation(ctx->roomProgram, 2, "a_spill");
    glBindAttribLocation(ctx->roomProgram, 3, "a_uv");
    glLinkProgram(ctx->roomProgram);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = 0;
    glGetProgramiv(ctx->roomProgram, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[512];
        glGetProgramInfoLog(ctx->roomProgram, sizeof(log), NULL, log);
        LOGE("room program link failed: %s", log);
        return 0;
    }
    ctx->roomViewProjUniform = glGetUniformLocation(ctx->roomProgram, "u_viewproj");
    ctx->roomSpillGainUniform = glGetUniformLocation(ctx->roomProgram, "u_spillGain");
    ctx->roomTexMixUniform = glGetUniformLocation(ctx->roomProgram, "u_texMix");
    ctx->roomDimUniform = glGetUniformLocation(ctx->roomProgram, "u_dim");
    glUseProgram(ctx->roomProgram);
    glUniform1i(glGetUniformLocation(ctx->roomProgram, "u_ambi"), 0);
    glUniform1i(glGetUniformLocation(ctx->roomProgram, "u_room"), 1);

    // The atlas sampler is read whatever the mix is set to, so there is always
    // a complete texture on that unit even before an atlas has been loaded
    glGenTextures(1, &ctx->roomWhiteTexture);
    glBindTexture(GL_TEXTURE_2D, ctx->roomWhiteTexture);
    const unsigned char white[4] = { 255, 255, 255, 255 };
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    // Whichever room is being asked for, so the first frame is already the one
    // the picker is on rather than a rebuild later
    int wanted = roomEffective(ctx);
    int style = buildableRoomStyle(ctx, wanted);
    if (!uploadRoomGeometry(ctx, style)) {
        return 0;
    }
    ctx->roomBuiltStyle = style;
    ctx->roomWantedStyle = wanted;
    ctx->roomAssetsSeen = roomAssetsReady(ctx, wanted);
    ctx->roomShownSeen = style;
    ctx->roomWantedScale = roomScale(ctx, style);

    ctx->roomEyeWidth = eyeW;
    ctx->roomEyeHeight = eyeH;
    ctx->roomReady = 1;
    ctx->roomFailed = 0;
    const char* tierName = tier == ENV_RES_LOW ? "low"
                         : tier == ENV_RES_HIGH ? "high"
                         : tier == ENV_RES_ULTRA ? "ultra"
                         : "standard";
    LOGEV("room ready at %dx%d per eye, env res %s", eyeW, eyeH, tierName);
    return 1;
}

// Where both eyes are this frame in the requested reference space.
static int locateStereoViews(XrCtx* ctx, XrSpace space, XrView outViews[ROOM_EYES]) {
    XrViewLocateInfo locateInfo = { XR_TYPE_VIEW_LOCATE_INFO };
    locateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    locateInfo.displayTime = ctx->predictedDisplayTime;
    locateInfo.space = space;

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
    // Both bits, since a room drawn from an orientation with no position in it
    // would sit still while the head moves through the walls
    XrViewStateFlags needed = XR_VIEW_STATE_ORIENTATION_VALID_BIT
            | XR_VIEW_STATE_POSITION_VALID_BIT;
    if ((state.viewStateFlags & needed) != needed) {
        return 0;
    }

    for (int eye = 0; eye < ROOM_EYES; eye++) {
        outViews[eye] = views[eye];
    }
    updateEyeSeparationFromViews(ctx, views);
    return 1;
}

static int locateRoomViews(XrCtx* ctx) {
    if (!locateStereoViews(ctx, ctx->localSpace, ctx->roomViews)) {
        return 0;
    }
    ctx->roomViewsValid = 1;
    return 1;
}

// Locates the head pose in LOCAL space at predictedDisplayTime for M-a's
// paused/low-fps cinema room parallax refresh check (works even when the
// pointer is disabled and nativeUpdateInput skips head pose updates).
static int locateHeadInLocal(XrCtx* ctx, XrPosef* outPose) {
    if (ctx->session != XR_NULL_HANDLE && ctx->viewSpace != XR_NULL_HANDLE
            && ctx->localSpace != XR_NULL_HANDLE) {
        XrSpaceLocation loc = { XR_TYPE_SPACE_LOCATION };
        XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT
                | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
        if (XR_SUCCEEDED(xrLocateSpace(ctx->viewSpace, ctx->localSpace,
                                       ctx->predictedDisplayTime, &loc))
                && (loc.locationFlags & need) == need) {
            *outPose = loc.pose;
            return 1;
        }
    }
    if (ctx->headWorldPoseValid) {
        *outPose = ctx->headWorldPose;
        return 1;
    }
    return 0;
}

// Everything the room has to have built or rebuilt before it can be drawn.
// Kept out of the frame's timer query on purpose: a swapchain or a buffer
// created inside that window leaves this driver reporting garbage for every
// sample after it, so all of it happens before the query opens.
void prepareRoom(XrCtx* ctx) {
    if (ctx->roomFailed || !initRoom(ctx)) {
        return;
    }
    if (ctx->roomSwapchain == XR_NULL_HANDLE && !ensureRoomSwapchain(ctx)) {
        ctx->roomFailed = 1;
        LOGW("room swapchain creation failed in prepareRoom; marking room pass failed");
        return;
    }
    // The picker can move between rooms with the session running, a baked one
    // can be picked before its assets have arrived, and the scale property can
    // move under either. Nothing about any of them changes frame to frame, so
    // the work only happens when the style asked for, the readiness of those
    // assets or the scale has moved: a build that fails leaves whichever room
    // is already in the buffers and is not tried again.
    int wanted = roomEffective(ctx);
    // The wanted room's own, so a pair landing for one room is not taken for
    // the pair another is still waiting on
    int assets = roomAssetsReady(ctx, wanted);
    // Across a switch the room standing, until the next is whole (roomShown),
    // so the hold running out moves this on with nothing else having changed
    int style = roomShown(ctx);
    float scale = roomScale(ctx, style);
    if (wanted == ctx->roomWantedStyle && assets == ctx->roomAssetsSeen
            && style == ctx->roomShownSeen && scale == ctx->roomWantedScale) {
        return;
    }
    // Decided before the ask is recorded, since the scale is part of both
    int rebuild = style != ctx->roomBuiltStyle || scale != ctx->roomWantedScale;
    if (style > 0 && style != wanted && wanted != ctx->roomWantedStyle) {
        LOGEV("room %d picked, room %d stays drawn until it is in", wanted, style);
    }
    ctx->roomWantedStyle = wanted;
    ctx->roomAssetsSeen = assets;
    ctx->roomShownSeen = style;
    ctx->roomWantedScale = scale;

    if (rebuild && uploadRoomGeometry(ctx, style)) {
        ctx->roomBuiltStyle = style;
    }
}

// The room itself, once per eye into its half of the image. Only called with
// geometry in the buffers, from the pass below, which has the framebuffer bound
// and cleared.
static void drawRoomEyes(XrCtx* ctx) {
    glUseProgram(ctx->roomProgram);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, ctx->ambiTexture);
    // Nothing has been sampled off the video yet on the first frames, so the
    // room is just its baked self until there is, and the same for the option
    // turned off: the baked colours and the atlas stay, only the light the
    // picture throws goes. Deliberately not tied to the ambilight: the wash
    // inside a room and the glow around a floating screen are different
    // effects, and the colour sample they share is taken for either one. How
    // much of the room's gain goes on is the room's own light level.
    int lit = ctx->ambiSeeded && ctx->roomLightOn;
    int built = ctx->roomBuiltStyle;
    float level = bakedRoomStyle(built) ? ctx->roomLightLevel[built] / 100.0f : 1.0f;
    glUniform1f(ctx->roomSpillGainUniform, lit ? ctx->roomSpillGain * level : 0.0f);
    glUniform1f(ctx->roomDimUniform, roomDim(ctx));

    glBindBuffer(GL_ARRAY_BUFFER, ctx->roomVertexBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ctx->roomIndexBuffer);
    GLsizei stride = ROOM_VERTEX_FLOATS * sizeof(float);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (const void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, (const void*)(3 * sizeof(float)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, stride, (const void*)(6 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, stride, (const void*)(7 * sizeof(float)));
    glEnableVertexAttribArray(3);

    // The unit the parts bind their own atlas to as they draw
    glActiveTexture(GL_TEXTURE1);
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        glViewport(eye * ctx->roomEyeWidth, 0, ctx->roomEyeWidth, ctx->roomEyeHeight);

        float proj[16];
        float view[16];
        float viewProj[16];
        // Near enough to walk into a wall without it clipping, far enough to
        // hold whatever this room reaches to
        projectionFromFov(proj, ctx->roomViews[eye].fov, ROOM_NEAR_M, ctx->roomFarZ);
        viewFromPose(view, ctx->roomViews[eye].pose);
        matMul(viewProj, proj, view);
        glUniformMatrix4fv(ctx->roomViewProjUniform, 1, GL_FALSE, viewProj);

        // A part at a time, each from its own atlas or its own colours. A part
        // with no atlas is painted from the vertex colours the model came with,
        // so the mix goes the other way for it. Only ever an atlas of the room
        // in the buffers, so no frame can paint one room with another's, and
        // the white stand in only ever covers a room that lost one.
        for (int i = 0; i < ctx->roomPartCount; i++) {
            const RoomMeshPart* part = &ctx->roomParts[i];
            int textured = part->atlas >= 0;
            GLuint texture = ctx->roomWhiteTexture;
            if (textured && ctx->roomTextureReady[part->atlas]
                    && ctx->roomTextureStyle[part->atlas] == ctx->roomBuiltStyle) {
                texture = ctx->roomTextures[part->atlas];
            }
            glBindTexture(GL_TEXTURE_2D, texture);
            glUniform1f(ctx->roomTexMixUniform, textured ? ctx->roomTexMix : 0.0f);
            glDrawElements(GL_TRIANGLES, (GLsizei)part->indexCount, GL_UNSIGNED_INT,
                           (const void*)((size_t)part->firstIndex * sizeof(uint32_t)));
        }
    }
    // Every other pass leaves unit 0 the active one
    glActiveTexture(GL_TEXTURE0);
}

int ptWinShowsCutout(const XrCtx* ctx) {
    return ctx != NULL && ctx->alphaBlendSupported && !immersiveActive(ctx)
            && ctx->ptWin.enabled && ctx->ptWin.hasRegion;
}

int ptWinShowsOutline(const XrCtx* ctx) {
    return ctx != NULL && ctx->alphaBlendSupported && !immersiveActive(ctx)
            && ctx->ptWinEdit.mode != PT_EDIT_OFF && ctx->ptWin.hasRegion;
}

int ptWinHeadFadeActive(const XrCtx* ctx) {
    return ctx != NULL && ctx->alphaBlendSupported && !immersiveActive(ctx)
            && ctx->ptWinHeadFade > 1e-4f;
}

int ptWinNeedsAlphaBlend(const XrCtx* ctx) {
    return ptWinShowsCutout(ctx) || ptWinShowsOutline(ctx) || ptWinHeadFadeActive(ctx);
}

// True when Void, Dim, or Full-Passthrough-Edit needs the dedicated lightweight
// half-resolution RGBA8 no-depth backdrop swapchain (XR_SC_PT_BACKDROP).
// 3D rooms never use this swapchain; they apply the cutout directly in roomSwapchain.
int ptWinUsesBackdropSwapchain(XrCtx* ctx) {
    if (ctx == NULL || !ctx->alphaBlendSupported || immersiveActive(ctx)) {
        return 0;
    }
    int inRoom = roomEffective(ctx) > 0 && !ctx->passthrough;
    if (inRoom) {
        return 0;
    }
    if (ptWinShowsOutline(ctx)) {
        return 1;
    }
    if (ptWinShowsCutout(ctx) || ptWinHeadFadeActive(ctx)) {
        // Full un-dimmed passthrough already shows the real world everywhere.
        if (ctx->passthrough && !ctx->passthroughDim) {
            return 0;
        }
        return 1;
    }
    return 0;
}

static GLuint linkPtWinProgram(const char* vertSrc, const char* fragSrc,
                               const char* attrib0Name, const char* what) {
    GLuint vs = compileShader(GL_VERTEX_SHADER, vertSrc);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, fragSrc);
    if (vs == 0 || fs == 0) {
        if (vs != 0) glDeleteShader(vs);
        if (fs != 0) glDeleteShader(fs);
        return 0;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glBindAttribLocation(prog, 0, attrib0Name);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[512];
        glGetProgramInfoLog(prog, sizeof(log), NULL, log);
        LOGE("ptwin %s program link failed: %s", what, log);
        glDeleteProgram(prog);
        return 0;
    }
    return prog;
}

static int ensurePtWinPrograms(XrCtx* ctx) {
    if (ctx->ptWinCutProgram != 0 && ctx->ptWinOutlineProgram != 0
            && ctx->ptWinEdgeProgram != 0 && ctx->ptWinQuadVbo != 0
            && ctx->ptWinBoxVbo != 0 && ctx->ptWinBoxIbo != 0
            && ctx->ptWinEdgeVbo != 0 && ctx->ptWinEdgeIbo != 0) {
        return 1;
    }
    if (ctx->ptWinGlFailed) {
        return 0;
    }
    ctx->ptWinCutProgram = linkPtWinProgram(PT_WINDOW_BOX_VERTEX_SRC, PT_WINDOW_CUT_FRAGMENT_SRC,
                                            "a_pos", "cut");
    ctx->ptWinOutlineProgram = linkPtWinProgram(PT_WINDOW_VERTEX_SRC, PT_WINDOW_OUTLINE_FRAGMENT_SRC,
                                                "a_localXZ", "outline");
    ctx->ptWinEdgeProgram = linkPtWinProgram(PT_WINDOW_EDGE_VERTEX_SRC, PT_WINDOW_EDGE_FRAGMENT_SRC,
                                             "a_edge", "edge");
    if (ctx->ptWinCutProgram == 0 || ctx->ptWinOutlineProgram == 0
            || ctx->ptWinEdgeProgram == 0) {
        destroyPassthroughWindowGl(ctx);
        ctx->ptWinGlFailed = 1;
        return 0;
    }
    ctx->ptWinCutFullScreenUniform = glGetUniformLocation(ctx->ptWinCutProgram, "u_fullScreen");
    ctx->ptWinCutBoxViewProjUniform = glGetUniformLocation(ctx->ptWinCutProgram, "u_boxViewProj");
    ctx->ptWinCutOuterHalfExtUniform = glGetUniformLocation(ctx->ptWinCutProgram, "u_outerHalfExt");
    ctx->ptWinCutRayOriginUniform = glGetUniformLocation(ctx->ptWinCutProgram, "u_rayOriginLocal");
    ctx->ptWinCutEyeToBoxRotUniform = glGetUniformLocation(ctx->ptWinCutProgram, "u_eyeToBoxRot");
    ctx->ptWinCutFovTangentsUniform = glGetUniformLocation(ctx->ptWinCutProgram, "u_fovTangents");
    ctx->ptWinCutBoxHalfExtRadUniform = glGetUniformLocation(ctx->ptWinCutProgram, "u_boxHalfExtRad");
    ctx->ptWinCutFeatherUniform = glGetUniformLocation(ctx->ptWinCutProgram, "u_feather");
    ctx->ptWinCutHeadFadeUniform = glGetUniformLocation(ctx->ptWinCutProgram, "u_headFade");
    ctx->ptWinCutBoxCutUniform = glGetUniformLocation(ctx->ptWinCutProgram, "u_boxCut");

    ctx->ptWinOutlineViewProjUniform = glGetUniformLocation(ctx->ptWinOutlineProgram, "u_viewProj");
    ctx->ptWinOutlineCenterUniform = glGetUniformLocation(ctx->ptWinOutlineProgram, "u_center");
    ctx->ptWinOutlineCosSinUniform = glGetUniformLocation(ctx->ptWinOutlineProgram, "u_cosSin");
    ctx->ptWinOutlineQuadHalfUniform = glGetUniformLocation(ctx->ptWinOutlineProgram, "u_quadHalfExt");
    ctx->ptWinOutlineRectUniform = glGetUniformLocation(ctx->ptWinOutlineProgram, "u_rectParams");
    ctx->ptWinOutlineHoverCornerUniform = glGetUniformLocation(ctx->ptWinOutlineProgram, "u_hoverCorner");
    ctx->ptWinOutlineActiveCornerUniform = glGetUniformLocation(ctx->ptWinOutlineProgram, "u_activeCorner");
    ctx->ptWinOutlinePulseUniform = glGetUniformLocation(ctx->ptWinOutlineProgram, "u_pulse");
    ctx->ptWinOutlineAlphaUniform = glGetUniformLocation(ctx->ptWinOutlineProgram, "u_outlineAlpha");
    ctx->ptWinOutlineShowCornersUniform = glGetUniformLocation(ctx->ptWinOutlineProgram, "u_showCorners");

    ctx->ptWinEdgeViewProjUniform = glGetUniformLocation(ctx->ptWinEdgeProgram, "u_viewProj");
    ctx->ptWinEdgeEyePosUniform = glGetUniformLocation(ctx->ptWinEdgeProgram, "u_eyePos");
    ctx->ptWinEdgeCenterUniform = glGetUniformLocation(ctx->ptWinEdgeProgram, "u_center");
    ctx->ptWinEdgeCosSinUniform = glGetUniformLocation(ctx->ptWinEdgeProgram, "u_cosSin");
    ctx->ptWinEdgeRectUniform = glGetUniformLocation(ctx->ptWinEdgeProgram, "u_rectParams");
    ctx->ptWinEdgeHalfWidthUniform = glGetUniformLocation(ctx->ptWinEdgeProgram, "u_halfRibbonW");
    ctx->ptWinEdgeAlphaUniform = glGetUniformLocation(ctx->ptWinEdgeProgram, "u_edgeAlpha");
    ctx->ptWinEdgePulseUniform = glGetUniformLocation(ctx->ptWinEdgeProgram, "u_pulse");

    static const float unitQuad[8] = {
        -1.0f, -1.0f,
         1.0f, -1.0f,
        -1.0f,  1.0f,
         1.0f,  1.0f
    };
    glGenBuffers(1, &ctx->ptWinQuadVbo);
    glBindBuffer(GL_ARRAY_BUFFER, ctx->ptWinQuadVbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(unitQuad), unitQuad, GL_STATIC_DRAW);

    // Outward CCW unit cube [-1, +1]^3 for front-face-culled bounding-box cutout.
    static const float unitBoxVerts[8 * 3] = {
        -1.0f, -1.0f, -1.0f,
         1.0f, -1.0f, -1.0f,
         1.0f,  1.0f, -1.0f,
        -1.0f,  1.0f, -1.0f,
        -1.0f, -1.0f,  1.0f,
         1.0f, -1.0f,  1.0f,
         1.0f,  1.0f,  1.0f,
        -1.0f,  1.0f,  1.0f
    };
    static const uint16_t unitBoxIndices[36] = {
        0, 3, 2,  0, 2, 1, // -Z
        4, 5, 6,  4, 6, 7, // +Z
        0, 4, 7,  0, 7, 3, // -X
        1, 2, 6,  1, 6, 5, // +X
        0, 1, 5,  0, 5, 4, // -Y
        3, 7, 6,  3, 6, 2  // +Y
    };
    glGenBuffers(1, &ctx->ptWinBoxVbo);
    glBindBuffer(GL_ARRAY_BUFFER, ctx->ptWinBoxVbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(unitBoxVerts), unitBoxVerts, GL_STATIC_DRAW);
    glGenBuffers(1, &ctx->ptWinBoxIbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ctx->ptWinBoxIbo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(unitBoxIndices), unitBoxIndices, GL_STATIC_DRAW);

    // Four vertical corner ribbons (cornerIdx, sideSign, yFrac).
    float edgeVerts[4 * 4 * 3];
    uint16_t edgeIndices[4 * 6];
    for (int c = 0; c < 4; c++) {
        int vb = c * 4;
        float cf = (float)c;
        edgeVerts[(vb + 0) * 3 + 0] = cf; edgeVerts[(vb + 0) * 3 + 1] = -1.0f; edgeVerts[(vb + 0) * 3 + 2] = 0.0f;
        edgeVerts[(vb + 1) * 3 + 0] = cf; edgeVerts[(vb + 1) * 3 + 1] =  1.0f; edgeVerts[(vb + 1) * 3 + 2] = 0.0f;
        edgeVerts[(vb + 2) * 3 + 0] = cf; edgeVerts[(vb + 2) * 3 + 1] =  1.0f; edgeVerts[(vb + 2) * 3 + 2] = 1.0f;
        edgeVerts[(vb + 3) * 3 + 0] = cf; edgeVerts[(vb + 3) * 3 + 1] = -1.0f; edgeVerts[(vb + 3) * 3 + 2] = 1.0f;
        int ib = c * 6;
        edgeIndices[ib + 0] = (uint16_t)(vb + 0);
        edgeIndices[ib + 1] = (uint16_t)(vb + 1);
        edgeIndices[ib + 2] = (uint16_t)(vb + 2);
        edgeIndices[ib + 3] = (uint16_t)(vb + 0);
        edgeIndices[ib + 4] = (uint16_t)(vb + 2);
        edgeIndices[ib + 5] = (uint16_t)(vb + 3);
    }
    glGenBuffers(1, &ctx->ptWinEdgeVbo);
    glBindBuffer(GL_ARRAY_BUFFER, ctx->ptWinEdgeVbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(edgeVerts), edgeVerts, GL_STATIC_DRAW);
    glGenBuffers(1, &ctx->ptWinEdgeIbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ctx->ptWinEdgeIbo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(edgeIndices), edgeIndices, GL_STATIC_DRAW);

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    return 1;
}

// Lazily creates the lightweight half-resolution side-by-side RGBA8 backdrop
// swapchain + color-only FBO (no depth buffer, no room shader compilation).
static int ensurePtBackdropSwapchain(XrCtx* ctx) {
    if (ctx->ptBackdropSwapchain != XR_NULL_HANDLE) {
        // The FBO is shared GL state that destroyPassthroughWindowGl may have
        // dropped; the swapchain itself stays, so never create a second one.
        if (ctx->ptBackdropFbo == 0) {
            glGenFramebuffers(1, &ctx->ptBackdropFbo);
        }
        return ctx->ptBackdropFbo != 0;
    }
    if (ctx->ptBackdropFailed || ctx->session == XR_NULL_HANDLE) {
        return 0;
    }
    int fullW = 0;
    int fullH = 0;
    worldEyeSize(ctx, &fullW, &fullH);
    int eyeW = (fullW / 2) & ~3;
    int eyeH = (fullH / 2) & ~3;
    if (eyeW < 256) eyeW = 256;
    if (eyeH < 256) eyeH = 256;

    if (!createArtSwapchain(ctx, eyeW * ROOM_EYES, eyeH, "create pt backdrop swapchain",
                            &ctx->ptBackdropSwapchain, &ctx->ptBackdropImages,
                            &ctx->ptBackdropImageCount)) {
        ctx->ptBackdropFailed = 1;
        return 0;
    }
    glGenFramebuffers(1, &ctx->ptBackdropFbo);
    ctx->ptBackdropEyeW = eyeW;
    ctx->ptBackdropEyeH = eyeH;
    ctx->ptBackdropRendered = 0;
    ctx->ptBackdropViewsValid = 0;
    ctx->ptBackdropEnvKind = 0;
    LOGEV("pt backdrop ready at %dx%d per eye (no depth), swapchains alive %d",
          eyeW, eyeH, ctx->swapchainsAlive);
    return 1;
}

void releasePtBackdropSwapchain(XrCtx* ctx) {
    if (ctx == NULL) {
        return;
    }
    destroyArtSwapchain(ctx, &ctx->ptBackdropSwapchain, &ctx->ptBackdropImages);
    ctx->ptBackdropImageCount = 0;
    if (ctx->ptBackdropFbo != 0) {
        glDeleteFramebuffers(1, &ctx->ptBackdropFbo);
        ctx->ptBackdropFbo = 0;
    }
    ctx->ptBackdropEyeW = 0;
    ctx->ptBackdropEyeH = 0;
    ctx->ptBackdropRendered = 0;
    ctx->ptBackdropViewsValid = 0;
    ctx->ptBackdropEnvKind = 0;
    ctx->ptBackdropFailed = 0;
}

void destroyPassthroughWindowGl(XrCtx* ctx) {
    if (ctx == NULL) {
        return;
    }
    if (ctx->ptWinQuadVbo != 0) {
        glDeleteBuffers(1, &ctx->ptWinQuadVbo);
        ctx->ptWinQuadVbo = 0;
    }
    if (ctx->ptWinBoxVbo != 0) {
        glDeleteBuffers(1, &ctx->ptWinBoxVbo);
        ctx->ptWinBoxVbo = 0;
    }
    if (ctx->ptWinBoxIbo != 0) {
        glDeleteBuffers(1, &ctx->ptWinBoxIbo);
        ctx->ptWinBoxIbo = 0;
    }
    if (ctx->ptWinEdgeVbo != 0) {
        glDeleteBuffers(1, &ctx->ptWinEdgeVbo);
        ctx->ptWinEdgeVbo = 0;
    }
    if (ctx->ptWinEdgeIbo != 0) {
        glDeleteBuffers(1, &ctx->ptWinEdgeIbo);
        ctx->ptWinEdgeIbo = 0;
    }
    if (ctx->ptWinCutProgram != 0) {
        glDeleteProgram(ctx->ptWinCutProgram);
        ctx->ptWinCutProgram = 0;
    }
    if (ctx->ptWinOutlineProgram != 0) {
        glDeleteProgram(ctx->ptWinOutlineProgram);
        ctx->ptWinOutlineProgram = 0;
    }
    if (ctx->ptWinEdgeProgram != 0) {
        glDeleteProgram(ctx->ptWinEdgeProgram);
        ctx->ptWinEdgeProgram = 0;
    }
    if (ctx->ptBackdropFbo != 0) {
        glDeleteFramebuffers(1, &ctx->ptBackdropFbo);
        ctx->ptBackdropFbo = 0;
    }
}

// Steps the smooth ~150 ms head-inside-box full-passthrough fade once per
// display frame (called before room and backdrop rendering so both see the
// exact same fade value). Starts fading in only when an eye enters strictly
// inside the 3D volume (0 cm margin), and fades back out only once both eyes
// are at least PT_WIN_HEAD_EXIT_HYST_M (3 cm) outside the volume. Turning the
// cutout off while inside fades smoothly back to 0; focus loss and splash
// hard-reset immediately.
void updatePassthroughWindowHeadFade(XrCtx* ctx) {
    if (ctx == NULL) {
        return;
    }
    int hardReset = (!ctx->shouldRender || ctx->sessionState != XR_SESSION_STATE_FOCUSED
                     || ctx->splash.phase != SPLASH_GONE
                     || !ctx->alphaBlendSupported || immersiveActive(ctx)) ? 1 : 0;
    if (hardReset) {
        XrPosef zeroPose;
        memset(&zeroPose, 0, sizeof(zeroPose));
        zeroPose.orientation.w = 1.0f;
        ctx->ptWinHeadFade = ptWinStepHeadFade(&ctx->ptWinHeadInside,
                                               &ctx->ptWinHeadFadeProg,
                                               1, 0, 0, NULL, zeroPose, 0.0f, 0.0f);
        ctx->ptWinHeadFadeLastNs = 0;
        return;
    }
    int cutoutOn = ptWinShowsCutout(ctx) ? 1 : 0;
    if (!cutoutOn && ctx->ptWinHeadFadeProg <= 0.0f && ctx->ptWinHeadFade <= 0.0f) {
        ctx->ptWinHeadInside = 0;
        ctx->ptWinHeadFadeLastNs = 0;
        return;
    }
    int64_t tNow = ctx->predictedDisplayTime;
    float dt = 0.0f;
    if (ctx->ptWinHeadFadeLastNs != 0 && tNow > ctx->ptWinHeadFadeLastNs) {
        dt = (float)((double)(tNow - ctx->ptWinHeadFadeLastNs) * 1e-9);
    }
    ctx->ptWinHeadFadeLastNs = tNow;

    XrPosef headPose;
    memset(&headPose, 0, sizeof(headPose));
    headPose.orientation.w = 1.0f;
    int headValid = cutoutOn ? locateHeadInLocal(ctx, &headPose) : 0;
    float halfIpd = ctx->eyeSeparationValid ? (ctx->eyeSeparationM * 0.5f) : 0.032f;
    ctx->ptWinHeadFade = ptWinStepHeadFade(&ctx->ptWinHeadInside,
                                           &ctx->ptWinHeadFadeProg,
                                           0, cutoutOn, headValid,
                                           &ctx->ptWin, headPose, halfIpd, dt);
    if (!cutoutOn && ctx->ptWinHeadFadeProg <= 0.0f) {
        ctx->ptWinHeadFadeLastNs = 0;
    }
}

// Renders the analytic 3D rounded-box passthrough cutout (or fullscreen head
// fade-out when boxCut == 0) into the currently bound FBO (room or half-res
// backdrop) with zero face overlap / double-darkening and linear-light sRGB
// blending. Uses a front-face-culled bounding box during normal viewing
// (skipping ~80-90% of pixels) and switches seamlessly to a fullscreen NDC pass
// whenever an eye is within 16 cm of the box, during the 150 ms head-inside
// fade, or when fading back out after the cutout is turned off.
static int drawPtWinCutEyes(XrCtx* ctx, int eyeW, int eyeH,
                            const XrView views[ROOM_EYES],
                            float farZ, int restoreDepthTest, int boxCut) {
    if (!ensurePtWinPrograms(ctx) || (boxCut && !ctx->ptWin.hasRegion)) {
        return 0;
    }
    Vec3 midCenter, halfExt;
    ptWinBoxLocalCenterAndHalfExtents(&ctx->ptWin, &midCenter, &halfExt);
    float cosY = cosf(ctx->ptWin.yaw);
    float sinY = sinf(ctx->ptWin.yaw);
    float feather = ctx->ptWin.feather > 1e-5f ? ctx->ptWin.feather : PT_WIN_FEATHER_M;
    float clipFar = farZ > 1.0f ? farZ : ROOM_FAR_MIN_M;

    float boxModel[16] = {
        cosY,  0.0f, -sinY, 0.0f,
        0.0f,  1.0f,  0.0f, 0.0f,
        sinY,  0.0f,  cosY, 0.0f,
        midCenter.x, midCenter.y, midCenter.z, 1.0f
    };

    glDisableVertexAttribArray(1);
    glDisableVertexAttribArray(2);
    glDisableVertexAttribArray(3);
    glEnableVertexAttribArray(0);

    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_ZERO, GL_SRC_COLOR, GL_ZERO, GL_SRC_ALPHA);

    glUseProgram(ctx->ptWinCutProgram);
    glUniform3f(ctx->ptWinCutOuterHalfExtUniform,
                halfExt.x + feather, halfExt.y + feather, halfExt.z + feather);
    glUniform4f(ctx->ptWinCutBoxHalfExtRadUniform,
                halfExt.x, halfExt.y, halfExt.z, ctx->ptWin.cornerRadius);
    glUniform1f(ctx->ptWinCutFeatherUniform, feather);
    glUniform1f(ctx->ptWinCutHeadFadeUniform, ctx->ptWinHeadFade);
    glUniform1i(ctx->ptWinCutBoxCutUniform, boxCut ? 1 : 0);

    for (int eye = 0; eye < ROOM_EYES; eye++) {
        glViewport(eye * eyeW, 0, eyeW, eyeH);
        Vec3 eyePos = {
            views[eye].pose.position.x,
            views[eye].pose.position.y,
            views[eye].pose.position.z
        };
        Vec3 rayOriginLocal = ptWinWorldToBoxLocal(&ctx->ptWin, eyePos);
        glUniform3f(ctx->ptWinCutRayOriginUniform,
                    rayOriginLocal.x, rayOriginLocal.y, rayOriginLocal.z);

        float eyeSdf = boxCut ? ptWinBoxPointSdf(&ctx->ptWin, eyePos) : 0.0f;
        int useFullScreen = (!boxCut || ctx->ptWinHeadFade > 1e-4f || eyeSdf <= 0.16f) ? 1 : 0;
        glUniform1i(ctx->ptWinCutFullScreenUniform, useFullScreen);

        if (useFullScreen) {
            XrQuaternionf qEye = quatNorm(views[eye].pose.orientation);
            Vec3 ex = ptWinWorldDirToBoxLocal(&ctx->ptWin, quatRotate(qEye, (Vec3){ 1.0f, 0.0f, 0.0f }));
            Vec3 ey = ptWinWorldDirToBoxLocal(&ctx->ptWin, quatRotate(qEye, (Vec3){ 0.0f, 1.0f, 0.0f }));
            Vec3 ez = ptWinWorldDirToBoxLocal(&ctx->ptWin, quatRotate(qEye, (Vec3){ 0.0f, 0.0f, 1.0f }));
            float rot9[9] = {
                ex.x, ex.y, ex.z,
                ey.x, ey.y, ey.z,
                ez.x, ez.y, ez.z
            };
            glUniformMatrix3fv(ctx->ptWinCutEyeToBoxRotUniform, 1, GL_FALSE, rot9);
            glUniform4f(ctx->ptWinCutFovTangentsUniform,
                        tanf(views[eye].fov.angleLeft), tanf(views[eye].fov.angleRight),
                        tanf(views[eye].fov.angleDown), tanf(views[eye].fov.angleUp));
            glDisable(GL_CULL_FACE);
            glBindBuffer(GL_ARRAY_BUFFER, ctx->ptWinQuadVbo);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (const void*)0);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        } else {
            float proj[16];
            float view[16];
            float viewProj[16];
            float boxViewProj[16];
            projectionFromFov(proj, views[eye].fov, ROOM_NEAR_M, clipFar);
            viewFromPose(view, views[eye].pose);
            matMul(viewProj, proj, view);
            matMul(boxViewProj, viewProj, boxModel);
            glUniformMatrix4fv(ctx->ptWinCutBoxViewProjUniform, 1, GL_FALSE, boxViewProj);
            glFrontFace(GL_CCW);
            glEnable(GL_CULL_FACE);
            glCullFace(GL_FRONT);
            glBindBuffer(GL_ARRAY_BUFFER, ctx->ptWinBoxVbo);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ctx->ptWinBoxIbo);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, (const void*)0);
            glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, (const void*)0);
        }
    }

    glDisable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
    glDisable(GL_BLEND);
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_TRUE);
    if (restoreDepthTest) {
        glEnable(GL_DEPTH_TEST);
    } else {
        glDisable(GL_DEPTH_TEST);
    }
    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glDisableVertexAttribArray(2);
    glDisableVertexAttribArray(3);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glUseProgram(0);
    return 1;
}

// Renders the edit-mode glowing desk outline + four corner handles AND a faint
// 3D volume wireframe (4 vertical corner ribbons + top rounded rectangle at low
// alpha, gently brightened while adjusting box height).
static int drawPtWinOutlineEyes(XrCtx* ctx, int eyeW, int eyeH,
                                const XrView views[ROOM_EYES],
                                float farZ, int restoreDepthTest) {
    if (!ensurePtWinPrograms(ctx) || !ctx->ptWin.hasRegion) {
        return 0;
    }
    float halfW = ctx->ptWin.width * 0.5f;
    float halfD = ctx->ptWin.depth * 0.5f;
    float boxH = ptWinClampHeight(ctx->ptWin.boxHeight);
    float qx = halfW + PT_WIN_QUAD_MARGIN_M;
    float qz = halfD + PT_WIN_QUAD_MARGIN_M;
    float cosY = cosf(ctx->ptWin.yaw);
    float sinY = sinf(ctx->ptWin.yaw);
    float clipFar = farZ > 1.0f ? farZ : ROOM_FAR_MIN_M;
    double sec = (double)(nowNs() % 10000000000LL) * 1e-9;
    float pulse = 0.88f + 0.12f * sinf((float)(sec * 4.5));
    float volumeAlpha = ctx->ptWinEdit.heightAdjusting ? 0.55f : 0.28f;
    float edgeAlpha = ctx->ptWinEdit.heightAdjusting ? 0.50f : 0.25f;

    glDisableVertexAttribArray(1);
    glDisableVertexAttribArray(2);
    glDisableVertexAttribArray(3);
    glEnableVertexAttribArray(0);

    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    float viewProjEyes[ROOM_EYES][16];
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        float proj[16];
        float view[16];
        projectionFromFov(proj, views[eye].fov, ROOM_NEAR_M, clipFar);
        viewFromPose(view, views[eye].pose);
        matMul(viewProjEyes[eye], proj, view);
    }

    // 1. Faint vertical corner edges (behind horizontal outlines).
    glUseProgram(ctx->ptWinEdgeProgram);
    glBindBuffer(GL_ARRAY_BUFFER, ctx->ptWinEdgeVbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ctx->ptWinEdgeIbo);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, (const void*)0);
    glUniform3f(ctx->ptWinEdgeCenterUniform,
                ctx->ptWin.center.x, ctx->ptWin.center.y, ctx->ptWin.center.z);
    glUniform2f(ctx->ptWinEdgeCosSinUniform, cosY, sinY);
    glUniform4f(ctx->ptWinEdgeRectUniform, halfW, halfD, ctx->ptWin.cornerRadius, boxH);
    glUniform1f(ctx->ptWinEdgeHalfWidthUniform, 0.012f);
    glUniform1f(ctx->ptWinEdgeAlphaUniform, edgeAlpha);
    glUniform1f(ctx->ptWinEdgePulseUniform, pulse);
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        glViewport(eye * eyeW, 0, eyeW, eyeH);
        glUniformMatrix4fv(ctx->ptWinEdgeViewProjUniform, 1, GL_FALSE, viewProjEyes[eye]);
        glUniform3f(ctx->ptWinEdgeEyePosUniform,
                    views[eye].pose.position.x,
                    views[eye].pose.position.y,
                    views[eye].pose.position.z);
        glDrawElements(GL_TRIANGLES, 24, GL_UNSIGNED_SHORT, (const void*)0);
    }

    // 2. Faint top rounded rectangle + full-brightness desk outline with corner handles.
    glUseProgram(ctx->ptWinOutlineProgram);
    glBindBuffer(GL_ARRAY_BUFFER, ctx->ptWinQuadVbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (const void*)0);
    glUniform2f(ctx->ptWinOutlineCosSinUniform, cosY, sinY);
    glUniform2f(ctx->ptWinOutlineQuadHalfUniform, qx, qz);
    glUniform4f(ctx->ptWinOutlineRectUniform,
                halfW, halfD, ctx->ptWin.cornerRadius, ctx->ptWin.feather);
    glUniform1i(ctx->ptWinOutlineHoverCornerUniform, ctx->ptWinEdit.hoverCorner);
    glUniform1i(ctx->ptWinOutlineActiveCornerUniform, ctx->ptWinEdit.activeCorner);
    glUniform1f(ctx->ptWinOutlinePulseUniform, pulse);

    // Top rectangle (faint, no corner handles)
    glUniform3f(ctx->ptWinOutlineCenterUniform,
                ctx->ptWin.center.x, ctx->ptWin.center.y + boxH, ctx->ptWin.center.z);
    glUniform1f(ctx->ptWinOutlineAlphaUniform, volumeAlpha);
    glUniform1i(ctx->ptWinOutlineShowCornersUniform, 0);
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        glViewport(eye * eyeW, 0, eyeW, eyeH);
        glUniformMatrix4fv(ctx->ptWinOutlineViewProjUniform, 1, GL_FALSE, viewProjEyes[eye]);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }

    // Desk plane rectangle (crisp amber + four corner resize handles)
    glUniform3f(ctx->ptWinOutlineCenterUniform,
                ctx->ptWin.center.x, ctx->ptWin.center.y, ctx->ptWin.center.z);
    glUniform1f(ctx->ptWinOutlineAlphaUniform, 1.0f);
    glUniform1i(ctx->ptWinOutlineShowCornersUniform, 1);
    for (int eye = 0; eye < ROOM_EYES; eye++) {
        glViewport(eye * eyeW, 0, eyeW, eyeH);
        glUniformMatrix4fv(ctx->ptWinOutlineViewProjUniform, 1, GL_FALSE, viewProjEyes[eye]);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }

    glDisable(GL_BLEND);
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_TRUE);
    if (restoreDepthTest) {
        glEnable(GL_DEPTH_TEST);
    } else {
        glDisable(GL_DEPTH_TEST);
    }
    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glDisableVertexAttribArray(2);
    glDisableVertexAttribArray(3);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glUseProgram(0);
    return 1;
}

// Draws the room into its own image, one half per eye. The layer that shows it
// is submitted in endFrame, with the very poses drawn from here. Nothing is
// created in here: prepareRoom has already been round.
void renderRoom(XrCtx* ctx) {
    if (!ctx->roomReady || ctx->roomFailed || ctx->roomSwapchain == XR_NULL_HANDLE) {
        return;
    }
    // A frame the eyes could not be located for keeps the image it already
    // has. The layer still goes up, with the poses that image was drawn from.
    if (!locateRoomViews(ctx)) {
        return;
    }

    uint32_t index = 0;
    XrSwapchainImageAcquireInfo acquire = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
    if (!checkXr(xrAcquireSwapchainImage(ctx->roomSwapchain, &acquire, &index),
                 "acquire room image")) {
        return;
    }
    XrSwapchainImageWaitInfo wait = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
    wait.timeout = XR_INFINITE_DURATION;
    xrWaitSwapchainImage(ctx->roomSwapchain, &wait);

    // Opened only now, with the image in hand: this driver hands back wrapped
    // nonsense for a query that spans the compositor wait above
    int roomTiming = ctx->timerSupported && !ctx->captureRequested && !ctx->gpuTimerActive
            && !ctx->roomTimerPending[ctx->roomTimerSlot];
    if (roomTiming) {
        pfnBeginQuery(GL_TIME_ELAPSED_EXT, ctx->roomTimerQueries[ctx->roomTimerSlot]);
        ctx->gpuTimerActive = 1;
        ctx->roomTimerFrameSeq[ctx->roomTimerSlot] = ctx->renderFrameSeq;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, ctx->roomFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           ctx->roomImages[index].image, 0);
    // Once, on the first frame drawn. The colour attachment is a swapchain
    // image, so this is the first point the pair of them can be checked, and a
    // room that never appears is otherwise silent.
    if (!ctx->roomRendered) {
        GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            LOGE("room framebuffer incomplete: 0x%x", status);
        }
    }
    // The colours below are authored the way the video arrives, already gamma
    // encoded, so the write must not encode them a second time
    if (ctx->srgbWriteControl) {
        glDisable(GL_FRAMEBUFFER_SRGB_EXT);
    }

    int boxCut = ptWinShowsCutout(ctx) ? 1 : 0;
    int applyCutPass = (boxCut || ptWinHeadFadeActive(ctx)) ? 1 : 0;
    int fullHeadPassthrough = applyCutPass && ctx->ptWinHeadFade >= 0.9999f;
    if (fullHeadPassthrough) {
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClearDepthf(1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    } else {
        glClearColor(ctx->roomClear[0], ctx->roomClear[1], ctx->roomClear[2], 1.0f);
        glClearDepthf(1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glEnable(GL_DEPTH_TEST);

        // Nothing until the room's model and atlas have both landed: the clear
        // above is the whole pass until they do
        if (ctx->roomIndexCount > 0) {
            drawRoomEyes(ctx);
        }
    }

    int cutDrawn = fullHeadPassthrough ? 1 : 0;
    int outlineDrawn = 0;
    if (applyCutPass && !fullHeadPassthrough) {
        cutDrawn = drawPtWinCutEyes(ctx, ctx->roomEyeWidth, ctx->roomEyeHeight,
                                    ctx->roomViews, ctx->roomFarZ, 1, boxCut);
    }
    if (ptWinShowsOutline(ctx)) {
        outlineDrawn = drawPtWinOutlineEyes(ctx, ctx->roomEyeWidth, ctx->roomEyeHeight,
                                            ctx->roomViews, ctx->roomFarZ, 1);
    }
    ctx->ptWinRoomHasCut = (cutDrawn || outlineDrawn) ? 1 : 0;
    ctx->ptWinRoomGen = ctx->ptWinStateGen;
    ctx->ptWinRoomHeadFade = applyCutPass ? ctx->ptWinHeadFade : 0.0f;

    if (roomTiming) {
        pfnEndQuery(GL_TIME_ELAPSED_EXT);
        ctx->gpuTimerActive = 0;
        ctx->roomTimerPending[ctx->roomTimerSlot] = 1;
        ctx->roomTimerPendingFrames[ctx->roomTimerSlot] = 0;
        ctx->roomTimerSlot = 1 - ctx->roomTimerSlot;
    }

    glDisable(GL_DEPTH_TEST);
    // Handed back cleanly per renderRoom's contract: no buffers bound and no
    // stale room attrib arrays left enabled.
    glDisableVertexAttribArray(2);
    glDisableVertexAttribArray(3);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    XrSwapchainImageReleaseInfo release = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
    xrReleaseSwapchainImage(ctx->roomSwapchain, &release);
    ctx->roomRendered = 1;
    ctx->roomRenderedThisFrame = 1;
    if (ctx->ptWinRoomHasCut) {
        ctx->ptWinLastRoomRenderNs = nowNs();
        XrPosef headNow;
        if (locateHeadInLocal(ctx, &headNow)) {
            ctx->ptWinLastRoomHeadPose = headNow;
            ctx->ptWinLastRoomHeadValid = 1;
        }
    }
}

// Renders the dedicated lightweight half-res RGBA8 no-depth backdrop swapchain
// for Void, Dim, or Full-Passthrough-Edit. Re-rendered every display frame with
// the current stereo views whenever submitted (H1) so head translation never
// causes parallax drift or frustum-edge full-passthrough leaks.
static void renderPtBackdrop(XrCtx* ctx, int envKind) {
    if (!ensurePtBackdropSwapchain(ctx) || !ensurePtWinPrograms(ctx)) {
        return;
    }
    if (!locateStereoViews(ctx, ctx->localSpace, ctx->ptBackdropViews)) {
        return;
    }

    uint32_t index = 0;
    XrSwapchainImageAcquireInfo acquire = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
    if (!checkXr(xrAcquireSwapchainImage(ctx->ptBackdropSwapchain, &acquire, &index),
                 "acquire pt backdrop image")) {
        return;
    }
    XrSwapchainImageWaitInfo wait = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
    wait.timeout = XR_INFINITE_DURATION;
    xrWaitSwapchainImage(ctx->ptBackdropSwapchain, &wait);

    glBindFramebuffer(GL_FRAMEBUFFER, ctx->ptBackdropFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           ctx->ptBackdropImages[index].image, 0);
    if (!ctx->ptBackdropRendered) {
        GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            LOGE("pt backdrop framebuffer incomplete: 0x%x", status);
        }
    }
    if (ctx->srgbWriteControl) {
        glDisable(GL_FRAMEBUFFER_SRGB_EXT);
    }

    int inFullPt = (envKind == 3);
    int inDim = (envKind == 2);
    int boxCut = ptWinShowsCutout(ctx) ? 1 : 0;
    int applyCutPass = (!inFullPt && (boxCut || ptWinHeadFadeActive(ctx))) ? 1 : 0;
    int fullHeadPassthrough = applyCutPass && ctx->ptWinHeadFade >= 0.9999f;
    if (inFullPt || fullHeadPassthrough) {
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    } else if (inDim) {
        glClearColor(0.0f, 0.0f, 0.0f, (float)DIMMER_ALPHA_BYTE / 255.0f);
    } else {
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    }
    glClear(GL_COLOR_BUFFER_BIT);

    if (applyCutPass && !fullHeadPassthrough) {
        drawPtWinCutEyes(ctx, ctx->ptBackdropEyeW, ctx->ptBackdropEyeH,
                         ctx->ptBackdropViews, ROOM_FAR_MIN_M, 0, boxCut);
    }
    if (ptWinShowsOutline(ctx)) {
        drawPtWinOutlineEyes(ctx, ctx->ptBackdropEyeW, ctx->ptBackdropEyeH,
                             ctx->ptBackdropViews, ROOM_FAR_MIN_M, 0);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    XrSwapchainImageReleaseInfo release = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
    xrReleaseSwapchainImage(ctx->ptBackdropSwapchain, &release);

    ctx->ptBackdropRendered = 1;
    ctx->ptBackdropViewsValid = 1;
    ctx->ptBackdropEnvKind = envKind;
    ctx->ptBackdropGen = ctx->ptWinStateGen;
}

// Updates passthrough-window rendering for this display frame (H1, M-a, M1a/M1b):
// - 3D room: keeps the room's normal video cadence; triggers an extra room pass
//   on toggle, edit, rect/recentre change, OR when the video produced no new
//   frame (paused / low fps) and the head moved > 1 cm or rotated > 0.5 deg
//   since the last room render, capped at 30 Hz (M-a).
// - Void / Dim / Full-PT edit: re-renders the lightweight half-res no-depth
//   backdrop swapchain every display frame with the current stereo views so a
//   depthless projection layer never drifts under translation or leaks full
//   passthrough past the old frustum edge (H1).
void updatePassthroughWindowLayersIfNeeded(XrCtx* ctx) {
    if (ctx == NULL || !ctx->shouldRender) {
        return;
    }
    int inRoom = roomEffective(ctx) > 0 && !ctx->passthrough;
    if (inRoom) {
        int boxCut = ptWinShowsCutout(ctx) ? 1 : 0;
        int fadeActive = ptWinHeadFadeActive(ctx) ? 1 : 0;
        int wantRoomCut = (boxCut || fadeActive || ptWinShowsOutline(ctx)) ? 1 : 0;
        float curFade = (boxCut || fadeActive) ? ctx->ptWinHeadFade : 0.0f;
        int fadeChanged = fabsf(curFade - ctx->ptWinRoomHeadFade) > 1e-4f ? 1 : 0;
        int needsExtraRoomPass = !ctx->roomRenderedThisFrame
                && (ctx->ptWinRoomHasCut != wantRoomCut
                    || fadeChanged
                    || (wantRoomCut && (ctx->ptWinRoomGen != ctx->ptWinStateGen
                                        || !ctx->roomRendered
                                        || ptWinShowsOutline(ctx))));
        if (!needsExtraRoomPass && boxCut && !ctx->roomRenderedThisFrame
                && curFade < 0.9999f) {
            XrPosef curHead;
            int curHeadValid = locateHeadInLocal(ctx, &curHead);
            if (ptWinRoomNeedsParallaxRefresh(ctx->roomRenderedThisFrame,
                                              ctx->ptWinLastRoomHeadValid,
                                              ctx->ptWinLastRoomHeadPose,
                                              curHeadValid, curHead,
                                              ctx->ptWinLastRoomRenderNs,
                                              nowNs())) {
                needsExtraRoomPass = 1;
            }
        }
        if (needsExtraRoomPass) {
            prepareRoom(ctx);
            renderRoom(ctx);
        }
        return;
    }
    if (!ptWinUsesBackdropSwapchain(ctx)) {
        return;
    }
    int envKind = (ctx->passthrough && !ctx->passthroughDim) ? 3
            : ((ctx->passthrough && ctx->passthroughDim) ? 2 : 1);
    renderPtBackdrop(ctx, envKind);
}

// The model of a room going up that will not be put in: a newer pick, a
// refused atlas, or the session ending
static void dropComingRoomModel(XrCtx* ctx) {
    free(ctx->roomComingVerts);
    free(ctx->roomComingIndices);
    ctx->roomComingVerts = NULL;
    ctx->roomComingIndices = NULL;
    ctx->roomComingVertexCount = 0;
    ctx->roomComingIndexCount = 0;
    ctx->roomComingPartCount = 0;
    ctx->roomComingAtlasCount = 0;
    ctx->roomComingStyle = 0;
}

// Frees what a room going up held, for the context's destroy
void freeComingRoom(XrCtx* ctx) {
    dropComingRoomModel(ctx);
}

// One atlas slot, dropped. Every upload makes a fresh texture, so nothing of
// the one before, a compressed chain or its level count, can carry over onto
// the next.
static void releaseRoomTexture(XrCtx* ctx, int slot) {
    if (ctx->roomTextures[slot] != 0) {
        glDeleteTextures(1, &ctx->roomTextures[slot]);
        ctx->roomTextures[slot] = 0;
    }
    ctx->roomTextureReady[slot] = 0;
    ctx->roomTextureStyle[slot] = 0;
}

// Every atlas slot the resident room holds that the room just put in does not
// use, released right after the swap, so the room that went gives its memory
// back at once rather than at the session's end
static void releaseRoomTexturesBut(XrCtx* ctx, int style, int atlasCount) {
    for (int slot = 0; slot < ROOM_MESH_ATLASES_MAX; slot++) {
        if (slot >= atlasCount || ctx->roomTextureStyle[slot] != style) {
            releaseRoomTexture(ctx, slot);
        }
    }
}

// The baked room a picker cell names, or 0 with a line in the log for a cell
// that has no model behind it
static int bakedStyleForCell(int cell, const char* what) {
    int style = roomStyleForCell(cell);
    if (!bakedRoomStyle(style)) {
        LOGW("room %s for cell %d, which is not a baked room, ignoring it", what, cell);
        return 0;
    }
    return style;
}

// A baked room's model, and the cell whose room it is. Read off the assets in
// Java and parsed here, since the renderer has no glTF loader: the bake script
// has already flattened it to positions, normals, texture coordinates and
// colours, and cut it into the parts the draw walks. Handed over from the frame
// loop, which is the thread that builds the geometry out of it.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadRoomModel(JNIEnv* env, jobject thiz,
                                                                   jlong handle, jobject buffer,
                                                                   jint length, jint cell) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || buffer == NULL || length <= 0) {
        return;
    }
    int style = bakedStyleForCell(cell, "model");
    if (style == 0) {
        return;
    }
    const unsigned char* data = (const unsigned char*)(*env)->GetDirectBufferAddress(env, buffer);
    if (data == NULL || (*env)->GetDirectBufferCapacity(env, buffer) < (jlong)length) {
        return;
    }
    RoomMeshInfo info;
    if (!roomMeshParse(data, (size_t)length, &info)) {
        LOGW("room model for style %d is not a mesh the renderer reads (%d bytes)", style, length);
        return;
    }

    size_t vertexBytes = (size_t)info.vertexCount * ROOM_MODEL_FLOATS * sizeof(float);
    size_t indexBytes = (size_t)info.indexCount * sizeof(uint32_t);
    float* verts = malloc(vertexBytes);
    uint32_t* indices = malloc(indexBytes);
    if (verts == NULL || indices == NULL) {
        free(verts);
        free(indices);
        LOGE("room model allocation failed");
        return;
    }
    memcpy(verts, data + info.vertexOffset, vertexBytes);
    memcpy(indices, data + info.indexOffset, indexBytes);

    // Staged beside the resident model rather than over it: the room standing
    // is still drawn, and can still be rebuilt, until the finish puts this one
    // in with its atlases. Kept in the model's own space. The anchor and the
    // scale go on as the geometry is built, so the scale can move without this
    // being read again.
    dropComingRoomModel(ctx);
    ctx->roomComingVerts = verts;
    ctx->roomComingIndices = indices;
    ctx->roomComingVertexCount = (int)info.vertexCount;
    ctx->roomComingIndexCount = (int)info.indexCount;
    memcpy(ctx->roomComingParts, info.parts, (size_t)info.partCount * sizeof(RoomMeshPart));
    ctx->roomComingPartCount = (int)info.partCount;
    ctx->roomComingAtlasCount = (int)info.atlasCount;
    ctx->roomComingStyle = style;
    LOGEV("room model staged, style %d, %u vertices, %u triangles, %u parts, %d painted from "
          "vertex colours, %u atlases", style, info.vertexCount, info.indexCount / 3,
          info.partCount, roomMeshPaintedParts(&info), info.atlasCount);
}

// One room's own values for the Room tab's rows, as its preferences keep them,
// by the picker cell that shows it. Handed down for every room when the session
// starts, so the picker can move between them without asking again. Anything
// out of its lane is brought back inside it.
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeSetRoomLevels(JNIEnv* env, jobject thiz,
                                                                jlong handle, jint cell,
                                                                jint brightness, jboolean glow,
                                                                jint light, jint screen) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    int style = bakedStyleForCell(cell, "levels");
    if (style == 0) {
        return;
    }
    ctx->roomBrightness[style] = brightness < ROOM_BRIGHTNESS_MIN ? ROOM_BRIGHTNESS_MIN
            : (brightness > ROOM_BRIGHTNESS_MAX ? ROOM_BRIGHTNESS_MAX : brightness);
    ctx->roomGlow[style] = glow ? 1 : 0;
    ctx->roomLightLevel[style] = light < ROOM_LIGHT_MIN ? ROOM_LIGHT_MIN
            : (light > ROOM_LIGHT_MAX ? ROOM_LIGHT_MAX : light);
    ctx->roomScreen[style] = roomScreenClamp(screen, roomResizable(style));
    LOGEV("room %d levels: brightness %d, glow %s, light level %d, screen %d percent",
          style, ctx->roomBrightness[style], ctx->roomGlow[style] ? "on" : "off",
          ctx->roomLightLevel[style], ctx->roomScreen[style]);
}

// The GL format for a block size the atlas tool writes
static GLenum roomAtlasFormat(uint32_t block) {
    if (block == 4) {
        return GL_COMPRESSED_RGBA_ASTC_4x4_KHR;
    }
    if (block == 8) {
        return GL_COMPRESSED_RGBA_ASTC_8x8_KHR;
    }
    return GL_COMPRESSED_RGBA_ASTC_6x6_KHR;
}

// What a part of an atlas going up reports back to the frame loop. Kept in
// step with RoomUploadSteps.
#define ROOM_PART_FAILED (-1)
#define ROOM_PART_DONE 0
#define ROOM_PART_MORE 1

// The atlas being sent stops where it is, and its texture goes. Whatever has
// already finished and is waiting for the rest of its room stays.
static void dropRoomAtlasCursor(XrCtx* ctx) {
    if (!ctx->roomPendingActive) {
        return;
    }
    int slot = ctx->roomPendingSlot;
    if (ctx->roomPendingTextures[slot] != 0) {
        glDeleteTextures(1, &ctx->roomPendingTextures[slot]);
        ctx->roomPendingTextures[slot] = 0;
    }
    ctx->roomPendingStyle[slot] = 0;
    ctx->roomPendingActive = 0;
}

// Every atlas on its way up or waiting to go in, for a room that will not be
// finished: a newer pick, or a part that failed
static void dropPendingRoomAtlases(XrCtx* ctx) {
    dropRoomAtlasCursor(ctx);
    for (int slot = 0; slot < ROOM_MESH_ATLASES_MAX; slot++) {
        if (ctx->roomPendingTextures[slot] != 0) {
            glDeleteTextures(1, &ctx->roomPendingTextures[slot]);
            ctx->roomPendingTextures[slot] = 0;
        }
        ctx->roomPendingStyle[slot] = 0;
    }
}

// One of a room's atlases, a whole .atlas file from tools/atlas_astc.py, begun
// for the slot the model's parts name it by. Every mip level is already there
// as ASTC blocks, so nothing is decoded and no chain built. The primary path
// uses glTexStorage2D + 1 MiB banded glCompressedTexSubImage2D pacing (keeping
// explicit GL_PIXEL_UNPACK_BUFFER = 0 unbind). If glTexStorage2D or any band
// call returns a GL error, this atlas logs the failing band details and
// switches to a fresh whole-level glCompressedTexImage2D texture, then half-res
// (baseLevel + 1) if needed, before failing cleanly to the dim fallback.
JNIEXPORT jboolean JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeBeginRoomAtlas(JNIEnv* env, jobject thiz,
                                                                  jlong handle, jobject buffer,
                                                                  jint cell, jint slot) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || buffer == NULL) {
        return JNI_FALSE;
    }
    if (slot < 0 || slot >= ROOM_MESH_ATLASES_MAX) {
        LOGW("room atlas for cell %d is in slot %d, which there is not", cell, slot);
        return JNI_FALSE;
    }
    int style = bakedStyleForCell(cell, "atlas");
    if (style == 0) {
        return JNI_FALSE;
    }
    // Whatever was still going is an older pick's, as is anything finished
    // for this slot that has not gone in
    dropRoomAtlasCursor(ctx);
    if (ctx->roomPendingTextures[slot] != 0) {
        glDeleteTextures(1, &ctx->roomPendingTextures[slot]);
        ctx->roomPendingTextures[slot] = 0;
    }
    ctx->roomPendingStyle[slot] = 0;
    // Whatever is resident in the slot stays drawn until the finish swaps this
    // in, another room's atlas or an older copy of this one, so a refusal here
    // leaves the room standing as it was
    if (!ctx->astcSupported) {
        LOGW("room atlas for style %d is ASTC and this GPU has no "
             "GL_KHR_texture_compression_astc_ldr", style);
        return JNI_FALSE;
    }
    const unsigned char* data = (const unsigned char*)(*env)->GetDirectBufferAddress(env, buffer);
    jlong size = (*env)->GetDirectBufferCapacity(env, buffer);
    AtlasInfo info;
    if (data == NULL || size <= 0 || !atlasParse(data, (size_t)size, &info)) {
        LOGW("room atlas for style %d is not an atlas the renderer reads (%lld bytes)",
             style, (long long)size);
        return JNI_FALSE;
    }
    int baseLevel = atlasFirstFittingLevel(&info, ctx->glMaxTextureSize);
    if (baseLevel < 0) {
        LOGW("room atlas %ux%u for style %d, slot %d exceeds max texture size %d",
             info.width, info.height, style, slot, ctx->glMaxTextureSize);
        return JNI_FALSE;
    }

    int64_t started = nowNs();
    GLenum format = roomAtlasFormat(info.blockWidth);
    uint32_t topW = atlasLevelSize(info.width, baseLevel);
    uint32_t topH = atlasLevelSize(info.height, baseLevel);
    int mipCount = info.levels - baseLevel;

    glActiveTexture(GL_TEXTURE0);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; i++) {
    }

    GLuint texture = 0;
    glGenTextures(1, &texture);
    if (texture == 0) {
        LOGW("room atlas %ux%u for style %d, slot %d could not allocate a GL texture name",
             info.width, info.height, style, slot);
        return JNI_FALSE;
    }
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexStorage2D(GL_TEXTURE_2D, mipCount, format, (GLsizei)topW, (GLsizei)topH);
    GLenum storageErr = glGetError();
    glBindTexture(GL_TEXTURE_2D, 0);

    AtlasUploadMode startMode = ATLAS_UPLOAD_BANDED;
    int retries = 0;
    if (storageErr != GL_NO_ERROR) {
        LOGW("room atlas storage refused: style %d slot %d level %d size %ux%u mips %d "
             "fmt=0x%x err=0x%x",
             style, slot, baseLevel, topW, topH, mipCount, (unsigned)format, (unsigned)storageErr);
        glDeleteTextures(1, &texture);
        texture = 0;
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glGenTextures(1, &texture);
        if (texture == 0) {
            LOGW("room atlas %ux%u for style %d, slot %d could not allocate fresh GL texture",
                 info.width, info.height, style, slot);
            return JNI_FALSE;
        }
        startMode = ATLAS_UPLOAD_WHOLE_LEVEL;
        retries = 1;
    }

    ctx->roomPendingTextures[slot] = texture;
    ctx->roomPendingStyle[slot] = 0;
    ctx->roomPendingActive = 1;
    ctx->roomPendingSlot = slot;
    ctx->roomPendingCursorStyle = style;
    ctx->roomPendingInitialBaseLevel = baseLevel;
    ctx->roomPendingBaseLevel = baseLevel;
    ctx->roomPendingMode = startMode;
    ctx->roomPendingRetries = retries;
    ctx->roomPendingLevel = baseLevel;
    ctx->roomPendingRow = 0;
    ctx->roomPendingParts = 0;
    ctx->roomPendingSize = (size_t)size;
    ctx->roomPendingInfo = info;
    ctx->roomPendingStartedNs = started;
    ctx->roomPendingCallsNs = nowNs() - started;
    return JNI_TRUE;
}

// The next part of the atlas begun above. Primary path uploads 1 MiB bands via
// glCompressedTexSubImage2D (checking glGetError after every band call). On a
// GL error, logs the failing band once and switches through the bounded ladder:
//   banded -> fresh texture whole-level -> fresh texture half-res -> dim fallback.
JNIEXPORT jint JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeUploadRoomAtlasPart(JNIEnv* env, jobject thiz,
                                                                       jlong handle,
                                                                       jobject buffer,
                                                                       jint maxBytes) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || !ctx->roomPendingActive) {
        return ROOM_PART_FAILED;
    }
    int slot = ctx->roomPendingSlot;
    int style = ctx->roomPendingCursorStyle;
    const AtlasInfo* info = &ctx->roomPendingInfo;
    const unsigned char* data = buffer != NULL
            ? (const unsigned char*)(*env)->GetDirectBufferAddress(env, buffer) : NULL;
    jlong size = buffer != NULL ? (*env)->GetDirectBufferCapacity(env, buffer) : -1;
    if (data == NULL || size != (jlong)ctx->roomPendingSize) {
        LOGW("room atlas part for style %d, slot %d is not the atlas begun, dropping it",
             style, slot);
        dropRoomAtlasCursor(ctx);
        return ROOM_PART_FAILED;
    }
    size_t cap = maxBytes > 0 ? (size_t)maxBytes : 1;
    GLenum format = roomAtlasFormat(info->blockWidth);

    int64_t started = nowNs();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, ctx->roomPendingTextures[slot]);
    // Defensively unbind any pixel unpack buffer so data is always read as a
    // client pointer rather than a buffer offset.
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; i++) {
    }

    GLenum error = GL_NO_ERROR;
    int failedLevel = ctx->roomPendingLevel;
    int bandErrorLogged = 0;
    if (ctx->roomPendingMode == ATLAS_UPLOAD_BANDED) {
        size_t sent = 0;
        while (sent < cap && ctx->roomPendingLevel < info->levels) {
            AtlasBand band;
            if (!atlasBand(info, ctx->roomPendingLevel, ctx->roomPendingRow, cap - sent, &band)) {
                ctx->roomPendingLevel++;
                ctx->roomPendingRow = 0;
                continue;
            }
            int dstLevel = ctx->roomPendingLevel - ctx->roomPendingBaseLevel;
            // Rows run from the top of the picture, the way the model's texture
            // coordinates do, so nothing is flipped on the way in.
            glCompressedTexSubImage2D(GL_TEXTURE_2D, dstLevel, 0, (GLint)band.y,
                                      (GLsizei)band.width, (GLsizei)band.height, format,
                                      (GLsizei)band.length, data + band.offset);
            error = glGetError();
            if (error != GL_NO_ERROR) {
                failedLevel = ctx->roomPendingLevel;
                LOGW("room atlas band refused: style %d slot %d level %d band y=%u h=%u w=%u "
                     "fmt=0x%x err=0x%x",
                     style, slot, failedLevel, band.y, band.height, band.width,
                     (unsigned)format, (unsigned)error);
                bandErrorLogged = 1;
                break;
            }
            sent += band.length;
            ctx->roomPendingRow = band.nextRow;
        }
    }
    else {
        int endLevel = ctx->roomPendingLevel;
        atlasNextLevelBatch(info, ctx->roomPendingLevel, cap, &endLevel);
        for (int level = ctx->roomPendingLevel; level < endLevel; level++) {
            int dstLevel = level - ctx->roomPendingBaseLevel;
            uint32_t w = atlasLevelSize(info->width, level);
            uint32_t h = atlasLevelSize(info->height, level);
            glCompressedTexImage2D(GL_TEXTURE_2D, dstLevel, format,
                                   (GLsizei)w, (GLsizei)h, 0,
                                   (GLsizei)info->lengths[level], data + info->offsets[level]);
            error = glGetError();
            if (error != GL_NO_ERROR) {
                failedLevel = level;
                break;
            }
        }
        if (error == GL_NO_ERROR) {
            ctx->roomPendingLevel = endLevel;
        }
    }

    int complete = (error == GL_NO_ERROR) && (ctx->roomPendingLevel >= info->levels);
    if (complete) {
        int maxLevel = (info->levels - 1) - ctx->roomPendingBaseLevel;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, maxLevel);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (ctx->roomAnisotropy > 1.0f) {
            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, ctx->roomAnisotropy);
        }
        error = glGetError();
        if (error != GL_NO_ERROR) {
            failedLevel = info->levels - 1;
            complete = 0;
        }
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    ctx->roomPendingParts++;
    ctx->roomPendingCallsNs += nowNs() - started;

    if (error != GL_NO_ERROR) {
        AtlasUploadMode nextMode = ctx->roomPendingMode;
        int nextBase = ctx->roomPendingBaseLevel;
        AtlasRetryAction retry = atlasPlanRetry(info, ctx->roomPendingInitialBaseLevel,
                                                ctx->roomPendingMode, &nextMode, &nextBase);
        if (retry != ATLAS_RETRY_NONE) {
            GLuint fresh = 0;
            if (ctx->roomPendingTextures[slot] != 0) {
                glDeleteTextures(1, &ctx->roomPendingTextures[slot]);
                ctx->roomPendingTextures[slot] = 0;
            }
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            glGenTextures(1, &fresh);
            if (fresh != 0) {
                const char* prevModeName = atlasUploadModeName(ctx->roomPendingMode);
                ctx->roomPendingTextures[slot] = fresh;
                ctx->roomPendingMode = nextMode;
                ctx->roomPendingBaseLevel = nextBase;
                ctx->roomPendingLevel = nextBase;
                ctx->roomPendingRow = 0;
                ctx->roomPendingRetries++;
                if (!bandErrorLogged) {
                    LOGW("room atlas %ux%u (%s) for style %d, slot %d failed at level %d "
                         "(GL error 0x%x); switching to %s at %ux%u",
                         info->width, info->height, prevModeName, style, slot, failedLevel,
                         (unsigned)error, atlasUploadModeName(nextMode),
                         atlasLevelSize(info->width, nextBase),
                         atlasLevelSize(info->height, nextBase));
                }
                else {
                    LOGW("room atlas %ux%u for style %d, slot %d switching to %s at %ux%u",
                         info->width, info->height, style, slot, atlasUploadModeName(nextMode),
                         atlasLevelSize(info->width, nextBase),
                         atlasLevelSize(info->height, nextBase));
                }
                return ROOM_PART_MORE;
            }
        }
        LOGW("room atlas %ux%u (%s) for style %d, slot %d refused at level %d after %d retries, "
             "GL error 0x%x",
             info->width, info->height, atlasUploadModeName(ctx->roomPendingMode),
             style, slot, failedLevel, ctx->roomPendingRetries, (unsigned)error);
        dropRoomAtlasCursor(ctx);
        return ROOM_PART_FAILED;
    }
    if (!complete) {
        return ROOM_PART_MORE;
    }
    ctx->roomPendingStyle[slot] = style;
    ctx->roomPendingActive = 0;
    LOGEV("room atlas uploaded via %s (%ux%u ASTC %ux%u, style %d, slot %d, %d levels, "
          "base %d, retries %d, %.1f MB in %d parts over %.0f ms, upload calls %.1f ms, "
          "anisotropy %.0f)",
          atlasUploadModeName(ctx->roomPendingMode),
          atlasLevelSize(info->width, ctx->roomPendingBaseLevel),
          atlasLevelSize(info->height, ctx->roomPendingBaseLevel),
          info->blockWidth, info->blockHeight, style, slot,
          info->levels - ctx->roomPendingBaseLevel, ctx->roomPendingBaseLevel,
          ctx->roomPendingRetries, (double)ctx->roomPendingSize / (1024.0 * 1024.0),
          ctx->roomPendingParts, (nowNs() - ctx->roomPendingStartedNs) / 1e6,
          ctx->roomPendingCallsNs / 1e6, ctx->roomAnisotropy);
    return ROOM_PART_DONE;
}

// Every atlas a room asked for is up: they go into their slots together, and
// the room's geometry is built here, after the frame, rather than inside the
// next one, which is where it would otherwise be built the moment the room's
// assets read as ready. Only once the room's own swapchain and program exist:
// before the first frame that draws a room, the frame builds them and the
// geometry with them, as it always has. Returns JNI_TRUE when the room
// actually committed, JNI_FALSE if its model or any atlas was missing.
JNIEXPORT jboolean JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeFinishRoomAtlases(JNIEnv* env, jobject thiz,
                                                                     jlong handle, jint cell) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return JNI_FALSE;
    }
    int style = bakedStyleForCell(cell, "atlases");
    int64_t started = nowNs();
    if (style == 0 || ctx->roomComingStyle != style) {
        // Its model never staged (it did not parse, or it was dropped), so
        // there is no whole room to put in: the one standing stays as it is,
        // and the hold on it runs out at its grace
        LOGW("room style %d finished with no model staged for it, keeping the room standing",
             style);
        dropPendingRoomAtlases(ctx);
        dropComingRoomModel(ctx);
        return JNI_FALSE;
    }
    int atlasCount = ctx->roomComingAtlasCount;
    int pending = 0;
    for (int slot = 0; slot < atlasCount; slot++) {
        if (ctx->roomPendingTextures[slot] != 0 && ctx->roomPendingStyle[slot] == style) {
            pending++;
        }
    }
    if (pending < atlasCount) {
        LOGW("room style %d finished with %d of its %d atlases up, keeping the room standing",
             style, pending, atlasCount);
        dropPendingRoomAtlases(ctx);
        dropComingRoomModel(ctx);
        return JNI_FALSE;
    }
    // Both rooms are in GL memory together from the first atlas begun to here,
    // which is the peak a switch costs; counted for the log
    int residentBefore = 0;
    for (int slot = 0; slot < ROOM_MESH_ATLASES_MAX; slot++) {
        if (ctx->roomTextures[slot] != 0) {
            residentBefore++;
        }
    }
    // The model and every atlas go in together, so no frame sees one room's
    // model on another's atlases
    free(ctx->roomModelVerts);
    free(ctx->roomModelIndices);
    ctx->roomModelVerts = ctx->roomComingVerts;
    ctx->roomModelIndices = ctx->roomComingIndices;
    ctx->roomModelVertexCount = ctx->roomComingVertexCount;
    ctx->roomModelIndexCount = ctx->roomComingIndexCount;
    memcpy(ctx->roomModelParts, ctx->roomComingParts,
           (size_t)ctx->roomComingPartCount * sizeof(RoomMeshPart));
    ctx->roomModelPartCount = ctx->roomComingPartCount;
    ctx->roomAtlasCount = atlasCount;
    ctx->roomModelStyle = style;
    ctx->roomModelReady = 1;
    ctx->roomComingVerts = NULL;
    ctx->roomComingIndices = NULL;
    dropComingRoomModel(ctx);
    int swapped = 0;
    for (int slot = 0; slot < atlasCount; slot++) {
        releaseRoomTexture(ctx, slot);
        ctx->roomTextures[slot] = ctx->roomPendingTextures[slot];
        ctx->roomTextureStyle[slot] = style;
        ctx->roomTextureReady[slot] = 1;
        ctx->roomPendingTextures[slot] = 0;
        ctx->roomPendingStyle[slot] = 0;
        swapped++;
    }
    // The room that went gives back whatever slots this one does not use
    releaseRoomTexturesBut(ctx, style, atlasCount);
    // Anything left over is not this room's
    dropPendingRoomAtlases(ctx);
    if (ctx->roomReady && roomEffective(ctx) > 0) {
        prepareRoom(ctx);
    }
    LOGEV("room style %d: model and %d atlases in, the %d before released, %s, "
          "%.1f ms after the frame", style, swapped, residentBefore,
          ctx->roomBuiltStyle == style ? "geometry built" : "geometry left to the frame",
          (nowNs() - started) / 1e6);
    return JNI_TRUE;
}

// A room still going up when a newer one was picked: everything of it that has
// not gone into a slot goes
JNIEXPORT void JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeAbandonRoomAtlases(JNIEnv* env, jobject thiz,
                                                                      jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL) {
        return;
    }
    dropPendingRoomAtlases(ctx);
    dropComingRoomModel(ctx);
}

// The ENV_CELL_* of the baked room currently built and drawable, or -1 if none.
JNIEXPORT jint JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeGetResidentRoomCell(JNIEnv* env, jobject thiz,
                                                                       jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    if (ctx == NULL || ctx->roomFailed || ctx->roomBuiltStyle <= 0
            || !roomAssetsReady(ctx, ctx->roomBuiltStyle)) {
        return -1;
    }
    return roomCellForStyle(ctx->roomBuiltStyle);
}

// Whether initRoom permanently failed (e.g. room swapchain or shader failure).
JNIEXPORT jboolean JNICALL
Java_com_limelight_binding_video_XrRenderer_nativeHasRoomFailed(JNIEnv* env, jobject thiz,
                                                                 jlong handle) {
    XrCtx* ctx = (XrCtx*)(intptr_t)handle;
    return (ctx != NULL && ctx->roomFailed) ? JNI_TRUE : JNI_FALSE;
}
