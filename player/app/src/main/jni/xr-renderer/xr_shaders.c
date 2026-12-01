#include "xr_shaders.h"

const char* const VERTEX_SRC =
    "#version 300 es\n"
    "in vec4 a_position;\n"
    "in vec4 a_texcoord;\n"
    "out vec2 v_plain;\n"
    "void main() {\n"
    "    gl_Position = a_position;\n"
    "    v_plain = a_texcoord.xy;\n"
    "}\n";

// GRADE_GLSL, the picture grade, is in xr_shaders.h for the passes elsewhere
// that sample the frame too

// Gather warp. Each output pixel samples the color frame shifted by a
// disparity derived from the depth map. u_disparity is signed per eye and
// zero in mono, which makes this exactly the old passthrough. The transform
// matrix is applied after the shift since the shift is defined in frame
// space, not in the video driver's transformed space.
const char* const FRAGMENT_SRC =
    "#version 300 es\n"
    "#extension GL_OES_EGL_image_external_essl3 : require\n"
    "precision highp float;\n"
    "in vec2 v_plain;\n"
    "uniform samplerExternalOES u_texture;\n"
    "uniform sampler2D u_depth;\n"
    "uniform sampler2D u_offsets;\n"
    "uniform mat4 u_texmatrix;\n"
    "uniform float u_disparity;\n"
    "uniform float u_showDepth;\n"
    "uniform float u_barTest;\n"
    "uniform vec3 u_tint;\n"
    "uniform float u_occlusion;\n"
    "uniform float u_eyeIndex;\n"
    "uniform float u_convergence;\n"
    "uniform float u_dispTexels;\n"
    "uniform float u_lowResWidth;\n"
    "uniform float u_frameWidth;\n"
    // How far inside the frame the shifted sample is held, in frame uv. Half a
    // texel as shipped; -1 is a whole frame outside, which no shift reaches.
    "uniform float u_srcInset;\n"
    // Width of the band at the left and right edges over which the shift
    // falls to nothing, in frame uv. 0 is no band.
    "uniform float u_edgeFade;\n"
    "uniform float u_depthCubic;\n"
    "uniform float u_warpCubic;\n"
    "uniform float u_sourceFormat;\n"
    // Active picture rectangle (x0, y0, w, h) in plain quad UV space, and
    // whether u_depth is the raw cropped model map (1) or the full-frame
    // upsampled texture (0). Pixels outside u_crop stay at zero disparity.
    "uniform vec4 u_crop;\n"
    "uniform float u_depthCropped;\n"
    GRADE_GLSL
    "out vec4 fragColor;\n"
    // The depth here is a quarter of the frame wide, so a texel of it spans
    // four pixels, and a bilinear read joins texels with straight segments.
    // Across a depth step the shift then changes inside a single texel, and a
    // straight silhouette comes out as a staircase with four pixel treads. A
    // cubic B spline is smooth across texel boundaries. It is done as four
    // bilinear fetches placed between texel pairs, the way the glow does it,
    // so it costs three more than the plain read.
    //
    // Every read of the depth in a pixel is on that pixel's row, so the
    // vertical half of the spline is worked out once in main, into depthRow:
    // the two fetch rows in uv and the share of the first.
    "vec2 depthSize;\n"
    "float depthTexelX;\n"
    "vec3 depthRow;\n"
    "vec2 actUvMin;\n"
    "vec2 actUvMax;\n"
    // The spline along one axis at t texels in: where its two fetches go, in
    // texels, and how much of the first to take. The glow's four weights,
    // multiplied through by six and folded, which is the same numbers for
    // about half the arithmetic.
    "vec3 splineAxis(float t) {\n"
    "    float base = floor(t);\n"
    "    float f = t - base;\n"
    "    float f2 = f * f;\n"
    "    float g0 = 5.0 + f * (-3.0 + f * (-3.0 + 2.0 * f));\n"
    "    float w1 = 4.0 + f2 * (-6.0 + 3.0 * f);\n"
    "    return vec3(base - 0.5 + w1 / g0, base + 1.5 + f2 * f / (6.0 - g0), g0 / 6.0);\n"
    "}\n"
    "vec2 depthUvFor(float x) {\n"
    "    if (u_depthCropped > 0.5) {\n"
    "        return clamp((vec2(x, v_plain.y) - u_crop.xy) / u_crop.zw, vec2(0.0), vec2(1.0));\n"
    "    }\n"
    "    return clamp(vec2(x, v_plain.y), actUvMin, actUvMax);\n"
    "}\n"
    "float depthAtCubic(float x) {\n"
    "    vec2 hx;\n"
    "    vec3 sx;\n"
    "    if (u_depthCropped > 0.5) {\n"
    "        float ux = clamp((x - u_crop.x) / u_crop.z, 0.0, 1.0);\n"
    "        sx = splineAxis(ux * depthSize.x - 0.5);\n"
    "        hx = sx.xy * depthTexelX;\n"
    "    }\n"
    "    else {\n"
    "        sx = splineAxis(x * depthSize.x - 0.5);\n"
    "        hx = clamp(sx.xy * depthTexelX, vec2(actUvMin.x), vec2(actUvMax.x));\n"
    "    }\n"
    "    float a00 = texture(u_depth, vec2(hx.x, depthRow.x)).a;\n"
    "    float a10 = texture(u_depth, vec2(hx.y, depthRow.x)).a;\n"
    "    float a01 = texture(u_depth, vec2(hx.x, depthRow.y)).a;\n"
    "    float a11 = texture(u_depth, vec2(hx.y, depthRow.y)).a;\n"
    "    return mix(mix(a11, a01, sx.z), mix(a10, a00, sx.z), depthRow.z);\n"
    "}\n"
    "float depthAt(float x) {\n"
    "    if (u_depthCubic < 0.5) {\n"
    "        return texture(u_depth, depthUvFor(x)).a;\n"
    "    }\n"
    "    return depthAtCubic(x);\n"
    "}\n"
    // Horizontal 4-tap Catmull-Rom read along the warped scanline with per-channel
    // anti-ringing clamp to the two nearest texels [min(c1, c2), max(c1, c2)].
    // At integer shifts f == 0, w = (0, 1, 0, 0) so the texel is reproduced exactly.
    // All four tap X coordinates are clamped to [cLo, cHi] so bars are never read.
    "vec4 sampleWarpColor(vec2 uv, float cLo, float cHi) {\n"
    "    if (u_warpCubic < 0.5) {\n"
    "        return texture(u_texture, (u_texmatrix * vec4(uv, 0.0, 1.0)).xy);\n"
    "    }\n"
    "    float fw = max(u_frameWidth, 1.0);\n"
    "    float invFw = 1.0 / fw;\n"
    "    float fx = uv.x * fw - 0.5;\n"
    "    float i0 = floor(fx);\n"
    "    float f = fx - i0;\n"
    "    float f2 = f * f;\n"
    "    float f3 = f2 * f;\n"
    "    float w0 = 0.5 * (-f + 2.0 * f2 - f3);\n"
    "    float w1 = 0.5 * (2.0 - 5.0 * f2 + 3.0 * f3);\n"
    "    float w2 = 0.5 * (f + 4.0 * f2 - 3.0 * f3);\n"
    "    float w3 = 0.5 * (-f2 + f3);\n"
    "    float x0 = clamp((i0 - 1.0 + 0.5) * invFw, cLo, cHi);\n"
    "    float x1 = clamp((i0 + 0.5) * invFw, cLo, cHi);\n"
    "    float x2 = clamp((i0 + 1.0 + 0.5) * invFw, cLo, cHi);\n"
    "    float x3 = clamp((i0 + 2.0 + 0.5) * invFw, cLo, cHi);\n"
    "    vec3 c0 = texture(u_texture, (u_texmatrix * vec4(x0, uv.y, 0.0, 1.0)).xy).rgb;\n"
    "    vec3 c1 = texture(u_texture, (u_texmatrix * vec4(x1, uv.y, 0.0, 1.0)).xy).rgb;\n"
    "    vec3 c2 = texture(u_texture, (u_texmatrix * vec4(x2, uv.y, 0.0, 1.0)).xy).rgb;\n"
    "    vec3 c3 = texture(u_texture, (u_texmatrix * vec4(x3, uv.y, 0.0, 1.0)).xy).rgb;\n"
    "    vec3 res = w0 * c0 + w1 * c1 + w2 * c2 + w3 * c3;\n"
    "    res = clamp(res, min(c1, c2), max(c1, c2));\n"
    "    return vec4(res, 1.0);\n"
    "}\n"
    "void main() {\n"
    "    vec2 cMin = u_crop.xy;\n"
    "    vec2 cMax = u_crop.xy + u_crop.zw;\n"
    "    bool inBar = v_plain.x < cMin.x || v_plain.x > cMax.x\n"
    "              || v_plain.y < cMin.y || v_plain.y > cMax.y;\n"
    "    depthSize = vec2(textureSize(u_depth, 0));\n"
    "    depthTexelX = 1.0 / depthSize.x;\n"
    "    vec2 actMinIdx = clamp(ceil(cMin * depthSize - 0.5), vec2(0.0), depthSize - 1.0);\n"
    "    vec2 actMaxIdx = clamp(floor(cMax * depthSize - 0.5), actMinIdx, depthSize - 1.0);\n"
    "    actUvMin = (actMinIdx + 0.5) / depthSize;\n"
    "    actUvMax = (actMaxIdx + 0.5) / depthSize;\n"
    "    if (u_depthCubic > 0.5) {\n"
    "        float uy = u_depthCropped > 0.5\n"
    "                 ? clamp((v_plain.y - cMin.y) / u_crop.w, 0.0, 1.0)\n"
    "                 : v_plain.y;\n"
    "        vec3 sy = splineAxis(uy * depthSize.y - 0.5);\n"
    "        vec2 hy = sy.xy / depthSize.y;\n"
    "        if (u_depthCropped < 0.5) {\n"
    "            hy = clamp(hy, vec2(actUvMin.y), vec2(actUvMax.y));\n"
    "        }\n"
    "        depthRow = vec3(hy, sy.z);\n"
    "    }\n"
    "    if (u_showDepth > 0.5) {\n"
    "        float dd = inBar ? u_convergence : depthAt(v_plain.x);\n"
    "        fragColor = vec4(dd, dd, dd, 1.0);\n"
    "        return;\n"
    "    }\n"
    "    vec2 tc = v_plain;\n"
    "    if (u_sourceFormat > 0.5 && u_sourceFormat < 1.5) {\n"
    "        tc.x = tc.x * 0.5 + (u_eyeIndex > 0.5 ? 0.5 : 0.0);\n"
    "        fragColor = texture(u_texture, (u_texmatrix * vec4(tc, 0.0, 1.0)).xy);\n"
    "        if (u_gradeOn > 0.5) {\n"
    "            fragColor.rgb = grade(fragColor.rgb);\n"
    "        }\n"
    "        fragColor.rgb *= u_tint;\n"
    "        return;\n"
    "    }\n"
    "    if (u_sourceFormat >= 1.5) {\n"
    "        tc.y = tc.y * 0.5 + (u_eyeIndex < 0.5 ? 0.5 : 0.0);\n"
    "        fragColor = texture(u_texture, (u_texmatrix * vec4(tc, 0.0, 1.0)).xy);\n"
    "        if (u_gradeOn > 0.5) {\n"
    "            fragColor.rgb = grade(fragColor.rgb);\n"
    "        }\n"
    "        fragColor.rgb *= u_tint;\n"
    "        return;\n"
    "    }\n"
    "    if (inBar) {\n"
    "        if (u_barTest > 0.5) {\n"
    "            float b = 1.0 - step(0.004, abs(tc.x - 0.5));\n"
    "            fragColor = vec4(b, b, b, 1.0);\n"
    "            return;\n"
    "        }\n"
    "        fragColor = texture(u_texture, (u_texmatrix * vec4(tc, 0.0, 1.0)).xy);\n"
    "        if (u_gradeOn > 0.5) {\n"
    "            fragColor.rgb = grade(fragColor.rgb);\n"
    "        }\n"
    "        fragColor.rgb *= u_tint;\n"
    "        return;\n"
    "    }\n"
    // A pixel near a side edge whose shift points outward has nothing in the
    // frame to read, and the clamp below hands it the edge column, so that
    // column gets smeared across the width of the shift. Letting the shift die
    // away over the last few pixels means nothing asks to leave the frame, and
    // the picture's edge stays where it is in both eyes. Only across, since
    // the shift is horizontal. Fades to zero at the active picture edges too.
    "    float edgeW = smoothstep(0.0, max(u_edgeFade, 1e-6),\n"
    "                             min(v_plain.x - cMin.x, cMax.x - v_plain.x));\n"
    "    float disp = edgeW * u_disparity;\n"
    "    if (u_occlusion > 0.5) {\n"
    // The offset map already picked the right surface. All that is left is
    // the exact position on it, which the low resolution search only knew to
    // within a texel, and that quantization stair steps along a diagonal
    // silhouette. Two Newton steps against the full resolution depth settle
    // it to well under a pixel.
    "        int reach = int(ceil(abs(u_dispTexels)\n"
    "                        * max(u_convergence, 1.0 - u_convergence))) + 2;\n"
    "        vec2 enc = texture(u_offsets, clamp(v_plain, actUvMin, actUvMax)).rg;\n"
    "        float off = (u_eyeIndex < 0.5 ? enc.r : enc.g) - 0.5;\n"
    "        tc.x = clamp(v_plain.x + edgeW * off * 2.0 * float(reach) / u_lowResWidth,\n"
    "                     cMin.x, cMax.x);\n"
    "        float h = 1.0 / u_frameWidth;\n"
    "        const int last = 1;\n"
    "        for (int i = 0; i < 2; i++) {\n"
    // Where the sample lands comes from d0 alone, so only it takes the cubic
    // read. The pair either side only scales the step. u_depthCubic: 0 = off,
    // 1 = last step only (default > 1920 wide), 2 = all steps (default <= 1920).
    "            float d0 = (u_depthCubic > 1.5 || (u_depthCubic > 0.5 && i == last))\n"
    "                     ? depthAtCubic(tc.x)\n"
    "                     : texture(u_depth, depthUvFor(tc.x)).a;\n"
    "            float dm = texture(u_depth, depthUvFor(tc.x - h)).a;\n"
    "            float dp = texture(u_depth, depthUvFor(tc.x + h)).a;\n"
    "            float e = (tc.x - v_plain.x) + disp * (d0 - u_convergence);\n"
    "            float slope = 1.0 + disp * (dp - dm) / (2.0 * h);\n"
    "            if (abs(slope) < 0.25) {\n"
    "                slope = 0.25;\n"
    "            }\n"
    "            tc.x = clamp(tc.x - clamp(e / slope, -4.0 * h, 4.0 * h), cMin.x, cMax.x);\n"
    "        }\n"
    "    }\n"
    "    else {\n"
    "        tc.x -= disp * (depthAt(v_plain.x) - u_convergence);\n"
    "    }\n"
    "    if (u_barTest > 0.5) {\n"
    "        float b = 1.0 - step(0.004, abs(tc.x - 0.5));\n"
    "        fragColor = vec4(b, b, b, 1.0);\n"
    "        return;\n"
    "    }\n"
    // Past 0 or 1 the read is left to however the driver treats an external
    // texture off its edge, and the bilinear tap at the edge texel can reach
    // round to the far side of the picture. Held half a texel inside the active
    // picture, the sample stays on the picture and never pulls in black bars.
    "    float clampLo = u_srcInset >= 0.0 ? cMin.x + u_srcInset : u_srcInset;\n"
    "    float clampHi = u_srcInset >= 0.0 ? cMax.x - u_srcInset : 1.0 - u_srcInset;\n"
    "    tc.x = clamp(tc.x, clampLo, clampHi);\n"
    "    fragColor = sampleWarpColor(tc, clampLo, clampHi);\n"
    // On the colour alone, after the shift, so where things sit in each eye
    // is the same graded or not
    "    if (u_gradeOn > 0.5) {\n"
    "        fragColor.rgb = grade(fragColor.rgb);\n"
    "    }\n"
    "    fragColor.rgb *= u_tint;\n"
    "}\n";

