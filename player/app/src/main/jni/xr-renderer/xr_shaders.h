
// The GLSL the renderer compiles at startup. Kept as C strings so they ship
// inside the library and need no asset loading.

#ifndef XR_SHADERS_H
#define XR_SHADERS_H

// The picture grade, the same sums as pictureGradeApply in xr_grade.c, shared
// by the warp and the frame colour sample so the glow and the room's light
// follow the graded picture. u_grade is the offset, the contrast gain, the
// exponent (one over the gamma) and the saturation. Each shader only calls it
// behind u_gradeOn, a branch on a uniform, so a picture left as streamed
// costs nothing. The video's conversion to RGB can land a little under black
// or over white, which the screen shows as black or white, so that is what
// gets graded: lifted, it would come up darker than black does.
#define GRADE_GLSL \
    "uniform float u_gradeOn;\n" \
    "uniform vec4 u_grade;\n" \
    "vec3 grade(vec3 c) {\n" \
    "    c = clamp(c, 0.0, 1.0);\n" \
    "    c = clamp((c - 0.5) * u_grade.y + 0.5 + u_grade.x, 0.0, 1.0);\n" \
    "    c = pow(c, vec3(u_grade.z));\n" \
    "    float l = dot(c, vec3(0.2126, 0.7152, 0.0722));\n" \
    "    return clamp(mix(vec3(l), c, u_grade.w), 0.0, 1.0);\n" \
    "}\n"

extern const char* const VERTEX_SRC;
extern const char* const FRAGMENT_SRC;
extern const char* const UPSAMPLE_FRAGMENT_SRC;
extern const char* const OFFSET_FRAGMENT_SRC;
extern const char* const DOWNSCALE_FRAGMENT_SRC;
extern const char* const COPY_OES_FRAGMENT_SRC;
extern const char* const DEPTH_BLEND_FRAGMENT_SRC;
extern const char* const DEPTH_EMA_NORM_FRAGMENT_SRC;
extern const char* const DEPTH_BLUR_FRAGMENT_SRC;
extern const char* const DEPTH_REMAP_ONLY_FRAGMENT_SRC;
extern const char* const DEPTH_REMAP_PACK_FRAGMENT_SRC;
extern const char* const AMBI_FRAGMENT_SRC;
extern const char* const GLOW_EDGE_FRAGMENT_SRC;
extern const char* const GLOW_FRAGMENT_SRC;
extern const char* const ROOM_VERTEX_SRC;
extern const char* const ROOM_FRAGMENT_SRC;
extern const char* const MODEL_VERTEX_SRC;
extern const char* const MODEL_FRAGMENT_SRC;
extern const char* const HAND_VERTEX_SRC;
extern const char* const HAND_FRAGMENT_SRC;
extern const char* const POINTER_VERTEX_SRC;
extern const char* const POINTER_FRAGMENT_SRC;
extern const char* const DANMAKU_VERTEX_SRC;
extern const char* const DANMAKU_FRAGMENT_SRC;
extern const char* const DANMAKU_BG_VERTEX_SRC;
extern const char* const DANMAKU_BG_FRAGMENT_SRC;
extern const char* const DANMAKU_SHADOW_VERTEX_SRC;
extern const char* const DANMAKU_SHADOW_FRAGMENT_SRC;
extern const char* const DANMAKU_SURROUND_FALLBACK_VERTEX_SRC;
extern const char* const DANMAKU_SURROUND_FALLBACK_FRAGMENT_SRC;
extern const char* const PT_WINDOW_VERTEX_SRC;
extern const char* const PT_WINDOW_BOX_VERTEX_SRC;
extern const char* const PT_WINDOW_CUT_FRAGMENT_SRC;
extern const char* const PT_WINDOW_OUTLINE_FRAGMENT_SRC;
extern const char* const PT_WINDOW_EDGE_VERTEX_SRC;
extern const char* const PT_WINDOW_EDGE_FRAGMENT_SRC;

#endif
