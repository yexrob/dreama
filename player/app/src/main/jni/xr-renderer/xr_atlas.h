// The .atlas file a baked room's texture ships in: ASTC blocks for every mip
// level, written by tools/atlas_astc.py so the headset neither decodes an
// image nor builds a mip chain. Only the parsing lives here, with no GL in it,
// so it builds and is tested anywhere.
//
// Layout, little endian:
//   char[4]  magic 'MXA1'
//   uint32   width of level 0
//   uint32   height of level 0
//   uint32   block width
//   uint32   block height
//   uint32   level count
//   per level, largest first: uint32 byte length, then that many bytes of
//            ASTC blocks, 16 bytes a block, rows from the top of the picture
//
// Level i is max(1, width >> i) by max(1, height >> i), the size GL expects of
// a mip level, and its length is ceil(w / block width) * ceil(h / block
// height) * 16.

#ifndef XR_ATLAS_H
#define XR_ATLAS_H

#include <stddef.h>
#include <stdint.h>

#define ATLAS_HEADER_BYTES 24
#define ATLAS_BLOCK_BYTES 16
// Past any texture a headset takes, and far enough under what a 32 bit length
// can say that none of the arithmetic below can wrap
#define ATLAS_SIZE_MAX 16384
// A full chain for ATLAS_SIZE_MAX, 16384 down to 1
#define ATLAS_LEVELS_MAX 15

typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t blockWidth;
    uint32_t blockHeight;
    int levels;
    // Where each level's blocks start in the file, and how many bytes they are
    size_t offsets[ATLAS_LEVELS_MAX];
    uint32_t lengths[ATLAS_LEVELS_MAX];
} AtlasInfo;

// Reads the header and walks every level against the file's size. The number
// of levels on success, 0 for anything that is not a whole atlas: a bad magic,
// a block size the tool does not write (4x4, 6x6 and 8x8), a size out of
// range, more levels than reach 1x1, or a level whose length is not what its
// size asks for or runs past the end. Bytes past the last level are refused
// too, since they mean the header and the file disagree.
int atlasParse(const unsigned char* data, size_t size, AtlasInfo* out);

// The width and height GL expects of a level
uint32_t atlasLevelSize(uint32_t size, int level);

// What a level of w by h comes to in blocks of bw by bh
uint32_t atlasLevelBytes(uint32_t w, uint32_t h, uint32_t bw, uint32_t bh);

// A run of whole block rows out of one level, which is what a part of an
// atlas going up over several frames sends in one call. Whole rows of blocks
// keep the sub image on block boundaries, the one shape a compressed upload
// takes, and the last band runs to the level's own bottom edge rather than a
// whole block past it.
typedef struct {
    // The first pixel row, a multiple of the block height, and the band's size
    // in pixels. The width is always the level's.
    uint32_t y;
    uint32_t width;
    uint32_t height;
    // Where its blocks sit in the file, and how many bytes they are
    size_t offset;
    uint32_t length;
    // The block row the next band of the level starts at, which is the
    // level's row count once this is its last
    uint32_t nextRow;
} AtlasBand;

// The band of a level that starts at block row firstRow and holds as many
// whole block rows as fit in maxBytes, never fewer than one. 1 with the band
// in *out, 0 when firstRow is already past the level's last row or the level
// is not one the atlas has.
int atlasBand(const AtlasInfo* info, int level, uint32_t firstRow, size_t maxBytes,
              AtlasBand* out);

// The highest-resolution mip level (0 .. info->levels - 1) whose width and
// height both fit within maxTexSize, or -1 if none fit or inputs are invalid.
int atlasFirstFittingLevel(const AtlasInfo* info, int maxTexSize);

// Packs complete mip levels starting at startLevel into one upload step of at
// most maxBytes, always advancing by at least one complete level so every call
// makes progress when using the whole-level fallback path. Writes the exclusive
// end level to *outEndLevel and returns the number of levels in the batch (0
// when startLevel is past info->levels).
int atlasNextLevelBatch(const AtlasInfo* info, int startLevel, size_t maxBytes,
                        int* outEndLevel);

// Upload path currently active for an atlas:
//   ATLAS_UPLOAD_BANDED      - primary path: glTexStorage2D + 1 MiB glCompressedTexSubImage2D bands
//   ATLAS_UPLOAD_WHOLE_LEVEL - first fallback: fresh texture + whole-mip glCompressedTexImage2D
//   ATLAS_UPLOAD_HALF_RES    - second fallback: fresh texture + whole-mip starting at baseLevel + 1
typedef enum {
    ATLAS_UPLOAD_BANDED = 0,
    ATLAS_UPLOAD_WHOLE_LEVEL = 1,
    ATLAS_UPLOAD_HALF_RES = 2
} AtlasUploadMode;

// Human-readable name for logs ("banded", "whole-level", or "half-res").
const char* atlasUploadModeName(AtlasUploadMode mode);

// Bounded retry policy when a compressed atlas upload fails on the GPU:
//   ATLAS_RETRY_WHOLE_LEVEL - switch from banded to a fresh whole-level texture at initialBaseLevel
//   ATLAS_RETRY_HALF_RES    - drop one top mip level (e.g. 2048->1024) on a fresh whole-level texture
//   ATLAS_RETRY_NONE        - retries exhausted; caller should abandon & fall back to dim
typedef enum {
    ATLAS_RETRY_NONE = 0,
    ATLAS_RETRY_WHOLE_LEVEL = 1,
    ATLAS_RETRY_HALF_RES = 2
} AtlasRetryAction;

// Decides the next upload mode and base level after a GL error during upload:
//   BANDED      -> WHOLE_LEVEL at initialBaseLevel
//   WHOLE_LEVEL -> HALF_RES at initialBaseLevel + 1 (when a smaller mip exists)
//   HALF_RES    -> NONE
AtlasRetryAction atlasPlanRetry(const AtlasInfo* info, int initialBaseLevel,
                                AtlasUploadMode curMode,
                                AtlasUploadMode* outNextMode,
                                int* outNextBaseLevel);

#endif