// Joint bilateral upsample of the depth map. The model output is a few
// hundred texels across against a 4K frame, so one depth texel covers a block
// of up to 15x8 pixels and every depth boundary reaches the warp as a ramp that
// wide. That ramp is the halo: it shears whatever colour happens to sit under
// it.
//
// Each output pixel weights the 5x5 low resolution depth neighbourhood by how
// closely each neighbour's colour matches the colour here, so the depth edge
// snaps to the colour edge instead of straddling it. Measured on a captured
// frame from a 256 square map this took the edge from 15 px to 5 px, which is
// the resolution limit of the source rather than of this filter.
//
// u_depthSize is the map's width and height, which is the session's.
//
// The guide rides in the rgb of the depth texture, so it is by construction
// the same frame the depth was inferred from. u_sigmaR trades edge snapping
// against depth detail invented out of colour texture: grass and carpet will
// speckle if it is set too tight.
const char* const UPSAMPLE_FRAGMENT_SRC =
    "#version 300 es\n"
    "#extension GL_OES_EGL_image_external_essl3 : require\n"
    "precision highp float;\n"
    "in vec2 v_plain;\n"
    "uniform samplerExternalOES u_texture;\n"
    "uniform sampler2D u_depth;\n"
    "uniform mat4 u_texmatrix;\n"
    "uniform float u_sigmaR;\n"
    "uniform float u_sharp;\n"
    "uniform vec2 u_depthSize;\n"
    "uniform vec4 u_crop;\n"
    "uniform float u_convergence;\n"
    "uniform vec2 u_srcTexel;\n"
    "uniform vec2 u_jbuBoxOffset;\n"
    "uniform float u_jbuBox;\n"
    "out vec4 fragColor;\n"
    "const float SIGMA_S = 1.5;\n"
    "const float FLAT = 0.05;\n"
    "void main() {\n"
    "    vec2 cMin = u_crop.xy;\n"
    "    vec2 cMax = u_crop.xy + u_crop.zw;\n"
    "    if (v_plain.x < cMin.x || v_plain.x > cMax.x\n"
    "            || v_plain.y < cMin.y || v_plain.y > cMax.y) {\n"
    "        fragColor = vec4(u_convergence);\n"
    "        return;\n"
    "    }\n"
    "    vec3 hi;\n"
    "    if (u_jbuBox > 0.5) {\n"
    "        vec2 halfTexel = 0.5 * u_srcTexel;\n"
    "        vec2 tapLo = cMin + halfTexel;\n"
    "        vec2 tapHi = max(cMax - halfTexel, tapLo);\n"
    "        hi = vec3(0.0);\n"
    "        for (int k = 0; k < 4; k++) {\n"
    "            vec2 o = vec2((k & 1) != 0 ? 1.0 : -1.0, (k & 2) != 0 ? 1.0 : -1.0) * u_jbuBoxOffset;\n"
    "            vec2 tc = clamp(v_plain + o, tapLo, tapHi);\n"
    "            hi += texture(u_texture, (u_texmatrix * vec4(tc, 0.0, 1.0)).xy).rgb;\n"
    "        }\n"
    "        hi *= 0.25;\n"
    "    }\n"
    "    else {\n"
    "        hi = texture(u_texture, (u_texmatrix * vec4(v_plain, 0.0, 1.0)).xy).rgb;\n"
    "    }\n"
    "    vec2 activeUv = clamp((v_plain - cMin) / u_crop.zw, vec2(0.0), vec2(1.0));\n"
    "    vec2 lp = activeUv * u_depthSize - 0.5;\n"
    "    ivec2 base = ivec2(floor(lp));\n"
    "    float num = 0.0;\n"
    "    float den = 0.0;\n"
    "    float dlo = 1.0;\n"
    "    float dhi = 0.0;\n"
    "    for (int dy = -2; dy <= 2; dy++) {\n"
    "        for (int dx = -2; dx <= 2; dx++) {\n"
    "            ivec2 q = clamp(base + ivec2(dx, dy), ivec2(0), ivec2(u_depthSize) - 1);\n"
    "            vec4 s = texelFetch(u_depth, q, 0);\n"
    "            vec2 off = vec2(q) - lp;\n"
    "            float ws = exp(-dot(off, off) / (2.0 * SIGMA_S * SIGMA_S));\n"
    "            vec3 cd = hi - s.rgb;\n"
    "            float wr = exp(-dot(cd, cd) / (2.0 * u_sigmaR * u_sigmaR));\n"
    "            float w = ws * wr;\n"
    "            num += w * s.a;\n"
    "            den += w;\n"
    "            dlo = min(dlo, s.a);\n"
    "            dhi = max(dhi, s.a);\n"
    "        }\n"
    "    }\n"
    "    float d = num / max(den, 1e-6);\n"
    // A soft depth ramp across a silhouette spreads the disocclusion over the
    // width of the ramp, and that band is the smear. Pushing each texel to
    // whichever side of the local range it is nearer turns the ramp back into
    // a step, using the min and max of taps already read. Flat neighbourhoods
    // are left alone, so only boundaries move.
    "    float span = dhi - dlo;\n"
    "    if (u_sharp > 0.0 && span >= FLAT) {\n"
    "        float u = clamp((d - dlo) / max(span, 1e-6), 0.0, 1.0);\n"
    "        float snapped = dlo + span / (1.0 + exp(-24.0 * (u - 0.5)));\n"
    "        d = mix(d, snapped, u_sharp);\n"
    "    }\n"
    "    fragColor = vec4(d);\n"
    "}\n";

