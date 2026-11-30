// The .atlas parser. See xr_atlas.h for the layout.
#include <string.h>

#include "xr_atlas.h"

static uint32_t readU32(const unsigned char* p) {
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static int blockSupported(uint32_t bw, uint32_t bh) {
    return bw == bh && (bw == 4 || bw == 6 || bw == 8);
}

uint32_t atlasLevelSize(uint32_t size, int level) {
    uint32_t s = size >> level;
    return s > 0 ? s : 1;
}

uint32_t atlasLevelBytes(uint32_t w, uint32_t h, uint32_t bw, uint32_t bh) {
    return ((w + bw - 1) / bw) * ((h + bh - 1) / bh) * ATLAS_BLOCK_BYTES;
}

int atlasParse(const unsigned char* data, size_t size, AtlasInfo* out) {
    memset(out, 0, sizeof(*out));
    if (data == NULL || size < ATLAS_HEADER_BYTES || memcmp(data, "MXA1", 4) != 0) {
        return 0;
    }
    uint32_t width = readU32(data + 4);
    uint32_t height = readU32(data + 8);
    uint32_t bw = readU32(data + 12);
    uint32_t bh = readU32(data + 16);
    uint32_t count = readU32(data + 20);
    if (!blockSupported(bw, bh) || width == 0 || height == 0
            || width > ATLAS_SIZE_MAX || height > ATLAS_SIZE_MAX
            || count == 0 || count > ATLAS_LEVELS_MAX) {
        return 0;
    }
    // No more levels than it takes the longer side to reach 1
    uint32_t longer = width > height ? width : height;
    uint32_t chain = 1;
    while ((longer >> chain) > 0) {
        chain++;
    }
    if (count > chain) {
        return 0;
    }

    size_t at = ATLAS_HEADER_BYTES;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t expect = atlasLevelBytes(atlasLevelSize(width, (int)i),
                                          atlasLevelSize(height, (int)i), bw, bh);
        if (size - at < 4) {
            return 0;
        }
        uint32_t length = readU32(data + at);
        at += 4;
        if (length != expect || size - at < length) {
            return 0;
        }
        out->offsets[i] = at;
        out->lengths[i] = length;
        at += length;
    }
    if (at != size) {
        return 0;
    }

    out->width = width;
    out->height = height;
    out->blockWidth = bw;
    out->blockHeight = bh;
    out->levels = (int)count;
    return out->levels;
}

int atlasBand(const AtlasInfo* info, int level, uint32_t firstRow, size_t maxBytes,
              AtlasBand* out) {
    if (info == NULL || out == NULL || level < 0 || level >= info->levels
            || info->blockWidth == 0 || info->blockHeight == 0) {
        return 0;
    }
    uint32_t w = atlasLevelSize(info->width, level);
    uint32_t h = atlasLevelSize(info->height, level);
    uint32_t cols = (w + info->blockWidth - 1) / info->blockWidth;
    uint32_t rows = (h + info->blockHeight - 1) / info->blockHeight;
    if (firstRow >= rows) {
        return 0;
    }
    size_t rowBytes = (size_t)cols * ATLAS_BLOCK_BYTES;
    size_t fit = maxBytes / rowBytes;
    uint32_t take = fit < 1 ? 1 : (fit > rows - firstRow ? rows - firstRow : (uint32_t)fit);
    uint32_t y = firstRow * info->blockHeight;
    uint32_t end = (firstRow + take) * info->blockHeight;
    out->y = y;
    out->width = w;
    out->height = (end < h ? end : h) - y;
    out->offset = info->offsets[level] + (size_t)firstRow * rowBytes;
    out->length = (uint32_t)((size_t)take * rowBytes);
    out->nextRow = firstRow + take;
    return 1;
}

int atlasFirstFittingLevel(const AtlasInfo* info, int maxTexSize) {
    if (info == NULL || info->levels <= 0 || maxTexSize <= 0) {
        return -1;
    }
    for (int level = 0; level < info->levels; level++) {
        uint32_t w = atlasLevelSize(info->width, level);
        uint32_t h = atlasLevelSize(info->height, level);
        if (w <= (uint32_t)maxTexSize && h <= (uint32_t)maxTexSize) {
            return level;
        }
    }
    return -1;
}

int atlasNextLevelBatch(const AtlasInfo* info, int startLevel, size_t maxBytes,
                        int* outEndLevel) {
    if (outEndLevel != NULL) {
        *outEndLevel = startLevel;
    }
    if (info == NULL || startLevel < 0 || startLevel >= info->levels) {
        return 0;
    }
    int end = startLevel;
    size_t sent = 0;
    while (end < info->levels) {
        size_t len = info->lengths[end];
        if (end > startLevel && sent + len > maxBytes) {
            break;
        }
        sent += len;
        end++;
        if (sent >= maxBytes) {
            break;
        }
    }
    if (outEndLevel != NULL) {
        *outEndLevel = end;
    }
    return end - startLevel;
}

const char* atlasUploadModeName(AtlasUploadMode mode) {
    switch (mode) {
        case ATLAS_UPLOAD_BANDED: return "banded";
        case ATLAS_UPLOAD_WHOLE_LEVEL: return "whole-level";
        case ATLAS_UPLOAD_HALF_RES: return "half-res";
    }
    return "unknown";
}

AtlasRetryAction atlasPlanRetry(const AtlasInfo* info, int initialBaseLevel,
                                AtlasUploadMode curMode,
                                AtlasUploadMode* outNextMode,
                                int* outNextBaseLevel) {
    if (outNextMode != NULL) {
        *outNextMode = curMode;
    }
    if (outNextBaseLevel != NULL) {
        *outNextBaseLevel = initialBaseLevel;
    }
    if (info == NULL || info->levels <= 0
            || initialBaseLevel < 0 || initialBaseLevel >= info->levels) {
        return ATLAS_RETRY_NONE;
    }
    if (curMode == ATLAS_UPLOAD_BANDED) {
        if (outNextMode != NULL) {
            *outNextMode = ATLAS_UPLOAD_WHOLE_LEVEL;
        }
        if (outNextBaseLevel != NULL) {
            *outNextBaseLevel = initialBaseLevel;
        }
        return ATLAS_RETRY_WHOLE_LEVEL;
    }
    if (curMode == ATLAS_UPLOAD_WHOLE_LEVEL && initialBaseLevel + 1 < info->levels) {
        if (outNextMode != NULL) {
            *outNextMode = ATLAS_UPLOAD_HALF_RES;
        }
        if (outNextBaseLevel != NULL) {
            *outNextBaseLevel = initialBaseLevel + 1;
        }
        return ATLAS_RETRY_HALF_RES;
    }
    return ATLAS_RETRY_NONE;
}