// Inverts the warp properly, once per frame for both eyes, at the same
// quarter resolution as the depth map.
//
// A source pixel at offset t from this one lands here with error
//     e(t) = t + disp * (d(here + t) - convergence)
// so every zero crossing of e is a source that genuinely lands on this pixel.
// Sampling depth at the destination, which is what the warp did before, is
// only right where depth is flat; at a depth step it is wrong by most of the
// disparity range, which is 57 px at 4K, and that is the smearing. More than
// one crossing means two surfaces compete for this pixel, and the nearest one
// wins, which is what occlusion means.
//
// The whole search span is only about nine texels at this resolution, so the
// exhaustive version is affordable. Both eyes share the depth reads.
const char* const OFFSET_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec2 v_plain;\n"
    "uniform sampler2D u_depth;\n"
    "uniform float u_dispTexels;\n"
    "uniform float u_convergence;\n"
    "uniform vec4 u_crop;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    ivec2 sz = textureSize(u_depth, 0);\n"
    "    int x = int(gl_FragCoord.x);\n"
    "    int y = int(gl_FragCoord.y);\n"
    "    int minX = clamp(int(ceil(u_crop.x * float(sz.x) - 0.5)), 0, sz.x - 1);\n"
    "    int maxX = clamp(int(floor((u_crop.x + u_crop.z) * float(sz.x) - 0.5)), minX, sz.x - 1);\n"
    "    int minY = clamp(int(ceil(u_crop.y * float(sz.y) - 0.5)), 0, sz.y - 1);\n"
    "    int maxY = clamp(int(floor((u_crop.y + u_crop.w) * float(sz.y) - 0.5)), minY, sz.y - 1);\n"
    "    if (x < minX || x > maxX || y < minY || y > maxY) {\n"
    "        fragColor = vec4(0.5, 0.5, 0.0, 1.0);\n"
    "        return;\n"
    "    }\n"
    "    int reach = int(ceil(abs(u_dispTexels)\n"
    "                    * max(u_convergence, 1.0 - u_convergence))) + 2;\n"
    "    vec2 result = vec2(0.0);\n"
    "    for (int eye = 0; eye < 2; eye++) {\n"
    "        float disp = (eye == 0) ? u_dispTexels : -u_dispTexels;\n"
    "        float here = texelFetch(u_depth, ivec2(x, y), 0).a;\n"
    "        float bestD = -1.0;\n"
    "        float bestOff = -disp * (here - u_convergence);\n"
    "        float pd = texelFetch(u_depth,\n"
    "                ivec2(clamp(x - reach, minX, maxX), y), 0).a;\n"
    "        float pe = float(-reach) + disp * (pd - u_convergence);\n"
    "        for (int t = -reach + 1; t <= reach; t++) {\n"
    "            float cd = texelFetch(u_depth,\n"
    "                    ivec2(clamp(x + t, minX, maxX), y), 0).a;\n"
    "            float ce = float(t) + disp * (cd - u_convergence);\n"
    "            float span = ce - pe;\n"
    "            if (pe * ce <= 0.0 && abs(span) > 1e-6) {\n"
    "                float f = clamp(-pe / span, 0.0, 1.0);\n"
    "                float rd = pd + f * (cd - pd);\n"
    "                if (rd > bestD) {\n"
    "                    bestD = rd;\n"
    "                    bestOff = float(t - 1) + f;\n"
    "                }\n"
    "            }\n"
    "            pd = cd;\n"
    "            pe = ce;\n"
    "        }\n"
    "        result[eye] = bestOff;\n"
    "    }\n"
    "    fragColor = vec4(result / (2.0 * float(reach)) + 0.5, 0.0, 1.0);\n"
    "}\n";

// Feeds the depth model. The video is far larger than the map, so a single
// bilinear tap per output pixel aliases badly and the depth map crawls with
// it. A 4x4 box over each destination pixel is still nothing on this GPU.
// u_texel is one destination texel on each axis, so the box covers exactly
// that at any map size.
const char* const DOWNSCALE_FRAGMENT_SRC =
    "#version 300 es\n"
    "#extension GL_OES_EGL_image_external_essl3 : require\n"
    "precision highp float;\n"
    "in vec2 v_plain;\n"
    "uniform samplerExternalOES u_texture;\n"
    "uniform mat4 u_texmatrix;\n"
    "uniform vec2 u_texel;\n"
    "uniform vec4 u_crop;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    vec2 cMin = u_crop.xy;\n"
    "    vec2 cMax = u_crop.xy + u_crop.zw;\n"
    "    vec2 base = cMin + v_plain * u_crop.zw;\n"
    "    vec3 sum = vec3(0.0);\n"
    "    for (int y = 0; y < 4; y++) {\n"
    "        for (int x = 0; x < 4; x++) {\n"
    "            vec2 off = (vec2(float(x), float(y)) - 1.5) * (0.25 * u_texel) * u_crop.zw;\n"
    "            vec2 tc = clamp(base + off, cMin, cMax);\n"
    "            sum += texture(u_texture, (u_texmatrix * vec4(tc, 0.0, 1.0)).xy).rgb;\n"
    "        }\n"
    "    }\n"
    "    fragColor = vec4(sum * (1.0 / 16.0), 1.0);\n"
    "}\n";

// Copies the decoded OES frame (with SurfaceTexture transform baked in) into a
// GL_TEXTURE_2D slot in the delayed-presentation ring.
const char* const COPY_OES_FRAGMENT_SRC =
    "#version 300 es\n"
    "#extension GL_OES_EGL_image_external_essl3 : require\n"
    "precision highp float;\n"
    "in vec2 v_plain;\n"
    "uniform samplerExternalOES u_texture;\n"
    "uniform mat4 u_texmatrix;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    fragColor = texture(u_texture, (u_texmatrix * vec4(v_plain, 0.0, 1.0)).xy);\n"
    "}\n";

// Linearly blends two neighbouring depth maps (guide + depth) for 50/60 fps
// in-between frames in aligned mode.
const char* const DEPTH_BLEND_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D u_depthA;\n"
    "uniform sampler2D u_depthB;\n"
    "uniform float u_mix;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    vec4 a = texelFetch(u_depthA, p, 0);\n"
    "    vec4 b = texelFetch(u_depthB, p, 0);\n"
    "    fragColor = mix(a, b, u_mix);\n"
    "}\n";

// GPU depth post-processing Pass 1: flips raw top-down model output into GL
// bottom-up order, remaps previous R32F EMA from u_prevCrop into u_curCrop on
// crop changes (no hard reset), updates per-texel EMA (with non-finite guard),
// applies the compressive depth curve pow(norm, u_gamma), and writes normalised
// [0..1] depth into a second R16F MRT attachment.
const char* const DEPTH_EMA_NORM_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D u_raw;\n"
    "uniform sampler2D u_prevEma;\n"
    "uniform ivec2 u_size;\n"
    "uniform float u_alpha;\n"
    "uniform float u_seed;\n"
    "uniform float u_fallbackLo;\n"
    "uniform float u_rangeLo;\n"
    "uniform float u_rangeScale;\n"
    "uniform float u_gamma;\n"
    "uniform vec4 u_prevCrop;\n"
    "uniform vec4 u_curCrop;\n"
    "uniform float u_cropChanged;\n"
    "layout(location = 0) out vec4 outEma;\n"
    "layout(location = 1) out vec4 outNorm;\n"
    "void main() {\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    float rawVal = texelFetch(u_raw, ivec2(p.x, u_size.y - 1 - p.y), 0).r;\n"
    "    bool rawFinite = !(isnan(rawVal) || isinf(rawVal));\n"
    "    float emaVal;\n"
    "    if (u_seed > 0.5) {\n"
    "        emaVal = rawVal;\n"
    "    }\n"
    "    else if (u_cropChanged > 0.5) {\n"
    "        vec2 curUv = (vec2(p) + 0.5) / vec2(u_size);\n"
    "        vec2 fullUv = u_curCrop.xy + curUv * u_curCrop.zw;\n"
    "        vec2 prevUv = (fullUv - u_prevCrop.xy) / max(u_prevCrop.zw, vec2(1e-5));\n"
    "        if (prevUv.x < 0.0 || prevUv.x > 1.0 || prevUv.y < 0.0 || prevUv.y > 1.0) {\n"
    "            emaVal = rawVal;\n"
    "        }\n"
    "        else {\n"
    "            vec2 fp = prevUv * vec2(u_size) - 0.5;\n"
    "            ivec2 p0 = ivec2(floor(fp));\n"
    "            ivec2 q0 = clamp(p0, ivec2(0), u_size - 1);\n"
    "            ivec2 q1 = clamp(p0 + ivec2(1), ivec2(0), u_size - 1);\n"
    "            vec2 t = clamp(fp - floor(fp), 0.0, 1.0);\n"
    "            float s00 = texelFetch(u_prevEma, q0, 0).r;\n"
    "            float s10 = texelFetch(u_prevEma, ivec2(q1.x, q0.y), 0).r;\n"
    "            float s01 = texelFetch(u_prevEma, ivec2(q0.x, q1.y), 0).r;\n"
    "            float s11 = texelFetch(u_prevEma, q1, 0).r;\n"
    "            float wSum = 0.0;\n"
    "            float vSum = 0.0;\n"
    "            float w00 = (1.0 - t.x) * (1.0 - t.y);\n"
    "            float w10 = t.x * (1.0 - t.y);\n"
    "            float w01 = (1.0 - t.x) * t.y;\n"
    "            float w11 = t.x * t.y;\n"
    "            if (!(isnan(s00) || isinf(s00))) { vSum += w00 * s00; wSum += w00; }\n"
    "            if (!(isnan(s10) || isinf(s10))) { vSum += w10 * s10; wSum += w10; }\n"
    "            if (!(isnan(s01) || isinf(s01))) { vSum += w01 * s01; wSum += w01; }\n"
    "            if (!(isnan(s11) || isinf(s11))) { vSum += w11 * s11; wSum += w11; }\n"
    "            if (rawFinite) {\n"
    "                emaVal = wSum > 1e-6 ? ((vSum / wSum) + u_alpha * (rawVal - (vSum / wSum))) : rawVal;\n"
    "            }\n"
    "            else {\n"
    "                emaVal = wSum > 1e-6 ? (vSum / wSum) : rawVal;\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    else {\n"
    "        float prevVal = texelFetch(u_prevEma, p, 0).r;\n"
    "        bool prevFinite = !(isnan(prevVal) || isinf(prevVal));\n"
    "        if (rawFinite) {\n"
    "            emaVal = prevFinite ? (prevVal + u_alpha * (rawVal - prevVal)) : rawVal;\n"
    "        }\n"
    "        else {\n"
    "            emaVal = prevVal;\n"
    "        }\n"
    "    }\n"
    "    bool emaFinite = !(isnan(emaVal) || isinf(emaVal));\n"
    "    float readVal = emaFinite ? emaVal : u_fallbackLo;\n"
    "    float normVal = clamp((readVal - u_rangeLo) * u_rangeScale, 0.0, 1.0);\n"
    "    normVal = normVal > 0.0 ? pow(normVal, u_gamma) : 0.0;\n"
    "    outEma = vec4(emaVal, 0.0, 0.0, 1.0);\n"
    "    outNorm = vec4(normVal, 0.0, 0.0, 1.0);\n"
    "}\n";

// GPU depth post-processing Passes 2..7: 1D separable box blur with paired
// bilinear fetches (half the texture reads, exact clamp-to-edge semantics).
const char* const DEPTH_BLUR_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec2 v_plain;\n"
    "uniform sampler2D u_src;\n"
    "uniform vec2 u_step;\n"
    "uniform int u_radius;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    float sum = texture(u_src, v_plain).r;\n"
    "    int k = 1;\n"
    "    for (; k + 1 <= u_radius; k += 2) {\n"
    "        vec2 off = (float(k) + 0.5) * u_step;\n"
    "        sum += 2.0 * (texture(u_src, v_plain + off).r\n"
    "                    + texture(u_src, v_plain - off).r);\n"
    "    }\n"
    "    if (k <= u_radius) {\n"
    "        vec2 off = float(k) * u_step;\n"
    "        sum += texture(u_src, v_plain + off).r\n"
    "             + texture(u_src, v_plain - off).r;\n"
    "    }\n"
    "    fragColor = vec4(sum / float(2 * u_radius + 1), 0.0, 0.0, 1.0);\n"
    "}\n";

// GPU depth post-processing helper pass (only executed when the logo mask is
// active AND remapping or cone is on): writes the remapped (+ optional cone)
// scalar depth into an R16F target so the 33x17 logo low-pass blurs the exact
// remapped depth.
const char* const DEPTH_REMAP_ONLY_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D u_norm;\n"
    "uniform sampler2D u_low;\n"
    "uniform float u_remapping;\n"
    "uniform float u_conv;\n"
    "uniform float u_kg;\n"
    "uniform float u_kl;\n"
    "uniform float u_coneOn;\n"
    "out vec4 fragColor;\n"
    "float remappedAt(ivec2 q) {\n"
    "    float n = texelFetch(u_norm, q, 0).r;\n"
    "    if (u_remapping > 0.5) {\n"
    "        float l = texelFetch(u_low, q, 0).r;\n"
    "        return clamp(u_conv + u_kg * (l - u_conv) + u_kl * (n - l), 0.0, 1.0);\n"
    "    }\n"
    "    return n;\n"
    "}\n"
    "void main() {\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    float v = remappedAt(p);\n"
    "    if (u_coneOn > 0.5) {\n"
    "        int maxX = textureSize(u_norm, 0).x - 1;\n"
    "        for (int t = 1; t <= 8; t++) {\n"
    "            float pen = 0.08 * float(t);\n"
    "            v = max(v, remappedAt(ivec2(max(p.x - t, 0), p.y)) - pen);\n"
    "            v = max(v, remappedAt(ivec2(min(p.x + t, maxX), p.y)) - pen);\n"
    "        }\n"
    "        v = clamp(v, 0.0, 1.0);\n"
    "    }\n"
    "    fragColor = vec4(v, 0.0, 0.0, 1.0);\n"
    "}\n";

// GPU depth post-processing Final Pass: splits normalised depth into overall
// shape (low) and local detail (norm - low), applies kg/kl remap, optionally
// runs the horizontal one-sided slope limit (cone, radius 8, slope 0.08),
// blends static overlays (logos) toward a wide 33x17 local low-pass of the
// remapped depth (u_logoTarget) via R8 u_logoMask, and packs the RGBA8 guide
// colour + final depth directly into the target depth slot.
const char* const DEPTH_REMAP_PACK_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D u_guide;\n"
    "uniform sampler2D u_norm;\n"
    "uniform sampler2D u_low;\n"
    "uniform sampler2D u_logoMask;\n"
    "uniform sampler2D u_logoTarget;\n"
    "uniform float u_remapping;\n"
    "uniform float u_conv;\n"
    "uniform float u_kg;\n"
    "uniform float u_kl;\n"
    "uniform float u_coneOn;\n"
    "uniform float u_logoOn;\n"
    "out vec4 fragColor;\n"
    "float remappedAt(ivec2 q) {\n"
    "    float n = texelFetch(u_norm, q, 0).r;\n"
    "    if (u_remapping > 0.5) {\n"
    "        float l = texelFetch(u_low, q, 0).r;\n"
    "        return clamp(u_conv + u_kg * (l - u_conv) + u_kl * (n - l), 0.0, 1.0);\n"
    "    }\n"
    "    return n;\n"
    "}\n"
    "void main() {\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    vec3 guide = texelFetch(u_guide, p, 0).rgb;\n"
    "    float v = remappedAt(p);\n"
    "    if (u_coneOn > 0.5) {\n"
    "        int maxX = textureSize(u_norm, 0).x - 1;\n"
    "        for (int t = 1; t <= 8; t++) {\n"
    "            float pen = 0.08 * float(t);\n"
    "            v = max(v, remappedAt(ivec2(max(p.x - t, 0), p.y)) - pen);\n"
    "            v = max(v, remappedAt(ivec2(min(p.x + t, maxX), p.y)) - pen);\n"
    "        }\n"
    "        v = clamp(v, 0.0, 1.0);\n"
    "    }\n"
    "    if (u_logoOn > 0.5) {\n"
    "        float w = texelFetch(u_logoMask, p, 0).r;\n"
    "        float flatTarget = texelFetch(u_logoTarget, p, 0).r;\n"
    "        v = mix(v, flatTarget, w);\n"
    "    }\n"
    "    fragColor = vec4(guide, v);\n"
    "}\n";

// Feeds the ambilight. Thirty two square is coarse enough to read as a wash
// rather than as a blurred copy of the picture, and the same 4x4 box the depth
// downscale uses is what keeps it steady: one tap per output texel and the
// colours crawl as the sample points cross detail in the frame.
// u_crop is the region of the frame worth sampling, x0 y0 w h, and letterbox
// detection narrows it to the picture inside the black bars. At 0 0 1 1 the
// output is what it was before there was a crop at all.
// The picture grade goes on each tap rather than on their sum, so the sample
// is the average of what the screen shows. The letterbox detector draws with
// it off, so a lifted black bar is still found as a bar.
const char* const AMBI_FRAGMENT_SRC =
    "#version 300 es\n"
    "#extension GL_OES_EGL_image_external_essl3 : require\n"
    "precision highp float;\n"
    "in vec2 v_plain;\n"
    "uniform samplerExternalOES u_texture;\n"
    "uniform mat4 u_texmatrix;\n"
    "uniform vec4 u_crop;\n"
    GRADE_GLSL
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    vec2 base = u_crop.xy + v_plain * u_crop.zw;\n"
    "    vec3 sum = vec3(0.0);\n"
    "    for (int y = 0; y < 4; y++) {\n"
    "        for (int x = 0; x < 4; x++) {\n"
    // Shrunk with the crop, so the box stays inside the content it belongs to
    // instead of reaching back over the bar
    "            vec2 off = (vec2(float(x), float(y)) - 1.5) * (0.25 / 32.0) * u_crop.zw;\n"
    "            vec2 tc = base + off;\n"
    "            vec3 c = texture(u_texture, (u_texmatrix * vec4(tc, 0.0, 1.0)).xy).rgb;\n"
    "            if (u_gradeOn > 0.5) {\n"
    "                c = grade(c);\n"
    "            }\n"
    "            sum += c;\n"
    "        }\n"
    "    }\n"
    "    fragColor = vec4(sum * (1.0 / 16.0), 1.0);\n"
    "}\n";

// The glow's copy of the sample texture: every texel lifted to a steady luma,
// so the glow takes its hue from the picture and its brightness from the glow
// level, and the ring of edge texels rolled off where the picture goes dark.
// Only the ring and the texels just inside it reach the glow's border. An edge
// texel that is dark first looks a little way into the picture, so a thin dark
// border does not take the colour with it. One still dark then takes the
// colour of the lit texels near it along the ring, weighted by how lit they
// are and falling smoothly with distance, at as much brightness as the nearest
// of them carries that far. A lit run then ramps down into a dark one instead
// of stopping at its boundary, and a long dark run still ends in black. Lit
// texels are left as the normalisation made them.
//
// The same sums as xr_glow.c, with its constants handed in as uniforms.
const char* const GLOW_EDGE_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D u_texture;\n"
    // The luma target, floor and top of the knee, then where lit starts and
    // ends, then the reach along the ring in texels and the inward steps
    "uniform vec3 u_luma;\n"
    "uniform vec2 u_lit;\n"
    "uniform float u_reach;\n"
    "uniform int u_steps;\n"
    "out vec4 fragColor;\n"
    // 32 is AMBI_SAMPLE_TEX, kept in step by hand. The ring runs round it
    // anticlockwise from the bottom left corner, 31 texels a side.
    "const int N = 32;\n"
    "const int RING = 4 * (N - 1);\n"
    "vec3 lifted(ivec2 p) {\n"
    "    vec3 c = texelFetch(u_texture, p, 0).rgb;\n"
    "    float l = dot(c, vec3(0.2126, 0.7152, 0.0722));\n"
    "    float s = smoothstep(u_luma.y, u_luma.z, l);\n"
    "    return clamp(c * (mix(l, u_luma.x, s) / max(l, 1e-5)), 0.0, 1.0);\n"
    "}\n"
    "float lit(vec3 c) {\n"
    "    return smoothstep(u_lit.x, u_lit.y, max(c.r, max(c.g, c.b)));\n"
    "}\n"
    "ivec2 ringTexel(int i) {\n"
    "    if (i < N - 1) return ivec2(i, 0);\n"
    "    if (i < 2 * (N - 1)) return ivec2(N - 1, i - (N - 1));\n"
    "    if (i < 3 * (N - 1)) return ivec2(3 * (N - 1) - i, N - 1);\n"
    "    return ivec2(0, RING - i);\n"
    "}\n"
    "int ringIndex(ivec2 p) {\n"
    "    if (p.y == 0) return p.x;\n"
    "    if (p.x == N - 1) return (N - 1) + p.y;\n"
    "    if (p.y == N - 1) return 3 * (N - 1) - p.x;\n"
    "    return RING - p.y;\n"
    "}\n"
    // The texel's colour, or where it is dark the first lit one further in.
    // Whole texels, since a fetch between a dark one and a lit one reads as
    // lit at half the brightness. Corners look in along the diagonal.
    "vec3 edgeColour(int i) {\n"
    "    ivec2 p = ringTexel(i);\n"
    "    ivec2 inward = ivec2(p.x == 0 ? 1 : (p.x == N - 1 ? -1 : 0),\n"
    "                         p.y == 0 ? 1 : (p.y == N - 1 ? -1 : 0));\n"
    "    vec3 c = lifted(p);\n"
    "    for (int s = 1; s <= u_steps; s++) {\n"
    "        vec3 deeper = lifted(p + inward * s);\n"
    "        c = mix(deeper, c, lit(c));\n"
    "    }\n"
    "    return c;\n"
    "}\n"
    "void main() {\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    if (p.x > 0 && p.y > 0 && p.x < N - 1 && p.y < N - 1) {\n"
    "        fragColor = vec4(lifted(p), 1.0);\n"
    "        return;\n"
    "    }\n"
    "    int j = ringIndex(p);\n"
    "    int r = min(int(u_reach), RING / 2 - 1);\n"
    "    vec3 own = vec3(0.0);\n"
    "    vec3 sum = vec3(0.0);\n"
    "    float weight = 0.0;\n"
    "    float carried = 0.0;\n"
    "    for (int k = -r; k <= r; k++) {\n"
    "        vec3 c = edgeColour((j + k + RING) % RING);\n"
    "        float t = float(k) / u_reach;\n"
    "        float w = (1.0 - t * t) * lit(c);\n"
    "        sum += c * w;\n"
    "        weight += w;\n"
    "        carried = max(carried, w);\n"
    "        if (k == 0) {\n"
    "            own = c;\n"
    "        }\n"
    "    }\n"
    "    vec3 nearby = sum / max(weight, 1e-4);\n"
    "    vec3 c = own + nearby * (carried * (1.0 - lit(own)));\n"
    "    fragColor = vec4(clamp(c, 0.0, 1.0), 1.0);\n"
    "}\n";

// The glow itself. The quad is larger than the screen, so the middle of it
// covers the picture and only the border is ever seen. Sampling the colour
// texture over that middle and letting the clamp carry the edge texels outward
// is what spreads the frame's colours into the space around it.
const char* const GLOW_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec2 v_plain;\n"
    "uniform sampler2D u_texture;\n"
    "uniform float u_intensity;\n"
    // 1 takes the colour through a spline widened by three texels, 0 through
    // the spline alone
    "uniform float u_blur;\n"
    "out vec4 fragColor;\n"
    // 1.7 is GLOW_SCALE and 32.0 is AMBI_SAMPLE_TEX, both kept in step by hand
    "const float scale = 1.7;\n"
    "const float size = 32.0;\n"
    // A cubic B spline over the colour texture, done as four bilinear fetches.
    // Plain bilinear puts a crease at every texel boundary, and magnified this
    // far those creases are the lines that showed across the glow. This kernel
    // approximates rather than interpolates, so it smooths the texel to texel
    // steps on the way as well.
    "vec3 spline(vec2 fuv) {\n"
    "    vec2 tc = fuv * size - 0.5;\n"
    "    vec2 base = floor(tc);\n"
    "    vec2 f = tc - base;\n"
    "    vec2 f2 = f * f;\n"
    "    vec2 f3 = f2 * f;\n"
    "    vec2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;\n"
    "    vec2 w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;\n"
    "    vec2 w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;\n"
    "    vec2 w3 = f3 / 6.0;\n"
    // Each pair of taps folds into one bilinear fetch placed between them, so
    // sixteen texel reads come out of four
    "    vec2 g0 = w0 + w1;\n"
    "    vec2 g1 = w2 + w3;\n"
    "    vec2 h0 = (base - 0.5 + w1 / g0) / size;\n"
    "    vec2 h1 = (base + 1.5 + w3 / g1) / size;\n"
    "    vec3 c00 = texture(u_texture, vec2(h0.x, h0.y)).rgb;\n"
    "    vec3 c10 = texture(u_texture, vec2(h1.x, h0.y)).rgb;\n"
    "    vec3 c01 = texture(u_texture, vec2(h0.x, h1.y)).rgb;\n"
    "    vec3 c11 = texture(u_texture, vec2(h1.x, h1.y)).rgb;\n"
    "    return mix(mix(c11, c01, g0.x), mix(c10, c00, g0.x), g0.y);\n"
    "}\n"
    // The average of nine spline evaluations one sample texel apart, so the
    // picture's own detail stops reaching the rim and only its colour does.
    // The spline averaged over three texels is one kernel six taps wide, and
    // those pair up into three bilinear fetches an axis the way the spline's
    // own four pair into two: nine fetches for what would otherwise be 36,
    // the same numbers to rounding, clamped edges included.
    "vec3 blurredSpline(vec2 fuv) {\n"
    "    vec2 tc = fuv * size - 0.5;\n"
    "    vec2 base = floor(tc);\n"
    "    vec2 f = tc - base;\n"
    "    vec2 f2 = f * f;\n"
    "    vec2 f3 = f2 * f;\n"
    // The spline's weights on base - 1 to base + 2, then the widened
    // kernel's on base - 2 to base + 3
    "    vec2 b0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;\n"
    "    vec2 b1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;\n"
    "    vec2 b2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;\n"
    "    vec2 b3 = f3 / 6.0;\n"
    "    vec2 wb = (b0 + b1) / 3.0;\n"
    "    vec2 wd = (b1 + b2 + b3) / 3.0;\n"
    "    vec2 wf = b3 / 3.0;\n"
    "    vec2 g0 = (2.0 * b0 + b1) / 3.0;\n"
    "    vec2 g1 = (b0 + 2.0 * b1 + 2.0 * b2 + b3) / 3.0;\n"
    "    vec2 g2 = (b2 + 2.0 * b3) / 3.0;\n"
    "    vec2 h0 = (base - 1.5 + wb / g0) / size;\n"
    "    vec2 h1 = (base + 0.5 + wd / g1) / size;\n"
    "    vec2 h2 = (base + 2.5 + wf / g2) / size;\n"
    "    vec3 r0 = texture(u_texture, vec2(h0.x, h0.y)).rgb * g0.x\n"
    "            + texture(u_texture, vec2(h1.x, h0.y)).rgb * g1.x\n"
    "            + texture(u_texture, vec2(h2.x, h0.y)).rgb * g2.x;\n"
    "    vec3 r1 = texture(u_texture, vec2(h0.x, h1.y)).rgb * g0.x\n"
    "            + texture(u_texture, vec2(h1.x, h1.y)).rgb * g1.x\n"
    "            + texture(u_texture, vec2(h2.x, h1.y)).rgb * g2.x;\n"
    "    vec3 r2 = texture(u_texture, vec2(h0.x, h2.y)).rgb * g0.x\n"
    "            + texture(u_texture, vec2(h1.x, h2.y)).rgb * g1.x\n"
    "            + texture(u_texture, vec2(h2.x, h2.y)).rgb * g2.x;\n"
    "    return r0 * g0.y + r1 * g1.y + r2 * g2.y;\n"
    "}\n"
    "void main() {\n"
    "    vec2 uv = v_plain;\n"
    "    vec2 fuv = (uv - 0.5) * scale + 0.5;\n"
    "    vec3 color;\n"
    "    if (u_blur > 0.5) {\n"
    "        color = blurredSpline(fuv);\n"
    "    }\n"
    "    else {\n"
    "        color = spline(fuv);\n"
    "    }\n"
    // Distance out into the border, 0 at the screen edge and 1 at the rim
    "    vec2 d = max(abs(uv - 0.5) - 0.5 / scale, 0.0) / (0.5 - 0.5 / scale);\n"
    "    float t = min(length(d), 1.0);\n"
    // Flat at both ends, so neither the start of the fade nor the rim draws a
    // line of its own. Squared to keep about the strength the plain curve had.
    "    float s = t * t * (3.0 - 2.0 * t);\n"
    "    float fall = (1.0 - s) * (1.0 - s);\n"
    "    float a = fall * u_intensity;\n"
    // Premultiplied, which is what the runtime composites the panel art as
    "    fragColor = vec4(color * a, a);\n"
    "}\n";

// The 3d room. The light the picture throws is worked out per vertex: the only
// thing that changes frame to frame is how much of the screen's light lands on
// each of them. All the fragment side does is pick between the part's vertex
// colour and the atlas it is textured with, which is what keeps a full screen
// projection layer affordable.
const char* const ROOM_VERTEX_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec3 a_position;\n"
    "in vec3 a_color;\n"
    "in float a_spill;\n"
    "in vec2 a_uv;\n"
    "uniform mat4 u_viewproj;\n"
    "uniform sampler2D u_ambi;\n"
    "uniform float u_spillGain;\n"
    "out vec3 v_color;\n"
    "out vec3 v_wash;\n"
    "out vec2 v_uv;\n"
    "void main() {\n"
    // Five taps over the frame's colour texture, centre and the middle of each
    // edge. A wash of light on a wall carries no more detail than that.
    "    vec3 lit = texture(u_ambi, vec2(0.5, 0.5)).rgb;\n"
    "    lit += texture(u_ambi, vec2(0.15, 0.5)).rgb;\n"
    "    lit += texture(u_ambi, vec2(0.85, 0.5)).rgb;\n"
    "    lit += texture(u_ambi, vec2(0.5, 0.15)).rgb;\n"
    "    lit += texture(u_ambi, vec2(0.5, 0.85)).rgb;\n"
    "    vec3 wash = lit * 0.2;\n"
    "    v_color = a_color;\n"
    "    v_wash = wash * (a_spill * u_spillGain);\n"
    "    v_uv = a_uv;\n"
    "    gl_Position = u_viewproj * vec4(a_position, 1.0);\n"
    "}\n";

const char* const ROOM_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision mediump float;\n"
    "in vec3 v_color;\n"
    "in vec3 v_wash;\n"
    "in vec2 v_uv;\n"
    "uniform sampler2D u_room;\n"
    "uniform float u_texMix;\n"
    "uniform float u_dim;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    // A part painted from its vertex colours is at mix 0 and a textured one at
    // 1. The sample happens either way, so a white 1x1 stands in for a part
    // with no atlas. The brightness goes on either side of the mix, so it
    // turns the whole room down and not only its atlases.
    "    vec3 base = mix(v_color, texture(u_room, v_uv).rgb, u_texMix) * u_dim;\n"
    "    fragColor = vec4(base + v_wash, 1.0);\n"
    "}\n";

// The controller model, painted from its vertex colours and lit by one light
// fixed in the room, from above and behind the seat, over a floor of ambient
// so the side turned away from it still reads. Per vertex, which a model this
// small never shows.
const char* const MODEL_VERTEX_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec3 a_position;\n"
    "in vec3 a_normal;\n"
    "in vec3 a_color;\n"
    "uniform mat4 u_viewproj;\n"
    "uniform mat4 u_model;\n"
    "out vec3 v_color;\n"
    "void main() {\n"
    // A turn, at most a mirror, and a move, so the model's own 3x3 carries
    // the normals, the left hand's mirror included
    "    vec3 n = normalize(mat3(u_model) * a_normal);\n"
    "    float lit = 0.45 + 0.55 * max(dot(n, vec3(-0.303, 0.808, 0.505)), 0.0);\n"
    "    v_color = a_color * lit;\n"
    "    gl_Position = u_viewproj * (u_model * vec4(a_position, 1.0));\n"
    "}\n";

const char* const MODEL_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision mediump float;\n"
    "in vec3 v_color;\n"
    "uniform float u_alpha;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    float a = clamp(u_alpha, 0.0, 1.0);\n"
    "    fragColor = vec4(v_color * a, a);\n"
    "}\n";

// The hands drawn in place of the controller model (xr_hand.h). Each vertex
// follows two of the sixteen bones, blended by its weight; the mesh is made in
// hand space and u_model puts it at the grip. The 3x3s are turns, at most a
// mirror for the left hand, so they carry the normals as they are.
const char* const HAND_VERTEX_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec3 a_position;\n"
    "in vec3 a_normal;\n"
    "in vec2 a_bones;\n"
    "in vec2 a_weightAlpha;\n"
    "uniform mat4 u_viewproj;\n"
    "uniform mat4 u_model;\n"
    "uniform mat4 u_bones[16];\n"
    "uniform vec3 u_eye;\n"
    "out vec3 v_normal;\n"
    "out vec3 v_toEye;\n"
    "out float v_alpha;\n"
    "void main() {\n"
    "    int b0 = clamp(int(a_bones.x + 0.5), 0, 15);\n"
    "    int b1 = clamp(int(a_bones.y + 0.5), 0, 15);\n"
    "    float w = a_weightAlpha.x;\n"
    "    mat4 skin = u_bones[b0] * w + u_bones[b1] * (1.0 - w);\n"
    "    vec4 p = u_model * (skin * vec4(a_position, 1.0));\n"
    "    v_normal = mat3(u_model) * (mat3(skin) * a_normal);\n"
    "    v_toEye = u_eye - p.xyz;\n"
    "    v_alpha = a_weightAlpha.y;\n"
    "    gl_Position = u_viewproj * p;\n"
    "}\n";

// Soft and matte: a wrapped key light from the same place as the model's,
// over a sky to ground ambient, with a cool rim where the surface turns away
// from the eye that also thins it a little there. Written premultiplied, as
// the models' layer is composed. u_alphaCut is HAND_DEPTH_ALPHA_CUT in the
// depth pass and 0 in the colour pass: the depth pass leaves out the faded
// wrist, so a barely drawn part never hides what is behind it. It reads the
// mesh's own fade only, so a whole hand fading in keeps its depth.
const char* const HAND_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision mediump float;\n"
    "in vec3 v_normal;\n"
    "in vec3 v_toEye;\n"
    "in float v_alpha;\n"
    "uniform float u_alpha;\n"
    "uniform float u_alphaCut;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    if (v_alpha < u_alphaCut) {\n"
    "        discard;\n"
    "    }\n"
    "    vec3 n = normalize(v_normal);\n"
    "    vec3 e = normalize(v_toEye);\n"
    "    float wrap = max((dot(n, vec3(-0.303, 0.808, 0.505)) + 0.6) / 1.6, 0.0);\n"
    "    vec3 amb = mix(vec3(0.52, 0.50, 0.50), vec3(0.70, 0.72, 0.76), n.y * 0.5 + 0.5);\n"
    "    float rim = 1.0 - clamp(dot(n, e), 0.0, 1.0);\n"
    "    float fres = rim * rim * rim;\n"
    "    vec3 rgb = vec3(0.80, 0.78, 0.76) * (amb * 0.55 + 0.62 * wrap)\n"
    "            + vec3(0.30, 0.31, 0.33) * fres;\n"
    "    float a = (0.94 - 0.40 * fres) * v_alpha * u_alpha;\n"
    "    fragColor = vec4(min(rgb, vec3(1.0)) * a, a);\n"
    "}\n";

// The ray, its dot and the near panels' depth, in the models' own layer
// (xr_pointer_geom.h). Every vertex is where it is in the room and three more
// values: where in its shape (across and along the beam, or x and y on a
// quad) and its light.
const char* const POINTER_VERTEX_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "layout(location = 0) in vec3 a_position;\n"
    "layout(location = 1) in vec3 a_coord;\n"
    "uniform mat4 u_viewproj;\n"
    "out vec3 v_coord;\n"
    "void main() {\n"
    "    v_coord = a_coord;\n"
    "    gl_Position = u_viewproj * vec4(a_position, 1.0);\n"
    "}\n";

// u_shape 0, the beam: the strip of art's gaussian across it (x from -1 to
// 1), its light along it from the vertices. 1, the dot: the art's solid core,
// soft edge and darker rim, x and y from -1 to 1. Both premultiplied, as the
// layer is composed. 2, a panel's depth alone: a rounded rectangle u_rect
// (half width, half height, corner radius, in metres, x and y the same),
// nothing written outside it, and only depth inside, the colour masked off.
const char* const POINTER_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec3 v_coord;\n"
    "uniform int u_shape;\n"
    "uniform vec3 u_rect;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    if (u_shape == 2) {\n"
    "        vec2 q = abs(v_coord.xy) - (u_rect.xy - vec2(u_rect.z));\n"
    "        float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - u_rect.z;\n"
    "        if (d > 0.0) {\n"
    "            discard;\n"
    "        }\n"
    "        fragColor = vec4(0.0);\n"
    "        return;\n"
    "    }\n"
    "    float a;\n"
    "    float shade = 1.0;\n"
    "    if (u_shape == 1) {\n"
    "        float r = length(v_coord.xy);\n"
    "        a = r < 0.45 ? 1.0 : clamp((0.75 - r) / 0.30, 0.0, 1.0);\n"
    "        shade = r < 0.35 ? 1.0 : 0.25;\n"
    "    }\n"
    "    else {\n"
    "        float t = v_coord.x * 3.2;\n"
    "        a = exp(-t * t);\n"
    "    }\n"
    "    a *= clamp(v_coord.z, 0.0, 1.0);\n"
    "    if (a < 0.002) {\n"
    "        discard;\n"
    "    }\n"
    "    fragColor = vec4(vec3(a * shade), a);\n"
    "}\n";

// depth3d G4/G5a: instanced danmaku quad pass into per-eye overlay textures placed at
// real mid distance d_mid. Coordinates a_rect = (x0, y0, w, h) in top-down normalized
// [0..1] zone space. Per-eye relative disparity shifts FAR backward and NEAR forward
// around d_mid while MID has zero in-texture shift.
const char* const DANMAKU_VERTEX_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "layout(location = 0) in vec2 a_corner;\n"
    "layout(location = 1) in vec4 a_rect;\n"
    "layout(location = 2) in vec4 a_uv;\n"
    "layout(location = 3) in vec4 a_colorAlpha;\n"
    "layout(location = 4) in float a_phiDeg;\n"
    "uniform float u_eyeSign;\n"
    "uniform float u_zoneWidthDeg;\n"
    "uniform float u_midPhiDeg;\n"
    "out vec2 v_uv;\n"
    "out vec4 v_colorAlpha;\n"
    "out float v_screenU;\n"
    "void main() {\n"
    "    float shiftU = u_eyeSign * ((a_phiDeg - u_midPhiDeg) * 0.5 / max(u_zoneWidthDeg, 1.0));\n"
    "    float u = a_rect.x + a_corner.x * a_rect.z + shiftU;\n"
    "    float v = a_rect.y + a_corner.y * a_rect.w;\n"
    "    vec2 ndc = vec2(u * 2.0 - 1.0, 1.0 - v * 2.0);\n"
    "    gl_Position = vec4(ndc, 0.0, 1.0);\n"
    "    v_uv = vec2(a_uv.x + a_corner.x * a_uv.z, a_uv.y + a_corner.y * a_uv.w);\n"
    "    v_colorAlpha = a_colorAlpha;\n"
    "    v_screenU = u;\n"
    "}\n";

// Premultiplied GL_RGBA8 danmaku atlas: baked text color, full-color Android emoji,
// 0.08em #0E0F12 stroke, and 1-texel soft drop shadow. Multiplies per-item fade,
// live global opacity, and horizontal edge feathering (4 deg cross/strip, 1.5 deg inside).
const char* const DANMAKU_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision mediump float;\n"
    "in vec2 v_uv;\n"
    "in vec4 v_colorAlpha;\n"
    "in float v_screenU;\n"
    "uniform sampler2D u_atlas;\n"
    "uniform float u_globalOpacity;\n"
    "uniform float u_featherU;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    vec4 tex = texture(u_atlas, v_uv);\n"
    "    if (tex.a < 0.004) {\n"
    "        discard;\n"
    "    }\n"
    "    float edge = 1.0;\n"
    "    if (u_featherU > 0.0001) {\n"
    "        edge = smoothstep(0.0, u_featherU, v_screenU)\n"
    "             * smoothstep(0.0, u_featherU, 1.0 - v_screenU);\n"
    "    }\n"
    "    float mask = v_colorAlpha.a * u_globalOpacity * edge;\n"
    "    fragColor = tex * mask;\n"
    "}\n";

// depth3d G5a: fullscreen quad pass inside the danmaku eye swapchains (0 extra layers)
// drawing either (u_passMode == 0) the off-picture soft dark backing (#0E0F12, 2 deg
// soft edges, far-layer disparity) OR (u_passMode == 1) the zone adjusting outline
// (IDLE dashed 45%, HOVER solid 70%, GRAB solid 100% + corner brackets).
const char* const DANMAKU_BG_VERTEX_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "layout(location = 0) in vec2 a_corner;\n"
    "out vec2 v_uv;\n"
    "void main() {\n"
    "    v_uv = a_corner;\n"
    "    vec2 ndc = vec2(a_corner.x * 2.0 - 1.0, 1.0 - a_corner.y * 2.0);\n"
    "    gl_Position = vec4(ndc, 0.0, 1.0);\n"
    "}\n";

const char* const DANMAKU_BG_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision mediump float;\n"
    "in vec2 v_uv;\n"
    "uniform int u_passMode;\n"
    "uniform float u_backingAlpha;\n"
    "uniform float u_backingShiftU;\n"
    "uniform vec4 u_picRect;\n"
    "uniform vec2 u_featherUV;\n"
    "uniform int u_outlineMode;\n"
    "uniform vec2 u_texSize;\n"
    "uniform vec2 u_zoneV;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    float vMin = u_zoneV.x;\n"
    "    float vMax = u_zoneV.y;\n"
    "    if (u_passMode == 0) {\n"
    "        if (u_backingAlpha <= 0.002) discard;\n"
    "        float su = v_uv.x - u_backingShiftU;\n"
    "        float sv = v_uv.y;\n"
    "        if (su < 0.0 || su > 1.0 || sv < vMin || sv > vMax) discard;\n"
    "        float fu = max(u_featherUV.x, 0.001);\n"
    "        float fv = max(u_featherUV.y, 0.001);\n"
    "        float outer = smoothstep(0.0, fu, su) * smoothstep(0.0, fu, 1.0 - su)\n"
    "                    * smoothstep(0.0, fv, sv - vMin) * smoothstep(0.0, fv, vMax - sv);\n"
    "        float outPic = 1.0;\n"
    "        if (u_picRect.x < u_picRect.z && u_picRect.y < u_picRect.w) {\n"
    "            float dx = max(u_picRect.x - su, su - u_picRect.z);\n"
    "            float dy = max(u_picRect.y - sv, sv - u_picRect.w);\n"
    "            float nx = dx > 0.0 ? clamp(dx / fu, 0.0, 1.0) : 0.0;\n"
    "            float ny = dy > 0.0 ? clamp(dy / fv, 0.0, 1.0) : 0.0;\n"
    "            outPic = smoothstep(0.0, 1.0, max(nx, ny));\n"
    "        }\n"
    "        float a = u_backingAlpha * outer * outPic;\n"
    "        if (a <= 0.002) discard;\n"
    "        fragColor = vec4(0.055, 0.059, 0.071, 1.0) * a;\n"
    "        return;\n"
    "    }\n"
    "    if (u_outlineMode <= 0) discard;\n"
    "    if (v_uv.y < vMin || v_uv.y > vMax) discard;\n"
    "    vec2 zoneSize = vec2(u_texSize.x, max((vMax - vMin) * u_texSize.y, 1.0));\n"
    "    vec2 px = vec2(v_uv.x * u_texSize.x, (v_uv.y - vMin) * u_texSize.y);\n"
    "    vec2 distEdge = min(px, zoneSize - px);\n"
    "    float d = min(distEdge.x, distEdge.y);\n"
    "    float thick = (u_outlineMode == 3) ? 4.0 : 3.0;\n"
    "    float a = 0.0;\n"
    "    if (d <= thick) {\n"
    "        if (u_outlineMode == 1) {\n"
    "            float perim = (distEdge.y < distEdge.x) ? px.x : px.y;\n"
    "            if (mod(perim, 28.0) < 16.0) a = 0.45;\n"
    "        } else if (u_outlineMode == 2) {\n"
    "            a = 0.70;\n"
    "        } else {\n"
    "            a = 0.85;\n"
    "        }\n"
    "    }\n"
    "    if (u_outlineMode == 3) {\n"
    "        float cornerLen = 28.0;\n"
    "        float cornerThick = 7.0;\n"
    "        bool inCorner = (distEdge.x <= cornerLen && distEdge.y <= cornerThick)\n"
    "                     || (distEdge.y <= cornerLen && distEdge.x <= cornerThick);\n"
    "        if (inCorner) a = 1.0;\n"
    "    }\n"
    "    if (a <= 0.002) discard;\n"
    "    fragColor = vec4(1.0, 1.0, 1.0, 1.0) * a;\n"
    "}\n";

// depth3d G5a optional screen-plane drop shadow behind danmaku (default OFF, §6.13):
// remaps zone-space instances into picture UV [0..1] with down-right (+0.4 deg, +0.4 deg)
// offset and clips strictly to the video picture rectangle.
const char* const DANMAKU_SHADOW_VERTEX_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "layout(location = 0) in vec2 a_corner;\n"
    "layout(location = 1) in vec4 a_rect;\n"
    "layout(location = 2) in vec4 a_uv;\n"
    "layout(location = 3) in vec4 a_colorAlpha;\n"
    "layout(location = 4) in float a_phiDeg;\n"
    "uniform vec4 u_picRect;\n"
    "uniform vec2 u_offsetUV;\n"
    "out vec2 v_uv;\n"
    "out float v_alpha;\n"
    "out vec2 v_picUV;\n"
    "void main() {\n"
    "    vec2 zuv = a_rect.xy + a_corner * a_rect.zw + u_offsetUV;\n"
    "    vec2 picSpan = max(u_picRect.zw - u_picRect.xy, vec2(0.001));\n"
    "    vec2 puv = (zuv - u_picRect.xy) / picSpan;\n"
    "    vec2 ndc = vec2(puv.x * 2.0 - 1.0, 1.0 - puv.y * 2.0);\n"
    "    gl_Position = vec4(ndc, 0.0, 1.0);\n"
    "    v_uv = a_uv.xy + a_corner * a_uv.zw;\n"
    "    v_alpha = a_colorAlpha.a;\n"
    "    v_picUV = puv;\n"
    "}\n";

const char* const DANMAKU_SHADOW_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision mediump float;\n"
    "in vec2 v_uv;\n"
    "in float v_alpha;\n"
    "in vec2 v_picUV;\n"
    "uniform sampler2D u_atlas;\n"
    "uniform float u_globalOpacity;\n"
    "uniform vec2 u_blurStepUV;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    if (v_picUV.x < 0.0 || v_picUV.x > 1.0 || v_picUV.y < 0.0 || v_picUV.y > 1.0) discard;\n"
    "    float a = texture(u_atlas, v_uv).a * 0.36;\n"
    "    a += texture(u_atlas, v_uv + vec2(u_blurStepUV.x, 0.0)).a * 0.16;\n"
    "    a += texture(u_atlas, v_uv - vec2(u_blurStepUV.x, 0.0)).a * 0.16;\n"
    "    a += texture(u_atlas, v_uv + vec2(0.0, u_blurStepUV.y)).a * 0.16;\n"
    "    a += texture(u_atlas, v_uv - vec2(0.0, u_blurStepUV.y)).a * 0.16;\n"
    "    float mask = a * v_alpha * u_globalOpacity * 0.25;\n"
    "    if (mask <= 0.003) discard;\n"
    "    fragColor = vec4(0.055, 0.059, 0.071, 1.0) * mask;\n"
    "}\n";

// Segmented danmaku projection pass (used by hinged curved ABOVE/BELOW strips and
// cylinderless SURROUND): renders N watertight flat segments into a single stereo
// projection layer using highp projective (u*q, v*q, q) coordinates so trapezoids map cleanly
// without diagonal shear or FP16 UV shimmer on 3072-wide source textures, clamped half a texel
// inside the active sub-rect (u_uvClamp) to prevent mipmap border bleed.
const char* const DANMAKU_SURROUND_FALLBACK_VERTEX_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "layout(location = 0) in vec3 a_pos;\n"
    "layout(location = 1) in vec3 a_uvq;\n"
    "uniform mat4 u_viewProj;\n"
    "out highp vec3 v_uvq;\n"
    "void main() {\n"
    "    gl_Position = u_viewProj * vec4(a_pos, 1.0);\n"
    "    v_uvq = a_uvq;\n"
    "}\n";

const char* const DANMAKU_SURROUND_FALLBACK_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "in highp vec3 v_uvq;\n"
    "uniform sampler2D u_tex;\n"
    "uniform highp vec4 u_uvClamp;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    highp vec2 uv = v_uvq.xy / max(v_uvq.z, 1e-5);\n"
    "    uv = clamp(uv, u_uvClamp.xy, u_uvClamp.zw);\n"
    "    vec4 c = texture(u_tex, uv);\n"
    "    if (c.a <= 0.002) discard;\n"
    "    fragColor = c;\n"
    "}\n";

// World-locked passthrough window ("透视键盘区") horizontal quad in LOCAL space:
// reads normalized unit-quad vertices [-1, 1] from a static VBO and scales by
// u_quadHalfExt, sharing the exact horizontal rotation convention as
// ptWinLocalXZToWorld in xr_passthrough_window.c. Used for the edit-mode desk
// and faint top-rectangle outlines.
const char* const PT_WINDOW_VERTEX_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "layout(location = 0) in vec2 a_localXZ;\n"
    "uniform mat4 u_viewProj;\n"
    "uniform vec3 u_center;\n"
    "uniform vec2 u_cosSin;\n"
    "uniform vec2 u_quadHalfExt;\n"
    "out vec2 v_localXZ;\n"
    "void main() {\n"
    "    vec2 localXZ = a_localXZ * u_quadHalfExt;\n"
    "    vec3 worldPos = vec3(\n"
    "        u_center.x + localXZ.x * u_cosSin.x + localXZ.y * u_cosSin.y,\n"
    "        u_center.y,\n"
    "        u_center.z - localXZ.x * u_cosSin.y + localXZ.y * u_cosSin.x\n"
    "    );\n"
    "    gl_Position = u_viewProj * vec4(worldPos, 1.0);\n"
    "    v_localXZ = localXZ;\n"
    "}\n";

// 3D passthrough box cutout vertex shader:
// - u_fullScreen == 0 (normal viewing, eye > 16 cm from box & headFade == 0):
//   draws the front-face-culled outer bounding box [-1, 1]^3 scaled by
//   u_outerHalfExt so every covered pixel runs once with zero face overlap and
//   ~80-90% of screen pixels outside the box are skipped.
// - u_fullScreen != 0 (eye near/inside box or during 150 ms head-inside fade):
//   draws a 2-triangle fullscreen NDC quad reconstructing the exact asymmetric
//   OpenXR eye ray in box-local space so near-plane clipping can never happen.
const char* const PT_WINDOW_BOX_VERTEX_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "layout(location = 0) in vec3 a_pos;\n"
    "uniform int u_fullScreen;\n"
    "uniform mat4 u_boxViewProj;\n"
    "uniform vec3 u_outerHalfExt;\n"
    "uniform vec3 u_rayOriginLocal;\n"
    "uniform mat3 u_eyeToBoxRot;\n"
    "uniform vec4 u_fovTangents;\n"
    "out vec3 v_rayDirLocal;\n"
    "void main() {\n"
    "    if (u_fullScreen != 0) {\n"
    "        vec2 uv = a_pos.xy * 0.5 + 0.5;\n"
    "        vec3 viewDir = vec3(\n"
    "            mix(u_fovTangents.x, u_fovTangents.y, uv.x),\n"
    "            mix(u_fovTangents.z, u_fovTangents.w, uv.y),\n"
    "            -1.0\n"
    "        );\n"
    "        v_rayDirLocal = u_eyeToBoxRot * viewDir;\n"
    "        gl_Position = vec4(a_pos.xy, 0.0, 1.0);\n"
    "    } else {\n"
    "        vec3 localPos = a_pos * u_outerHalfExt;\n"
    "        v_rayDirLocal = localPos - u_rayOriginLocal;\n"
    "        gl_Position = u_boxViewProj * vec4(localPos, 1.0);\n"
    "    }\n"
    "}\n";

// 3D rounded-box analytic cutout pass: rendered once per covered pixel with
// glBlendFuncSeparate(GL_ZERO, GL_SRC_COLOR, GL_ZERO, GL_SRC_ALPHA) over the
// already-drawn environment (3D room, dimmed backdrop, or void black).
// Computes the exact minimum Euclidean distance from the eye ray to the 3D
// extruded rounded rectangle (with zero overlapping faces / zero double-darkening),
// feathers smoothly across u_feather (1.5 cm) along the 3D silhouette, multiplies
// by (1 - u_headFade) for smooth 150 ms head-inside full-passthrough fade, and
// outputs pow(keepAlpha, 1/2.2) in RGB for linear-light blending on sRGB rooms.
const char* const PT_WINDOW_CUT_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec3 v_rayDirLocal;\n"
    "uniform vec3 u_rayOriginLocal;\n"
    "uniform vec4 u_boxHalfExtRad;\n"
    "uniform float u_feather;\n"
    "uniform float u_headFade;\n"
    "uniform int u_boxCut;\n"
    "out vec4 fragColor;\n"
    "float ptBoxSdf(vec3 p, vec3 he, float rad) {\n"
    "    vec2 q = abs(p.xz) - (he.xz - vec2(rad));\n"
    "    float dXZ = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - rad;\n"
    "    float dY = abs(p.y) - he.y;\n"
    "    return length(max(vec2(dXZ, dY), 0.0)) + min(max(dXZ, dY), 0.0);\n"
    "}\n"
    "vec2 ptSlabHit(vec3 ro, vec3 invD, vec3 he) {\n"
    "    vec3 tA = (-he - ro) * invD;\n"
    "    vec3 tB = ( he - ro) * invD;\n"
    "    vec3 tMinV = min(tA, tB);\n"
    "    vec3 tMaxV = max(tA, tB);\n"
    "    float tNear = max(max(tMinV.x, tMinV.y), tMinV.z);\n"
    "    float tFar = min(min(tMaxV.x, tMaxV.y), tMaxV.z);\n"
    "    return vec2(max(tNear, 0.0), tFar);\n"
    "}\n"
    "void main() {\n"
    "    float headKeep = clamp(1.0 - u_headFade, 0.0, 1.0);\n"
    "    if (headKeep <= 0.0001) {\n"
    "        fragColor = vec4(0.0, 0.0, 0.0, 0.0);\n"
    "        return;\n"
    "    }\n"
    "    vec3 he = u_boxHalfExtRad.xyz;\n"
    "    float rad = u_boxHalfExtRad.w;\n"
    "    float feather = max(u_feather, 1e-5);\n"
    "    float boxKeep = 1.0;\n"
    "    if (u_boxCut != 0 && ptBoxSdf(u_rayOriginLocal, he, rad) > 0.0) {\n"
    "        vec3 rd = normalize(v_rayDirLocal);\n"
    "        vec3 safeRd = vec3(\n"
    "            abs(rd.x) > 1e-6 ? rd.x : (rd.x >= 0.0 ? 1e-6 : -1e-6),\n"
    "            abs(rd.y) > 1e-6 ? rd.y : (rd.y >= 0.0 ? 1e-6 : -1e-6),\n"
    "            abs(rd.z) > 1e-6 ? rd.z : (rd.z >= 0.0 ? 1e-6 : -1e-6)\n"
    "        );\n"
    "        vec3 invD = 1.0 / safeRd;\n"
    "        vec2 outerT = ptSlabHit(u_rayOriginLocal, invD, he + vec3(feather));\n"
    "        if (outerT.y >= outerT.x) {\n"
    "            vec2 innerT = ptSlabHit(u_rayOriginLocal, invD, he);\n"
    "            bool hitInside = false;\n"
    "            if (innerT.y >= innerT.x) {\n"
    "                float tMid = 0.5 * (innerT.x + innerT.y);\n"
    "                if (ptBoxSdf(u_rayOriginLocal + rd * tMid, he, rad) <= 0.0) {\n"
    "                    hitInside = true;\n"
    "                }\n"
    "            }\n"
    "            if (hitInside) {\n"
    "                boxKeep = 0.0;\n"
    "            } else {\n"
    "                float lo = outerT.x;\n"
    "                float hi = outerT.y;\n"
    "                float phi = 0.61803398875;\n"
    "                float cT = hi - phi * (hi - lo);\n"
    "                float dT = lo + phi * (hi - lo);\n"
    "                float fc = ptBoxSdf(u_rayOriginLocal + rd * cT, he, rad);\n"
    "                float fd = ptBoxSdf(u_rayOriginLocal + rd * dT, he, rad);\n"
    "                for (int i = 0; i < 12; i++) {\n"
    "                    if (fc < fd) {\n"
    "                        hi = dT;\n"
    "                        dT = cT;\n"
    "                        fd = fc;\n"
    "                        cT = hi - phi * (hi - lo);\n"
    "                        fc = ptBoxSdf(u_rayOriginLocal + rd * cT, he, rad);\n"
    "                    } else {\n"
    "                        lo = cT;\n"
    "                        cT = dT;\n"
    "                        fc = fd;\n"
    "                        dT = lo + phi * (hi - lo);\n"
    "                        fd = ptBoxSdf(u_rayOriginLocal + rd * dT, he, rad);\n"
    "                    }\n"
    "                }\n"
    "                float mT = 0.5 * (lo + hi);\n"
    "                float f0 = ptBoxSdf(u_rayOriginLocal + rd * outerT.x, he, rad);\n"
    "                float f1 = ptBoxSdf(u_rayOriginLocal + rd * outerT.y, he, rad);\n"
    "                float fm = ptBoxSdf(u_rayOriginLocal + rd * mT, he, rad);\n"
    "                float dMin = max(min(min(f0, f1), min(fc, min(fd, fm))), 0.0);\n"
    "                boxKeep = smoothstep(0.0, feather, dMin);\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    float keepAlpha = boxKeep * headKeep;\n"
    "    if (keepAlpha >= 0.9999) {\n"
    "        discard;\n"
    "    }\n"
    "    float srgbFactor = keepAlpha > 0.0 ? pow(keepAlpha, 1.0 / 2.2) : 0.0;\n"
    "    fragColor = vec4(srgbFactor, srgbFactor, srgbFactor, keepAlpha);\n"
    "}\n";

// Edit-mode glowing horizontal outline (+ optional four corner resize handles on
// the desk plane), rendered with premultiplied GL_ONE, GL_ONE_MINUS_SRC_ALPHA.
// Reused at low u_outlineAlpha with u_showCorners == 0 for the faint top rectangle.
const char* const PT_WINDOW_OUTLINE_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec2 v_localXZ;\n"
    "uniform vec4 u_rectParams;\n"
    "uniform int u_hoverCorner;\n"
    "uniform int u_activeCorner;\n"
    "uniform float u_pulse;\n"
    "uniform float u_outlineAlpha;\n"
    "uniform int u_showCorners;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    vec2 halfExt = u_rectParams.xy;\n"
    "    float rad = u_rectParams.z;\n"
    "    vec2 q = abs(v_localXZ) - (halfExt - vec2(rad));\n"
    "    float sdf = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - rad;\n"
    "    float d = abs(sdf);\n"
    "    float core = 1.0 - smoothstep(0.0022, 0.0048, d);\n"
    "    float halo = exp(-d / 0.012) * 0.52 * u_pulse;\n"
    "    vec3 amber = vec3(0.94, 0.66, 0.34);\n"
    "    vec3 coreCol = vec3(1.00, 0.93, 0.78);\n"
    "    float alpha = clamp(core * 0.95 + halo, 0.0, 1.0);\n"
    "    vec3 col = mix(amber, coreCol, core);\n"
    "    if (u_showCorners != 0) {\n"
    "        vec2 corners[4];\n"
    "        corners[0] = vec2(-halfExt.x, -halfExt.y);\n"
    "        corners[1] = vec2( halfExt.x, -halfExt.y);\n"
    "        corners[2] = vec2( halfExt.x,  halfExt.y);\n"
    "        corners[3] = vec2(-halfExt.x,  halfExt.y);\n"
    "        for (int i = 0; i < 4; i++) {\n"
    "            float cd = length(v_localXZ - corners[i]);\n"
    "            bool isActive = (i == u_activeCorner);\n"
    "            bool hovered = (i == u_hoverCorner);\n"
    "            float rDot = isActive ? 0.017 : (hovered ? 0.015 : 0.011);\n"
    "            float dotCore = 1.0 - smoothstep(rDot * 0.65, rDot, cd);\n"
    "            float dotHalo = exp(-cd / (rDot * 1.4)) * (isActive || hovered ? 0.75 : 0.42);\n"
    "            float dotA = clamp(dotCore + dotHalo, 0.0, 1.0);\n"
    "            if (dotA > 0.005) {\n"
    "                vec3 dotCol = (isActive || hovered) ? vec3(1.0, 0.96, 0.85) : coreCol;\n"
    "                col = mix(col, dotCol, dotA);\n"
    "                alpha = max(alpha, dotA);\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    alpha *= clamp(u_outlineAlpha, 0.0, 1.0);\n"
    "    if (alpha <= 0.004) discard;\n"
    "    fragColor = vec4(col * alpha, alpha);\n"
    "}\n";

// Edit-mode faint vertical corner edges of the 3D volume: four Y-axis billboarded
// anti-aliased ribbons rising from the desk rounded corners to the top rectangle.
const char* const PT_WINDOW_EDGE_VERTEX_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "layout(location = 0) in vec3 a_edge;\n"
    "uniform mat4 u_viewProj;\n"
    "uniform vec3 u_eyePos;\n"
    "uniform vec3 u_center;\n"
    "uniform vec2 u_cosSin;\n"
    "uniform vec4 u_rectParams;\n"
    "uniform float u_halfRibbonW;\n"
    "out float v_across;\n"
    "out float v_fracY;\n"
    "void main() {\n"
    "    int idx = int(a_edge.x + 0.5);\n"
    "    float sx = (idx == 1 || idx == 2) ? 1.0 : -1.0;\n"
    "    float sz = (idx >= 2) ? 1.0 : -1.0;\n"
    "    float rad = u_rectParams.z;\n"
    "    float lx = sx * (u_rectParams.x - rad + rad * 0.70710678);\n"
    "    float lz = sz * (u_rectParams.y - rad + rad * 0.70710678);\n"
    "    vec3 anchor = vec3(\n"
    "        u_center.x + lx * u_cosSin.x + lz * u_cosSin.y,\n"
    "        u_center.y + a_edge.z * u_rectParams.w,\n"
    "        u_center.z - lx * u_cosSin.y + lz * u_cosSin.x\n"
    "    );\n"
    "    vec2 toEyeXZ = vec2(u_eyePos.x - anchor.x, u_eyePos.z - anchor.z);\n"
    "    float lenXZ = length(toEyeXZ);\n"
    "    vec2 perpXZ = lenXZ > 1e-4 ? vec2(-toEyeXZ.y, toEyeXZ.x) / lenXZ : vec2(1.0, 0.0);\n"
    "    float across = a_edge.y * u_halfRibbonW;\n"
    "    vec3 worldPos = anchor + vec3(perpXZ.x * across, 0.0, perpXZ.y * across);\n"
    "    gl_Position = u_viewProj * vec4(worldPos, 1.0);\n"
    "    v_across = across;\n"
    "    v_fracY = a_edge.z;\n"
    "}\n";

const char* const PT_WINDOW_EDGE_FRAGMENT_SRC =
    "#version 300 es\n"
    "precision highp float;\n"
    "in float v_across;\n"
    "in float v_fracY;\n"
    "uniform float u_edgeAlpha;\n"
    "uniform float u_pulse;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    float d = abs(v_across);\n"
    "    float core = 1.0 - smoothstep(0.0018, 0.0040, d);\n"
    "    float halo = exp(-d / 0.010) * 0.45 * u_pulse;\n"
    "    float endFade = smoothstep(0.0, 0.04, v_fracY) * smoothstep(0.0, 0.04, 1.0 - v_fracY);\n"
    "    vec3 amber = vec3(0.94, 0.66, 0.34);\n"
    "    vec3 coreCol = vec3(1.00, 0.93, 0.78);\n"
    "    float alpha = clamp(core * 0.90 + halo, 0.0, 1.0) * clamp(u_edgeAlpha, 0.0, 1.0) * (0.35 + 0.65 * endFade);\n"
    "    if (alpha <= 0.004) discard;\n"
    "    vec3 col = mix(amber, coreCol, core);\n"
    "    fragColor = vec4(col * alpha, alpha);\n"
    "}\n";
