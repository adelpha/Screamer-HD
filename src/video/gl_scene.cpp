#include "video/gl_scene.h"

#include "core/image.h"
#include "core/pcx.h"
#include "core/texture_pack.h"
#include "core/track.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <thread>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <optional>
#include <vector>

namespace scr::video {
namespace {

constexpr float kAngle = 6.28318530718f / 2048.0f;
// Texture arrays (one per texture size) the fragment shader can sample from.
constexpr int kMaxGroups = 11;
constexpr int kCubeUnit = 15;  // the reflections' cube (after the groups' units)
constexpr int kFirstGroupUnit = 4;

// One vertex of a triangle as the CPU filler would get it: screen position, 1/z and texel/z
// (interpolated linearly across the screen, as the filler does), the weights of the triangle's
// own corners (outside 0..1 where it was moved out to seal an edge) and what fills it.
struct Vertex {
    float x, y;
    float iz, uz, vz;
    float w0, w1, w2;
    int16_t group, layer, mode, flags;
    float tw, th, bias, flat;
    float lw, lh;  // the size of the texture layer the material is in (it repeats across it)
    // The pixels the filler looks at for the triangle (its own bounding box, in whole pixels):
    // a sealed sliver's moved-out edges meet far beyond its corners, and are cut off there.
    float x0, y0, x1, y1;
    float nxz, nyz, nzz;  // (ours) the smooth normal (camera space) times 1/z: interpolated like u/z
};
static_assert(sizeof(Vertex) == 92);

enum Flags : int16_t { kClampUv = 1, kSealBehind = 2, kTexels = 4, kTrueDepth = 8, kReflectShift = 5 };  // (bits 5-6: Fill::reflect)

constexpr const char* kSceneVs = R"(#version 330 core
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec3 a_izuv;
layout(location = 2) in vec3 a_w;
layout(location = 3) in ivec4 a_fill;   // group, layer, mode, flags
layout(location = 4) in vec4 a_fill2;   // texture width, height, depth bias, flat colour
layout(location = 5) in vec2 a_layer;   // the layer's width and height
layout(location = 6) in vec4 a_box;     // the pixels the triangle may cover: x0, y0, x1, y1 (inclusive)
layout(location = 7) in vec3 a_nz;      // the normal / z
noperspective out vec3 v_nz;
uniform vec2 u_size;
noperspective out float v_iz;
noperspective out vec2 v_uvz;
noperspective out vec3 v_w;
flat out ivec4 v_fill;
flat out vec4 v_fill2;
flat out vec2 v_layer;
flat out vec4 v_box;
void main() {
    gl_Position = vec4(a_pos / u_size * 2.0 - 1.0, 0.0, 1.0);
    v_iz = a_izuv.x;
    v_uvz = a_izuv.yz;
    v_w = a_w;
    v_fill = a_fill;
    v_fill2 = a_fill2;
    v_layer = a_layer;
    v_box = a_box;
    v_nz = a_nz;
}
)";

// The sky's palette index at a pixel, as Renderer::draw_background_rows works it out (the sky
// pass and the fog both use it).
constexpr const char* kSkyFunc = R"(
uniform sampler2D u_palette;     // 256 x 1
uniform sampler2D u_pano;   // palette indices, top row first
uniform sampler2D u_pano_rgb;    // a replacement panorama in full colour (core/texture_pack.h)
uniform int u_has_rgb;
uniform int u_has_pano;
uniform int u_sky;          // palette index without a panorama
uniform int u_fill;         // above and below the panorama
uniform int u_wide;
uniform vec4 u_a;           // x_offset, mid, cx, cy
uniform vec4 u_b;           // across, down, scale, top
uniform vec2 u_rot;         // sin, cos of the roll (0, 1: level)
// where the pixel falls on the panorama, in its texels; false above or below it
bool sky_pos(vec2 frag, out vec2 p) {
    float x = floor(frag.x), y = floor(frag.y);
    float x_offset = u_a.x, mid = u_a.y, cx = u_a.z, cy = u_a.w;
    float across = u_b.x, down = u_b.y, scale = u_b.z, top = u_b.w;
    float s2 = u_rot.x, c2 = u_rot.y;
    float dy = y - cy;
    float u0, v0, dv;
    if (u_wide != 0) {
        u0 = x_offset + mid + (cx - c2 * cx) * across - s2 * dy * down;
        v0 = (cy + c2 * dy - top) / scale - s2 * cx * across;
        dv = s2 * across;
    } else {
        u0 = x_offset + (cx - c2 * cx - s2 * dy) * across;
        v0 = (cy - s2 * cx + c2 * dy - top) / scale;
        dv = s2 / scale;
    }
    p = vec2(u0 + c2 * across * x, v0 + dv * x);
    float row = floor(p.y);
    return row >= 0.0 && row < float(textureSize(u_pano, 0).y);
}
int sky_index(vec2 frag) {
    if (u_has_pano == 0) return u_sky;
    vec2 p;
    if (!sky_pos(frag, p)) return u_fill;
    ivec2 size = textureSize(u_pano, 0);
    int row = int(floor(p.y));
    int col = int(floor(p.x)) % size.x;
    if (col < 0) col += size.x;
    return int(texelFetch(u_pano, ivec2(col, row), 0).r * 255.0 + 0.5);
}
// the sky's colour at a pixel (a replacement panorama: filtered)
vec3 sky_color(vec2 frag) {
    vec2 p;
    if (u_has_pano != 0 && u_has_rgb != 0 && sky_pos(frag, p))
        return texture(u_pano_rgb, p / vec2(textureSize(u_pano, 0))).rgb;
    return texelFetch(u_palette, ivec2(sky_index(frag), 0), 0).rgb;
}
)";

constexpr const char* kSceneFs = R"(
noperspective in float v_iz;
noperspective in vec2 v_uvz;
noperspective in vec3 v_w;
flat in ivec4 v_fill;
flat in vec4 v_fill2;
flat in vec2 v_layer;
flat in vec4 v_box;
noperspective in vec3 v_nz;
uniform sampler2D u_shade;    // 64 x 2: multiply, add (the translucency table, fitted)
// (ours) the cars' reflections and highlights
uniform sampler2DArray u_cube;   // the cube's faces (cube_face_camera)
uniform int u_refl;              // 0: off
uniform vec3 u_refl_amount;      // paint, glass, wheels
uniform vec4 u_proj;             // the camera's projection: cx, cy, fx, fy
uniform mat3 u_cam_to_world;
uniform mat3 u_face[6];          // world -> each face's camera
uniform vec3 u_sun;              // towards the sun, world space
uniform float u_spec;            // the highlights' strength (0: none)
uniform float u_refl_soft;       // how much softer the duller surfaces reflect (0: the cube is soft already)
uniform vec3 u_darken_mul, u_darken_add;
uniform sampler2DArray u_tex0, u_tex1, u_tex2, u_tex3, u_tex4, u_tex5, u_tex6, u_tex7, u_tex8, u_tex9, u_tex10;
uniform vec4 u_fade;          // on, 1/z where it starts, start depth, range
uniform int u_true_depth;     // the second pass of a BiasTest batch: the real depth
uniform float u_bias_add;     // added to every polygon's depth bias (a car's parts over its earlier ones)
uniform float u_grad_scale;   // texel gradients times this pick the mipmap level
uniform int u_linear;         // the textures are filtered (bilinear, trilinear)
uniform int u_fog;            // the fade as fog towards the sky (else the dither)
uniform int u_a2c;            // multisampled: transparent texels by alpha to coverage
layout(location = 0, index = 0) out vec4 o_add;
layout(location = 0, index = 1) out vec4 o_mul;

const float kBayer[16] = float[16](0.03125, 0.53125, 0.15625, 0.65625, 0.78125, 0.28125, 0.90625, 0.40625,
                                   0.21875, 0.71875, 0.09375, 0.59375, 0.96875, 0.46875, 0.84375, 0.34375);

vec4 sample_group(int g, vec3 c, vec2 dx, vec2 dy) {
    if (g == 0) return textureGrad(u_tex0, c, dx, dy);
    if (g == 1) return textureGrad(u_tex1, c, dx, dy);
    if (g == 2) return textureGrad(u_tex2, c, dx, dy);
    if (g == 3) return textureGrad(u_tex3, c, dx, dy);
    if (g == 4) return textureGrad(u_tex4, c, dx, dy);
    if (g == 5) return textureGrad(u_tex5, c, dx, dy);
    if (g == 6) return textureGrad(u_tex6, c, dx, dy);
    if (g == 7) return textureGrad(u_tex7, c, dx, dy);
    if (g == 8) return textureGrad(u_tex8, c, dx, dy);
    if (g == 9) return textureGrad(u_tex9, c, dx, dy);
    return textureGrad(u_tex10, c, dx, dy);
}
vec4 fetch_group(int g, ivec3 c) {
    if (g == 0) return texelFetch(u_tex0, c, 0);
    if (g == 1) return texelFetch(u_tex1, c, 0);
    if (g == 2) return texelFetch(u_tex2, c, 0);
    if (g == 3) return texelFetch(u_tex3, c, 0);
    if (g == 4) return texelFetch(u_tex4, c, 0);
    if (g == 5) return texelFetch(u_tex5, c, 0);
    if (g == 6) return texelFetch(u_tex6, c, 0);
    if (g == 7) return texelFetch(u_tex7, c, 0);
    if (g == 8) return texelFetch(u_tex8, c, 0);
    if (g == 9) return texelFetch(u_tex9, c, 0);
    return texelFetch(u_tex10, c, 0);
}

// A car's surface (class rc: 1 paint, 2 glass, 3 wheels) with the world reflected in it (the
// cube) and the sun's highlight, by the angle it is seen at (Fresnel).
vec3 car_surface(vec3 col, int rc, float iz) {
    if (u_refl == 0 || rc == 0) return col;
    float d = 1.0 / iz;
    vec3 p = vec3((u_proj.x - gl_FragCoord.x) * d / u_proj.z, (u_proj.y - gl_FragCoord.y) * d / u_proj.w, -d);
    vec3 v = normalize(p);
    vec3 n = v_nz / iz;
    if (dot(n, n) < 1e-8) return col;
    n = normalize(n);
    if (dot(n, v) > 0.0) n = -n;  // (seen from behind: the side towards the eye)
    vec3 r = u_cam_to_world * reflect(v, n);
    int face = 0;
    float best = 1e9;
    vec3 cf = vec3(0.0, 0.0, -1.0);
    for (int i = 0; i < 6; ++i) {
        vec3 c = u_face[i] * r;
        if (c.z < best) {
            best = c.z;
            face = i;
            cf = c;
        }
    }
    vec2 uv = vec2(0.5 - 0.5 * cf.x / -cf.z, 0.5 - 0.5 * cf.y / -cf.z);
    // (a fixed level: the coordinates jump where two faces meet, which would pick the smallest one
    // along the seam; the duller the surface the softer)
    vec3 env = textureLod(u_cube, vec3(uv, float(face)), u_refl_soft * (rc == 2 ? 0.0 : rc == 1 ? 1.0 : 2.0)).rgb;
    if (rc == 2) col = vec3(0.035, 0.04, 0.045);  // (dark glass: its texture is the original's painted reflection)
    float amount = rc == 1 ? u_refl_amount.x : rc == 2 ? u_refl_amount.y : u_refl_amount.z;
    float facing = clamp(dot(-v, n), 0.0, 1.0);
    // (Schlick: amount head on, more at a glancing angle; paint and wheels held back there, so
    // that a car seen from behind keeps its colour)
    float graze = pow(1.0 - facing, 5.0);
    float fresnel = amount + (1.0 - amount) * graze * (rc == 2 ? 1.0 : 0.55);
    vec3 outc = mix(col, env, clamp(fresnel, 0.0, 1.0));
    if (u_spec > 0.0) {
        float s = pow(max(dot(r, u_sun), 0.0), rc == 2 ? 256.0 : 64.0) * u_spec * (rc == 3 ? 0.2 : 1.0);
        outc += vec3(1.0, 0.97, 0.9) * s;
    }
    return outc;
}

// The filler lets a pixel be drawn over one up to 0.05% nearer (tz * 1.0005 >= the depth
// there): of nearly coplanar faces the one drawn later shows. A depth test cannot compare one
// value and write another, so the depths are written in steps of that size instead (1/z on a
// log scale, rounded down): within a step the later face wins (GEQUAL), as with the filler.
float depth_value(float tz) {
    float steps = floor(log2(max(tz, exp2(-40.0))) * 1386.64);  // 1 / log2(1.0005)
    return (steps + 60000.0) / 131072.0;
}

void main() {
    int group = v_fill.x, layer = v_fill.y, mode = v_fill.z, flags = v_fill.w;
    vec2 size = v_fill2.xy;
    float bias = v_fill2.z + u_bias_add;
    // texel coordinates and their change across the screen (before any branching)
    vec2 uv = v_uvz / v_iz;
    vec2 uvn = uv / v_layer;
    vec2 gx = dFdx(uvn) * u_grad_scale, gy = dFdy(uvn) * u_grad_scale;

    float iz = v_iz;
    ivec2 px = ivec2(gl_FragCoord.xy);
    if (float(px.x) < v_box.x || float(px.x) > v_box.z || float(px.y) < v_box.y || float(px.y) > v_box.w) discard;
    float fog = 0.0;
    if (u_fade.x > 0.0 && iz < u_fade.y) {
        // the view-distance fade over its last quarter: an ordered dither, or fog
        float frac = (1.0 / iz - 128.0 - u_fade.z) / u_fade.w;
        if (u_fog != 0) {
            if (frac >= 1.0) discard;
            fog = smoothstep(0.0, 1.0, clamp(frac, 0.0, 1.0));
        } else if (!(frac < kBayer[(px.y & 3) * 4 + (px.x & 3)])) {
            discard;
        }
    }
    float tz = bias != 0.0 ? iz / max(1e-3, 1.0 - bias * iz) : iz;
    // pixels past the polygon's own edges (sealing): as if a little further away
    if ((flags & 2) != 0 && any(lessThan(v_w, vec3(0.0)))) tz *= 0.995;
    gl_FragDepth = depth_value(u_true_depth != 0 ? iz : tz);

    vec3 fog_rgb = fog > 0.0 ? sky_color(gl_FragCoord.xy) : vec3(0.0);

    o_mul = vec4(0.0);
    if (mode == 3) {  // darken (fading out with the fog)
        o_add = vec4(u_darken_add * (1.0 - fog), 0.0);
        o_mul = vec4(mix(u_darken_mul, vec3(1.0), fog), 1.0);
        return;
    }
    int rc = (flags >> 5) & 3;
    if (mode == 2 || (flags & 4) == 0) {  // flat
        o_add = vec4(mix(car_surface(texelFetch(u_palette, ivec2(int(v_fill2.w), 0), 0).rgb, rc, iz), fog_rgb, fog), 1.0);
        return;
    }
    // wrapped to the material (or kept on it), in the layer it repeats across (filtered: kept
    // half a texel inside, where the filter would reach past the edge)
    if ((flags & 1) != 0) uv = u_linear != 0 ? clamp(uv, vec2(0.5), size - vec2(0.5)) : clamp(uv, vec2(0.0), size - vec2(1.0 / 256.0));
    else uv -= size * floor(uv / size);
    if (mode == 4) {  // translucent: the palette index in alpha, fitted table
        ivec2 t = clamp(ivec2(floor(uv)), ivec2(0), ivec2(size) - 1);
        int idx = int(fetch_group(group, ivec3(t, layer)).a * 255.0 + 0.5) & 63;
        o_mul = vec4(mix(texelFetch(u_shade, ivec2(idx, 0), 0).rgb, vec3(1.0), fog), 1.0);
        o_add = vec4(texelFetch(u_shade, ivec2(idx, 1), 0).rgb * (1.0 - fog), 0.0);
        return;
    }
    vec4 c = sample_group(group, vec3(uv / v_layer, float(layer)), gx, gy);
    float alpha = 1.0;
    if (mode == 1) {  // transparent texels
        if (u_a2c != 0) {
            // (alpha to coverage: the edge sharpened to about a pixel's width)
            alpha = clamp((c.a - 0.5) / max(fwidth(c.a), 1e-4) + 0.5, 0.0, 1.0);
            if (alpha <= 0.0) discard;
        } else if (c.a < 0.5) {
            discard;
        }
    }
    o_add = vec4(mix(car_surface(c.rgb, rc, iz), fog_rgb, fog), alpha);
}
)";

// The sky: the background panorama (or the sky colour) under everything, as
// Renderer::draw_background_rows works it out for each pixel.
constexpr const char* kSkyVs = R"(#version 330 core
void main() {
    vec2 p = vec2(float((gl_VertexID & 1) * 4 - 1), float((gl_VertexID >> 1) * 4 - 1));
    gl_Position = vec4(p, 0.0, 1.0);
}
)";
// A menu's backdrop (Renderer::set_backdrop): stretched over the picture, nearest texels.
constexpr const char* kBackdropFs = R"(#version 330 core
uniform sampler2D u_backdrop;  // top row first
uniform vec2 u_size;
out vec4 o_color;
void main() {
    o_color = vec4(texture(u_backdrop, gl_FragCoord.xy / u_size).rgb, 1.0);
}
)";

constexpr const char* kSkyFs = R"(
out vec4 o_color;
void main() {
    o_color = vec4(sky_color(gl_FragCoord.xy), 1.0);
}
)";

// new = table[t * 256 + old] (a 64 x 256 palette table) as new = old * mul + add, per colour
// channel, least squares over the 256 old colours, each counted as often as it is used (the
// colours that are really under a shadow or a pane of glass).
void fit_table(const Palette& pal, const uint8_t* table, const double* weight, float mul[3], float add[3]) {
    for (int ch = 0; ch < 3; ++ch) {
        double sx = 0, sy = 0, sxx = 0, sxy = 0, n = 0;
        for (int o = 0; o < 256; ++o) {
            const double wt = weight[o];
            const auto& a = pal[size_t(o)];
            const auto& b = pal[table[o]];
            const double x = (ch == 0 ? a.r : ch == 1 ? a.g : a.b) / 255.0;
            const double y = (ch == 0 ? b.r : ch == 1 ? b.g : b.b) / 255.0;
            sx += wt * x;
            sy += wt * y;
            sxx += wt * x * x;
            sxy += wt * x * y;
            n += wt;
        }
        const double den = n * sxx - sx * sx;
        double m = den > 1e-12 ? (n * sxy - sx * sy) / den : 0.0;
        m = std::clamp(m, 0.0, 1.0);
        mul[ch] = float(m);
        add[ch] = float(std::clamp((sy - m * sx) / n, 0.0, 1.0));
    }
}

GLuint make_texture_2d(GLenum internal, int w, int h, GLenum format, GLenum type, const void* data) {
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GLint(internal), w, h, 0, format, type, data);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

} // namespace

struct GlScene::Impl {
    GLuint scene_prog = 0, sky_prog = 0, vao = 0, vbo = 0, sky_vao = 0;
    GLuint backdrop_prog = 0, backdrop_tex = 0;
    GLint u_backdrop_size = -1;
    const PcxImage* backdrop_of = nullptr;
    GLint u_size = -1, u_darken_mul = -1, u_darken_add = -1, u_fade = -1, u_true_depth = -1, u_grad_scale = -1, u_bias_add = -1;
    GLint u_linear = -1, u_fog = -1, u_a2c = -1;
    GLint u_refl_soft = -1, u_refl = -1, u_refl_amount = -1, u_proj = -1, u_cam_to_world = -1, u_face = -1, u_sun = -1, u_spec = -1;
    float sun[3] = {0.45f, 0.75f, 0.48f};  // towards the sun (world; set_sun)
    float sun_strength = 1.0f;
    // the sky's uniforms in each program (sky pass, scene)
    struct SkyLoc {
        GLint has_pano = -1, sky = -1, fill = -1, wide = -1, a = -1, b = -1, rot = -1, has_rgb = -1;
        void find(GLuint p) {
            has_pano = gl::GetUniformLocation(p, "u_has_pano");
            sky = gl::GetUniformLocation(p, "u_sky");
            fill = gl::GetUniformLocation(p, "u_fill");
            wide = gl::GetUniformLocation(p, "u_wide");
            a = gl::GetUniformLocation(p, "u_a");
            b = gl::GetUniformLocation(p, "u_b");
            rot = gl::GetUniformLocation(p, "u_rot");
            has_rgb = gl::GetUniformLocation(p, "u_has_rgb");
            gl::Uniform1i(gl::GetUniformLocation(p, "u_pano_rgb"), 2);
        }
    };
    SkyLoc sky_loc, scene_sky_loc;
    // the picture (multisampled: drawn in ms_fbo, then resolved into fbo's colour texture)
    GLuint fbo = 0, color = 0, depth = 0;
    GLuint ms_fbo = 0, ms_color = 0, ms_depth = 0;
    int w = 0, h = 0, samples = 0;
    bool drawn = false;
    Quality quality;
    float max_aniso = 1.0f;
    int max_samples = 1;
    // the arrays' sampler state as last set: filter, anisotropy, mipmaps
    int set_filter = -1, set_aniso = -1;
    // the track's textures
    const MaterialLibrary* lib = nullptr;
    const PcxImage* pano_of = nullptr;
    Palette palette{};
    std::vector<uint8_t> shade_of;
    GLuint palette_tex = 0, shade_tex = 0, pano_tex = 0, pano_rgb_tex = 0;
    // replacement textures (core/texture_pack.h); remade when they change
    std::shared_ptr<const TexturePack> pack;
    bool pack_changed = false;
    size_t replaced = 0;
    struct Group {
        GLuint tex = 0;
        int w = 0, h = 0, layers = 0;
    };
    std::vector<Group> groups;
    struct Entry {
        int group = -1, layer = 0, frames = 1;
        float lw = 1, lh = 1;  // the layer's size in the material's texels (a replacement may have more)
        int tint_layer = -1;   // its frames tinted (tint layers: the player's car), after the others
    };
    std::vector<Entry> entries;  // by material index
    // What a change of palette alone needs (repalette): per material, the palette indices its
    // texels use, its replacement (TexturePack::find, 0: none), the scale it is stored at, and
    // which of its frames are the original picture (not a replacement's file).
    struct Made {
        std::array<uint64_t, 4> uses{};
        uint64_t hash = 0;
        int scale = 1;
        std::vector<char> stock;
    };
    std::vector<Made> mades;
    bool tints_stale = false;  // the tinted frames' originals have changed (retint)
    // The tinted frames (TexturePack tint layers) of the cars' materials: made again when the
    // colours change, into their layers (Entry::tint_layer + frame).
    struct TintedFrame {
        size_t mi = 0;
        int frame = 0, car = 0, scheme = 0;
        RgbaImage stock;                                // the original at the layers' size
        std::vector<std::pair<int, RgbaImage>> layers;  // group (0: as it is), picture
    };
    std::vector<TintedFrame> tinted;
    // per car, scheme and group: the average grey of its tint layers and the original colour there
    struct TintStat {
        double grey = 0, r = 0, g = 0, b = 0, n = 0;
    };
    std::map<size_t, TintStat> tint_stats;  // by TintTable::at
    TintTable tints, tints_made;            // the colours wanted, and those the layers hold
    bool mip_filter = false;     // what the arrays' filters are set to
    float darken_mul[3]{0.6f, 0.6f, 0.6f}, darken_add[3]{};
    std::vector<Vertex> verts;

    ~Impl() {
        free_textures();
        if (pano_tex) glDeleteTextures(1, &pano_tex);
        if (pano_rgb_tex) glDeleteTextures(1, &pano_rgb_tex);
        if (backdrop_tex) glDeleteTextures(1, &backdrop_tex);
        if (backdrop_prog) gl::DeleteProgram(backdrop_prog);
        free_target();
        free_cube();
        if (vbo) gl::DeleteBuffers(1, &vbo);
        if (vao) gl::DeleteVertexArrays(1, &vao);
        if (sky_vao) gl::DeleteVertexArrays(1, &sky_vao);
        if (scene_prog) gl::DeleteProgram(scene_prog);
        if (sky_prog) gl::DeleteProgram(sky_prog);
    }

    void free_textures() {
        for (Group& g : groups)
            if (g.tex) glDeleteTextures(1, &g.tex);
        groups.clear();
        entries.clear();
        mades.clear();
        tinted.clear();
        tint_stats.clear();
        if (palette_tex) glDeleteTextures(1, &palette_tex);
        if (shade_tex) glDeleteTextures(1, &shade_tex);
        palette_tex = shade_tex = 0;
        lib = nullptr;
    }

    void free_target() {
        if (fbo) gl::DeleteFramebuffers(1, &fbo);
        if (color) glDeleteTextures(1, &color);
        if (depth) gl::DeleteRenderbuffers(1, &depth);
        if (ms_fbo) gl::DeleteFramebuffers(1, &ms_fbo);
        if (ms_color) gl::DeleteRenderbuffers(1, &ms_color);
        if (ms_depth) gl::DeleteRenderbuffers(1, &ms_depth);
        fbo = color = depth = ms_fbo = ms_color = ms_depth = 0;
        w = h = samples = 0;
        drawn = false;
    }

    // The reflections' cube (ours): six faces of the scene around the player's car, drawn a
    // face or two a frame (set_cube_face), layers of a texture array; the shader finds the face
    // and texel of a direction with the faces' view matrices (cube_view).
    GLuint cube_tex = 0, cube_fbo = 0, cube_depth = 0;
    int cube_w = 0, cube_h = 0, cube_face = -1;
    bool cube_drawn[6]{};
    bool ensure_cube(int nw, int nh) {
        if (cube_fbo && cube_w == nw && cube_h == nh) return true;
        free_cube();
        glGenTextures(1, &cube_tex);
        glBindTexture(GL_TEXTURE_2D_ARRAY, cube_tex);
        gl::TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, nw, nh, 6, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl::GenerateMipmap(GL_TEXTURE_2D_ARRAY);
        gl::GenRenderbuffers(1, &cube_depth);
        gl::BindRenderbuffer(GL_RENDERBUFFER, cube_depth);
        gl::RenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH32F_STENCIL8, nw, nh);
        gl::GenFramebuffers(1, &cube_fbo);
        gl::BindFramebuffer(GL_FRAMEBUFFER, cube_fbo);
        gl::FramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, cube_tex, 0, 0);
        gl::FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, cube_depth);
        const bool ok = gl::CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        gl::BindFramebuffer(GL_FRAMEBUFFER, 0);
        if (!ok) {
            free_cube();
            return false;
        }
        cube_w = nw;
        cube_h = nh;
        return true;
    }
    // The car select's studio from its middle in a direction (y up): a box room with a honeycomb of
    // light for a ceiling (StOo's drawing), upright strips with a glow along its dark side walls,
    // pale end walls and a polished floor that mirrors it all. The brightness, and how much of it
    // is a light's.
    static float studio(float dx, float dy, float dz, float& light, bool mirrored = false) {
        constexpr float kSide = 1.0f, kEnd = 2.0f, kTop = 0.85f, kFloor = 0.3f;
        const auto soft = [](float lo, float hi, float v) {
            const float t = std::clamp((v - lo) / (hi - lo), 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        };
        const auto to = [](float d, float at) { return std::fabs(d) > 1e-5f ? at / std::fabs(d) : 1e9f; };
        const float tx = to(dx, kSide), tz = to(dz, kEnd), ty = to(dy, dy > 0 ? kTop : kFloor);
        const float t = std::min({tx, ty, tz});
        const float x = dx * t, y = dy * t, z = dz * t;
        float base, lit = 0.0f;
        if (t == ty && dy > 0) {
            // hexagons, their edges lit
            constexpr float kS = 1.7320508f, kCells = 4.4f / kTop;  // (cells to the room's unit)
            const auto wrap = [](float a, float m) { return a - m * std::floor(a / m); };
            const float u = x * kCells, v = z * kCells;
            const float ax = wrap(u, 1.0f) - 0.5f, ay = wrap(v, kS) - kS * 0.5f;
            const float bx = wrap(u - 0.5f, 1.0f) - 0.5f, by = wrap(v - kS * 0.5f, kS) - kS * 0.5f;
            const bool first = ax * ax + ay * ay < bx * bx + by * by;
            const float px = std::fabs(first ? ax : bx), py = std::fabs(first ? ay : by);
            const float edge = 0.5f - std::max(px, px * 0.5f + py * kS * 0.5f);  // 0 on the cell's edge
            base = 0.04f;
            lit = std::max(1.0f - soft(0.05f, 0.09f, edge), 0.35f * std::exp(-edge * 14.0f));
        } else if (t == ty) {
            if (mirrored) {
                light = 0.0f;
                return 0.2f;
            }
            float l2 = 0.0f;
            const float seen = studio(dx, -dy, dz, l2, true);  // (what the floor mirrors, more at a glancing angle)
            const float gloss = 0.3f + 0.5f * std::pow(1.0f - std::fabs(dy), 3.0f);
            light = l2 * gloss;
            return 0.2f * (1.0f - gloss) + seen * gloss + 0.05f;
        } else if (t == tx) {
            base = 0.08f;
            const float ox = std::max(0.0f, std::fabs(std::remainder(z + 0.125f, 0.25f)) - 0.035f);
            const float oy = std::max({0.0f, y - 0.66f, -0.18f - y});
            const float away = std::sqrt(ox * ox + oy * oy);
            lit = std::max(1.0f - soft(0.0f, 0.012f, away), 0.45f * std::exp(-away * away / 0.0016f));
        } else {
            base = 0.42f + 0.1f * soft(-kFloor, kTop, y);
        }
        light = lit;
        return base + (1.0f - base) * lit;
    }
    // The menus' cube (ours): no world to reflect, so a studio's (studio), all but its lights tinted
    // with the backdrop's average colour; or the texture folder's studio.png as it is.
    // Blurred (Quality::studio_blur) and small: sharp, the cars' few large panels flash as they turn.
    static constexpr int kStudioFaceW = kCubeFaceW / 2, kStudioFaceH = kCubeFaceH / 2, kStudioSamples = 64;
    const PcxImage* studio_of = nullptr;
    std::vector<float> studio_kept;  // per texel: the brightness and the light's share (-1: not yet)
    float studio_kept_blur = -1.0f;
    void make_studio(const PcxImage& bck) {
        // (small faces: the studio is blurred; a studio.png, or the studio unblurred, as LOW / HIGH)
        const bool file = quality.studio_blur <= 0.0f || (pack && !pack->studio().empty());
        const int fw = file ? kCubeFaceW * std::clamp(quality.reflections, 1, 2) : kStudioFaceW;
        const int fh = file ? kCubeFaceH * std::clamp(quality.reflections, 1, 2) : kStudioFaceH;
        if (studio_of == &bck && cube_tex && cube_w == fw) return;
        if (!ensure_cube(fw, fh)) return;
        studio_of = &bck;
        const Palette pal = bck.palette();
        double tr = 0, tg = 0, tb = 0;
        for (uint8_t i : bck.pixels) {
            tr += pal[i].r;
            tg += pal[i].g;
            tb += pal[i].b;
        }
        const double n = std::max<double>(1, double(bck.pixels.size()));
        const float tint[3] = {float(tr / n / 255.0), float(tg / n / 255.0), float(tb / n / 255.0)};
        // studio.png: all round across, straight up to straight down
        RgbaImage own;
        if (pack && !pack->studio().empty()) {
            if (SurfacePtr s = load_image_rgba(pack->studio())) {
                own.width = s->w;
                own.height = s->h;
                own.pixels.resize(size_t(s->w) * size_t(s->h) * 4);
                for (int y = 0; y < s->h; ++y)
                    std::memcpy(own.pixels.data() + size_t(y) * size_t(s->w) * 4, static_cast<const uint8_t*>(s->pixels) + size_t(y) * size_t(s->pitch), size_t(s->w) * 4);
            } else {
                SDL_Log("textures: cannot read %s: %s", pack->studio().c_str(), SDL_GetError());
            }
        }
        std::vector<uint8_t> px(size_t(cube_w) * size_t(cube_h) * 6 * 4);
        const float blur = std::max(0.0f, quality.studio_blur) / 57.29577951f;
        const int taps = blur > 0.0f ? kStudioSamples : 1;
        // (the room without its tint is the same on every page: worked out once)
        const size_t want = own.pixels.empty() ? size_t(cube_w) * size_t(cube_h) * 6 * 2 : 0;
        if (studio_kept.size() != want || studio_kept_blur != blur) studio_kept.assign(want, -1.0f);
        studio_kept_blur = blur;
        Mat3 views[6];
        for (int face = 0; face < 6; ++face) views[face] = view_matrix(cube_face_camera(0, 0, 0, face, 1.0f));
        parallel(size_t(cube_h) * 6, [&](size_t row) {
            const int face = int(row) / cube_h, y = int(row) % cube_h;
            const Mat3& m = views[face];
            {
                for (int x = 0; x < cube_w; ++x) {
                    // the texel's direction: camera space, then the transpose to the world
                    const float cx = (0.5f - (x + 0.5f) / float(cube_w)) * 2.0f, cy = (0.5f - (y + 0.5f) / float(cube_h)) * 2.0f, cz = -1.0f;
                    const float wy = m.m[0][1] * cx + m.m[1][1] * cy + m.m[2][1] * cz;
                    const float wx = m.m[0][0] * cx + m.m[1][0] * cy + m.m[2][0] * cz;
                    const float wz = m.m[0][2] * cx + m.m[1][2] * cy + m.m[2][2] * cz;
                    const float len = std::sqrt(wx * wx + wy * wy + wz * wz);
                    float light = 0.0f;
                    if (!own.pixels.empty()) {
                        float az = std::atan2(wx, -wz) / 6.28318530718f;
                        az -= std::floor(az);
                        const float fx = az * float(own.width) - 0.5f, fy = std::acos(std::clamp(wy / len, -1.0f, 1.0f)) / 3.14159265f * float(own.height) - 0.5f;
                        const int x0 = int(std::floor(fx)), y0 = int(std::floor(fy));
                        uint8_t* q = px.data() + ((size_t(face) * size_t(cube_h) + size_t(y)) * size_t(cube_w) + size_t(x)) * 4;
                        for (int ch = 0; ch < 3; ++ch) {
                            float sum = 0.0f;
                            for (int n4 = 0; n4 < 4; ++n4) {
                                const int sx = ((x0 + (n4 & 1)) % own.width + own.width) % own.width, sy = std::clamp(y0 + (n4 >> 1), 0, own.height - 1);
                                const float wt = ((n4 & 1) ? fx - float(x0) : 1.0f - fx + float(x0)) * ((n4 >> 1) ? fy - float(y0) : 1.0f - fy + float(y0));
                                sum += wt * float(own.pixels[(size_t(sy) * size_t(own.width) + size_t(sx)) * 4 + size_t(ch)]);
                            }
                            q[ch] = uint8_t(std::clamp(sum + 0.5f, 0.0f, 255.0f));
                        }
                        q[3] = 255;
                        continue;
                    }
                    // blurred: the mean of what lies round the direction, weighted as a Gaussian of
                    // `blur` radians (points of a spiral, as far out as their share of it)
                    const float nx = wx / len, ny = wy / len, nz = wz / len;
                    float ux = std::fabs(ny) < 0.9f ? -nz : 0.0f, uy = std::fabs(ny) < 0.9f ? 0.0f : nz, uz = std::fabs(ny) < 0.9f ? nx : -ny;
                    const float ul = std::sqrt(ux * ux + uy * uy + uz * uz);
                    ux /= ul, uy /= ul, uz /= ul;
                    const float vx = ny * uz - nz * uy, vy = nz * ux - nx * uz, vz = nx * uy - ny * ux;
                    float& kept = studio_kept[((size_t(face) * size_t(cube_h) + size_t(y)) * size_t(cube_w) + size_t(x)) * 2];
                    float& kept_light = (&kept)[1];
                    float c = kept;
                    light = kept_light;
                    if (c < 0.0f) {
                    c = light = 0.0f;
                    for (int n4 = 0; n4 < taps; ++n4) {
                        const float r = blur * std::sqrt(-2.0f * std::log(1.0f - (float(n4) + 0.5f) / float(taps))), a = 2.39996323f * float(n4);
                        const float cr = std::cos(r), sa = std::sin(r) * std::cos(a), sb = std::sin(r) * std::sin(a);
                        float l = 0.0f;
                        c += studio(nx * cr + ux * sa + vx * sb, ny * cr + uy * sa + vy * sb, nz * cr + uz * sa + vz * sb, l);
                        light += l;
                    }
                    c /= float(taps);
                    light /= float(taps);
                    kept = c;
                    kept_light = light;
                    }
                    uint8_t* o = px.data() + ((size_t(face) * size_t(cube_h) + size_t(y)) * size_t(cube_w) + size_t(x)) * 4;
                    for (int ch = 0; ch < 3; ++ch) {
                        const float hue = std::min(1.0f, 0.6f + 0.8f * tint[ch]);  // (the lights white, the rest the backdrop's)
                        o[ch] = uint8_t(std::clamp(c * (hue + (1.0f - hue) * light) * 255.0f, 0.0f, 255.0f));
                    }
                    o[3] = 255;
                }
            }
        });
        glBindTexture(GL_TEXTURE_2D_ARRAY, cube_tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        gl::TexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, cube_w, cube_h, 6, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        gl::GenerateMipmap(GL_TEXTURE_2D_ARRAY);
        for (bool& b : cube_drawn) b = true;
    }

    void free_cube() {
        studio_of = nullptr;
        if (cube_fbo) gl::DeleteFramebuffers(1, &cube_fbo);
        if (cube_tex) glDeleteTextures(1, &cube_tex);
        if (cube_depth) gl::DeleteRenderbuffers(1, &cube_depth);
        cube_fbo = cube_tex = cube_depth = 0;
        cube_w = cube_h = 0;
        for (bool& b : cube_drawn) b = false;
    }

    // The picture's target, multisampled with ns samples (0: none).
    bool ensure_target(int nw, int nh, int ns) {
        ns = ns > 1 ? std::min(ns, max_samples) : 0;
        if (fbo && w == nw && h == nh && samples == ns) return true;
        free_target();
        color = make_texture_2d(GL_RGBA8, nw, nh, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        gl::GenRenderbuffers(1, &depth);
        gl::BindRenderbuffer(GL_RENDERBUFFER, depth);
        gl::RenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH32F_STENCIL8, nw, nh);
        gl::GenFramebuffers(1, &fbo);
        gl::BindFramebuffer(GL_FRAMEBUFFER, fbo);
        gl::FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
        gl::FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
        bool ok = gl::CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        if (ok && ns) {
            gl::GenRenderbuffers(1, &ms_color);
            gl::BindRenderbuffer(GL_RENDERBUFFER, ms_color);
            gl::RenderbufferStorageMultisample(GL_RENDERBUFFER, ns, GL_RGBA8, nw, nh);
            gl::GenRenderbuffers(1, &ms_depth);
            gl::BindRenderbuffer(GL_RENDERBUFFER, ms_depth);
            gl::RenderbufferStorageMultisample(GL_RENDERBUFFER, ns, GL_DEPTH32F_STENCIL8, nw, nh);
            gl::GenFramebuffers(1, &ms_fbo);
            gl::BindFramebuffer(GL_FRAMEBUFFER, ms_fbo);
            gl::FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, ms_color);
            gl::FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, ms_depth);
            ok = gl::CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        }
        gl::BindFramebuffer(GL_FRAMEBUFFER, 0);
        if (!ok) {
            SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OpenGL: cannot draw a %dx%d scene (%d samples)", nw, nh, ns);
            free_target();
            return false;
        }
        w = nw;
        h = nh;
        samples = ns;
        return true;
    }

    // The track's materials as texture arrays, one per size, every animation frame a layer, in
    // the track's palette; and the tables the translucent and darkening materials use.
    // (other_pal: another palette than the track's: a menu's, its backdrop's, which the menus' objects
    // are drawn in)
    void ensure_textures(const Track& t, const Palette* other_pal = nullptr) {
        const Palette& pal_in = other_pal ? *other_pal : t.palette;
        const MaterialLibrary* l = t.materials ? &*t.materials : nullptr;
        if (l == lib && pal_in == palette && t.shade_table == shade_of && palette_tex && !pack_changed) return;
        if (l && l == lib && t.shade_table == shade_of && palette_tex && !pack_changed && repalette(t, pal_in)) return;
        pack_changed = false;
        free_textures();
        lib = l;
        palette = pal_in;
        shade_of = t.shade_table;
        make_tables(t);
        if (!lib) return;

        const uint64_t t0 = SDL_GetTicksNS();
        const auto& mats = lib->materials();
        entries.assign(mats.size(), Entry{});
        mades.assign(mats.size(), Made{});
        build_textures(t, t0);
    }

    // The palette itself, and the tables the translucent and darkening materials use in it.
    void make_tables(const Track& t) {
        if (palette_tex) glDeleteTextures(1, &palette_tex);
        if (shade_tex) glDeleteTextures(1, &shade_tex);
        std::array<uint8_t, 256 * 4> pal{};
        for (size_t i = 0; i < 256; ++i) {
            pal[i * 4 + 0] = palette[i].r;
            pal[i * 4 + 1] = palette[i].g;
            pal[i * 4 + 2] = palette[i].b;
            pal[i * 4 + 3] = 255;
        }
        palette_tex = make_texture_2d(GL_RGBA8, 256, 1, GL_RGBA, GL_UNSIGNED_BYTE, pal.data());
        // how often each colour is used by the track's textures and its background
        std::array<double, 256> weight;
        weight.fill(1.0);
        if (const MaterialLibrary* ml = t.materials ? &*t.materials : nullptr)
            for (uint8_t c : ml->data()) weight[c] += 1.0;
        if (t.background)
            for (uint8_t c : t.background->pixels) weight[c] += 1.0;
        std::array<float, 64 * 2 * 4> shade{};
        if (t.shade_table.size() >= 64 * 256) {
            for (int k = 0; k < 64; ++k) {
                float mul[3], add[3];
                fit_table(palette, t.shade_table.data() + size_t(k) * 256, weight.data(), mul, add);
                for (int ch = 0; ch < 3; ++ch) {
                    shade[size_t(k * 4 + ch)] = mul[ch];
                    shade[size_t((64 + k) * 4 + ch)] = add[ch];
                }
            }
        }
        shade_tex = make_texture_2d(GL_RGBA32F, 64, 2, GL_RGBA, GL_FLOAT, shade.data());
        fit_table(palette, t.darken.data(), weight.data(), darken_mul, darken_add);
    }

    // Frame f of the material as it is stored without a replacement, s times its size.
    RgbaImage stock_frame(const Material& m, int f, int s) const {
        RgbaImage img = material_rgba(*lib, m, f, palette);
        if ((m.type >> 1) == 7)  // (translucent: the palette index in alpha)
            for (int v = 0; v < m.height; ++v)
                for (int u = 0; u < m.width; ++u) img.pixels[(size_t(v) * size_t(m.width) + size_t(u)) * 4 + 3] = lib->texel(m, u, v, f);
        if (s > 1) img = resample(img, m.width * s, m.height * s);
        return img;
    }

    // The same textures in another palette (the menus' pages differ in a few colours): only the
    // layers that use a colour that changed are made again. False: something else changes with
    // it (another replacement), everything has to be.
    bool repalette(const Track& t, const Palette& to) {
        const uint64_t t0 = SDL_GetTicksNS();
        const auto& mats = lib->materials();
        if (mades.size() != mats.size()) return false;
        std::array<uint64_t, 4> changed{};
        for (size_t i = 0; i < 256; ++i)
            if (!(palette[i] == to[i])) changed[i >> 6] |= uint64_t(1) << (i & 63);
        std::vector<char> hit(mats.size(), 0);
        std::atomic<bool> same{true};
        parallel(mats.size(), [&](size_t mi) {
            for (size_t k = 0; k < 4; ++k) hit[mi] |= (mades[mi].uses[k] & changed[k]) ? 1 : 0;
            if (!hit[mi] || !pack || pack->empty() || !texture_replaceable(mats[mi])) return;
            if (pack->find(texture_hash(*lib, mats[mi], to), mi < t.object_textures.size() ? t.object_textures[mi].key : 0) != mades[mi].hash) same = false;
        });
        if (!same) return false;
        palette = to;
        make_tables(t);
        struct Job {
            size_t mi;
            int frame;
        };
        std::vector<Job> jobs;
        for (size_t mi = 0; mi < mats.size(); ++mi)
            if (hit[mi] && entries[mi].group >= 0)
                for (int f = 0; f < entries[mi].frames; ++f)
                    if (size_t(f) < mades[mi].stock.size() && mades[mi].stock[size_t(f)]) jobs.push_back({mi, f});
        std::vector<LayerImage> made(jobs.size());
        parallel(jobs.size(), [&](size_t i) {
            const Material& m = mats[jobs[i].mi];
            const Entry& e = entries[jobs[i].mi];
            RgbaImage img = stock_frame(m, jobs[i].frame, mades[jobs[i].mi].scale);
            if (texture_has_holes(m)) dilate(img.pixels.data(), img.width, img.height);
            made[i] = layer_image(e.group, e.layer + jobs[i].frame, img);
        });
        upload_layers(made);
        // the tinted frames over their originals (made again by retint())
        bool any = false;
        for (TintedFrame& tf : tinted) {
            if (!hit[tf.mi]) continue;
            tf.stock = stock_frame(mats[tf.mi], tf.frame, mades[tf.mi].scale);
            any = true;
        }
        if (any) {
            tint_stats.clear();
            for (const TintedFrame& tf : tinted) add_tint_stats(tf);
            tints_stale = true;
        }
        SDL_Log("hardware renderer: another palette, %zu layers again (%.1f ms)", jobs.size(), double(SDL_GetTicksNS() - t0) / 1e6);
        return true;
    }

    // A layer of a group as it is uploaded: the picture repeated across it, and its mipmaps (made
    // here for the layers that changed; GenerateMipmap goes over every layer of the array, and
    // that takes the graphics card about a tenth of a second for the menus').
    struct LayerImage {
        int group = 0, layer = 0;
        std::vector<std::vector<uint8_t>> levels;
    };
    LayerImage layer_image(int group, int layer, const RgbaImage& img) const {
        const Group& g = groups[size_t(group)];
        LayerImage out;
        out.group = group;
        out.layer = layer;
        out.levels.emplace_back(size_t(g.w) * size_t(g.h) * 4);
        tile(out.levels[0].data(), g, img.pixels.data(), img.width, img.height);
        for (int lw = g.w, lh = g.h; lw > 1 || lh > 1;) {
            const int nw = std::max(1, lw / 2), nh = std::max(1, lh / 2);
            const std::vector<uint8_t>& from = out.levels.back();
            std::vector<uint8_t> to(size_t(nw) * size_t(nh) * 4);
            for (int y = 0; y < nh; ++y)
                for (int x = 0; x < nw; ++x) {
                    const int x0 = std::min(lw - 1, x * 2), x1 = std::min(lw - 1, x * 2 + 1);
                    const int y0 = std::min(lh - 1, y * 2), y1 = std::min(lh - 1, y * 2 + 1);
                    for (int c = 0; c < 4; ++c) {
                        const auto at = [&](int px, int py) { return int(from[(size_t(py) * size_t(lw) + size_t(px)) * 4 + size_t(c)]); };
                        to[(size_t(y) * size_t(nw) + size_t(x)) * 4 + size_t(c)] = uint8_t((at(x0, y0) + at(x1, y0) + at(x0, y1) + at(x1, y1) + (c == 3 ? 0 : 2)) / 4);  // (a half-covered texel stays a hole, as GenerateMipmap has it)
                    }
                }
            out.levels.push_back(std::move(to));
            lw = nw;
            lh = nh;
        }
        return out;
    }
    // (neighbouring layers in one call)
    void upload_layers(std::vector<LayerImage>& images) {
        std::sort(images.begin(), images.end(), [](const LayerImage& a, const LayerImage& b) { return a.group != b.group ? a.group < b.group : a.layer < b.layer; });
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        std::vector<uint8_t> run;
        for (size_t i = 0; i < images.size();) {
            size_t e = i + 1;
            while (e < images.size() && images[e].group == images[i].group && images[e].layer == images[e - 1].layer + 1) ++e;
            const Group& g = groups[size_t(images[i].group)];
            glBindTexture(GL_TEXTURE_2D_ARRAY, g.tex);
            for (size_t l = 0; l < images[i].levels.size(); ++l) {
                run.clear();
                for (size_t k = i; k < e; ++k) run.insert(run.end(), images[k].levels[l].begin(), images[k].levels[l].end());
                gl::TexSubImage3D(GL_TEXTURE_2D_ARRAY, GLint(l), 0, 0, images[i].layer, std::max(1, g.w >> l), std::max(1, g.h >> l), GLsizei(e - i),
                                  GL_RGBA, GL_UNSIGNED_BYTE, run.data());
            }
            i = e;
        }
    }

    // A tinted frame's layers into its groups' average grey and original colour.
    void add_tint_stats(const TintedFrame& tf) {
        for (const auto& [group, img] : tf.layers) {
            if (group < 1) continue;
            TintStat& st = tint_stats[TintTable::at(tf.car, tf.scheme, group)];
            for (size_t i = 0; i + 3 < img.pixels.size() && i + 3 < tf.stock.pixels.size(); i += 4) {
                if (img.pixels[i + 3] < 128) continue;
                st.grey += (img.pixels[i] + img.pixels[i + 1] + img.pixels[i + 2]) / 3.0;
                st.r += tf.stock.pixels[i];
                st.g += tf.stock.pixels[i + 1];
                st.b += tf.stock.pixels[i + 2];
                st.n += 1;
            }
        }
    }

    void build_textures(const Track& t, uint64_t t0) {
        const auto& mats = lib->materials();
        // Each material goes into a layer of the smallest power-of-two size that holds it,
        // repeated across the layer (so that a mipmap's texels at the material's edge average
        // with its other side, as wrapping wants); the shader wraps u and v to the material.
        // Sizes in use beyond what the shader can sample from at once go into larger layers.
        // Replacements (TexturePack) come in at a whole multiple of the material's size (its
        // scale); the material's other frames, if any lack one, are scaled up to match.
        std::vector<std::vector<RgbaImage>> repl(mats.size());
        std::vector<int> scale(mats.size(), 1);
        // a car's materials (AUTO00 ..: tint layers) and their tint layers by frame
        const auto car_of = [&](size_t mi) {
            if (mi >= t.object_textures.size()) return -1;
            const std::string& o = t.object_textures[mi].object;
            return o.size() == 6 && o.compare(0, 5, "AUTO0") == 0 && o[5] >= '0' && o[5] < char('0' + kTintCars) ? o[5] - '0' : -1;
        };
        std::vector<std::vector<std::vector<std::pair<int, RgbaImage>>>> layers(mats.size());
        if (pack && !pack->empty()) {
            parallel(mats.size(), [&](size_t mi) {
                const Material& m = mats[mi];
                if (!texture_replaceable(m)) return;
                const uint64_t h = pack->find(texture_hash(*lib, m, palette), mi < t.object_textures.size() ? t.object_textures[mi].key : 0);
                mades[mi].hash = h;
                if (!h) return;
                const int frames = texture_frames(m);
                const bool car = car_of(mi) >= 0;
                std::vector<RgbaImage> imgs(static_cast<size_t>(frames));
                std::vector<std::vector<std::pair<int, RgbaImage>>> lay(static_cast<size_t>(frames));
                int s = 1;
                bool any = false, any_layers = false;
                for (int f = 0; f < frames; ++f) {
                    // (a frame without its own file: that of another frame showing the same picture)
                    int g = f;
                    for (int k = 0; k < frames && !pack->has_frame(h, g); ++k)
                        if (k != f && m.frame_pixels[size_t(k)] == m.frame_pixels[size_t(f)] && pack->has_frame(h, k)) g = k;
                    // (still none: a car's frame takes its paint scheme's first frame's file. The
                    // menus' copy of a car (MENU.DAT) shows other pictures in frames 1-3 / 5-7 than
                    // the tracks' copies, which texextract names the files after)
                    if (car && !pack->has_frame(h, g)) {
                        const int first = frames == 8 && f >= 4 ? 4 : 0;
                        if (pack->has_frame(h, first)) g = first;
                    }
                    if (car && pack->has_layers(h, g)) {
                        // tint layers: the stock picture for the others, the layers for the player
                        lay[size_t(f)] = pack->load_layers(h, g);
                        for (const auto& l : lay[size_t(f)]) s = std::max(s, std::clamp(int(std::lround(double(l.second.width) / m.width)), 1, 16));
                        any_layers = any_layers || !lay[size_t(f)].empty();
                        continue;
                    }
                    auto img = pack->load(h, g);
                    if (!img || img->width <= 0 || img->height <= 0) continue;
                    s = std::max(s, std::clamp(int(std::lround(double(img->width) / m.width)), 1, 16));
                    imgs[size_t(f)] = std::move(*img);
                    any = true;
                }
                if (!any && !any_layers) return;
                const bool holes = texture_has_holes(m);
                mades[mi].stock.assign(size_t(frames), 1);
                for (int f = 0; f < frames; ++f) {
                    RgbaImage& img = imgs[size_t(f)];
                    if (!img.pixels.empty()) mades[mi].stock[size_t(f)] = 0;
                    if (img.pixels.empty()) img = resample(material_rgba(*lib, m, f, palette), m.width * s, m.height * s);  // (nearest: whole multiples)
                    else img = resample(img, m.width * s, m.height * s);
                    if (!holes)
                        for (size_t i = 3; i < img.pixels.size(); i += 4) img.pixels[i] = 255;
                    for (auto& l : lay[size_t(f)]) l.second = resample(l.second, m.width * s, m.height * s);
                }
                repl[mi] = std::move(imgs);
                if (any_layers) layers[mi] = std::move(lay);
                scale[mi] = s;
            });
        }
        // the tinted frames, and each tint group's average grey and original colour
        for (size_t mi = 0; mi < mats.size(); ++mi) {
            if (layers[mi].empty()) continue;
            const Material& m = mats[mi];
            const int frames = texture_frames(m);
            const int s = scale[mi];
            for (int f = 0; f < frames; ++f) {
                auto& lay = layers[mi][size_t(f)];
                TintedFrame tf;
                tf.mi = mi;
                tf.frame = f;
                tf.car = car_of(mi);
                tf.scheme = frames == 8 && f >= 4 ? 1 : 0;
                tf.stock = stock_frame(m, f, s);
                tf.layers = std::move(lay);
                add_tint_stats(tf);
                tinted.push_back(std::move(tf));
            }
        }
        replaced = 0;
        for (const auto& r : repl) replaced += r.empty() ? 0 : 1;
        const auto pot = [](int v) { int p = 1; while (p < v) p <<= 1; return p; };
        std::vector<std::pair<int, int>> want(mats.size(), {0, 0});
        std::map<std::pair<int, int>, int> count;
        for (size_t mi = 0; mi < mats.size(); ++mi) {
            const Material& m = mats[mi];
            if (m.width <= 0 || m.height <= 0) continue;
            want[mi] = {pot(m.width * scale[mi]), pot(m.height * scale[mi])};
            count[want[mi]] += std::max(1, int(m.frame_pixels.size()));
        }
        std::map<std::pair<int, int>, std::pair<int, int>> into;  // size -> the layer size used
        for (const auto& c : count) into[c.first] = c.first;
        for (;;) {
            std::map<std::pair<int, int>, int> used;
            for (const auto& c : count) used[into[c.first]] += c.second;
            if (int(used.size()) <= kMaxGroups) break;
            // the two layer sizes whose layers together, in a size holding both, cost the
            // fewest extra bytes go into that size
            using Size = std::pair<int, int>;
            const auto bytes_of = [](const Size& s, int layers) { return int64_t(s.first) * s.second * layers; };
            Size from_a{0, 0}, from_b{0, 0}, to{0, 0};
            int64_t best = -1;
            for (auto a = used.begin(); a != used.end(); ++a)
                for (auto b = std::next(a); b != used.end(); ++b) {
                    const Size both{std::max(a->first.first, b->first.first), std::max(a->first.second, b->first.second)};
                    const int64_t extra = bytes_of(both, a->second + b->second) - bytes_of(a->first, a->second) - bytes_of(b->first, b->second);
                    if (best < 0 || extra < best) {
                        best = extra;
                        from_a = a->first;
                        from_b = b->first;
                        to = both;
                    }
                }
            for (auto& i : into)
                if (i.second == from_a || i.second == from_b) i.second = to;
        }
        std::map<std::pair<int, int>, int> group_of;
        // where every material goes (in order), then its pixels, on all CPU threads
        for (size_t mi = 0; mi < mats.size(); ++mi) {
            const Material& m = mats[mi];
            if (m.width <= 0 || m.height <= 0) continue;
            const std::pair<int, int> size = into[want[mi]];
            auto it = group_of.find(size);
            if (it == group_of.end()) {
                it = group_of.emplace(size, int(groups.size())).first;
                groups.push_back({0, size.first, size.second, 0});
            }
            Group& g = groups[size_t(it->second)];
            const int frames = std::max(1, int(m.frame_pixels.size()));
            entries[mi] = {it->second, g.layers, frames, float(g.w) / float(scale[mi]), float(g.h) / float(scale[mi])};
            g.layers += frames;
            if (!layers[mi].empty()) {
                entries[mi].tint_layer = g.layers;
                g.layers += frames;
            }
        }
        std::vector<std::vector<uint8_t>> pixels(groups.size());  // per group, all layers
        for (size_t gi = 0; gi < groups.size(); ++gi)
            pixels[gi].resize(size_t(groups[gi].w) * size_t(groups[gi].h) * size_t(groups[gi].layers) * 4);
        const auto make = [&](size_t mi) {
            const Material& m = mats[mi];
            const Entry& e = entries[mi];
            if (e.group < 0) return;
            const Group& g = groups[size_t(e.group)];
            const bool holes = m.type >= 3 && m.type <= 7;
            const bool translucent = (m.type >> 1) == 7;
            const size_t layer_bytes = size_t(g.w) * size_t(g.h) * 4;
            const int mw = m.width * scale[mi], mh = m.height * scale[mi];
            std::vector<uint8_t> one(size_t(mw) * size_t(mh) * 4);
            Made& md = mades[mi];
            md.scale = scale[mi];
            if (md.stock.empty()) md.stock.assign(size_t(e.frames), 1);
            for (int f = 0; f < e.frames; ++f)
                for (int v = 0; v < m.height; ++v)
                    for (int u = 0; u < m.width; ++u) {
                        const uint8_t idx = lib->texel(m, u, v, f);
                        md.uses[idx >> 6] |= uint64_t(1) << (idx & 63);
                    }
            for (int f = 0; f < e.frames; ++f) {
                if (!repl[mi].empty()) {
                    one = repl[mi][size_t(f)].pixels;
                } else {
                    for (int v = 0; v < m.height; ++v)
                        for (int u = 0; u < m.width; ++u) {
                            const uint8_t idx = lib->texel(m, u, v, f);
                            uint8_t* o = one.data() + (size_t(v) * size_t(m.width) + size_t(u)) * 4;
                            o[0] = palette[idx].r;
                            o[1] = palette[idx].g;
                            o[2] = palette[idx].b;
                            o[3] = translucent ? idx : holes && idx == 0 ? 0 : 255;
                        }
                }
                if (holes) dilate(one.data(), mw, mh);
                tile(pixels[size_t(e.group)].data() + size_t(e.layer + f) * layer_bytes, g, one.data(), mw, mh);
            }
        };
        parallel(mats.size(), make);
        // the tinted frames, in the colours wanted
        parallel(tinted.size(), [&](size_t i) {
            const TintedFrame& tf = tinted[i];
            const Entry& e = entries[tf.mi];
            const Group& g = groups[size_t(e.group)];
            const RgbaImage img = compose(tf);
            tile(pixels[size_t(e.group)].data() + size_t(e.tint_layer + tf.frame) * size_t(g.w) * size_t(g.h) * 4, g, img.pixels.data(), img.width, img.height);
        });
        tints_made = tints;
        tints_stale = false;
        const uint64_t t1 = SDL_GetTicksNS();
        for (size_t gi = 0; gi < groups.size(); ++gi) {
            Group& g = groups[gi];
            glGenTextures(1, &g.tex);
            glBindTexture(GL_TEXTURE_2D_ARRAY, g.tex);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            gl::TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, g.w, g.h, g.layers, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels[gi].data());
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            gl::GenerateMipmap(GL_TEXTURE_2D_ARRAY);
        }
        mip_filter = false;
        size_t layers_total = 0;
        for (const Group& g : groups) layers_total += size_t(g.layers);
        size_t bytes = 0;
        for (const Group& g : groups) bytes += size_t(g.w) * size_t(g.h) * size_t(g.layers) * 4;
        glFinish();
        const uint64_t t2 = SDL_GetTicksNS();
        SDL_Log("hardware renderer: %zu materials (%zu replaced, %zu frames tinted) in %zu texture arrays, %zu layers, %zu MB (%.0f ms to make, %.0f ms to upload)",
                mats.size(), replaced, tinted.size(), groups.size(), layers_total, bytes >> 20, double(t1 - t0) / 1e6, double(t2 - t1) / 1e6);
    }

    // The picture (mw x mh) repeated across a layer of the group, a row of it at a time.
    static void tile(uint8_t* out, const Group& g, const uint8_t* src, int mw, int mh) {
        const size_t row = size_t(mw) * 4;
        for (int y = 0; y < g.h; ++y) {
            uint8_t* const dst = out + size_t(y) * size_t(g.w) * 4;
            const uint8_t* const s = src + size_t(y % mh) * row;
            for (int x = 0; x < g.w; x += mw) std::memcpy(dst + size_t(x) * 4, s, std::min(row, size_t(g.w - x) * 4));
        }
    }

    // A tinted frame in the colours wanted: the original, with each layer's texels over it
    // (tint layers in their group's colour, or the original's colour there if none is set).
    RgbaImage compose(const TintedFrame& tf) const {
        RgbaImage out = tf.stock;
        const bool holes = texture_has_holes(lib->materials()[tf.mi]);
        for (const auto& [group, img] : tf.layers) {
            Rgb8 c{};
            double mean = 128;
            if (group >= 1) {
                const auto st = tint_stats.find(TintTable::at(tf.car, tf.scheme, group));
                if (st != tint_stats.end() && st->second.n > 0) {
                    mean = st->second.grey / st->second.n;
                    c = {uint8_t(std::lround(st->second.r / st->second.n)), uint8_t(std::lround(st->second.g / st->second.n)),
                         uint8_t(std::lround(st->second.b / st->second.n))};
                }
                if (auto want = tints.get(tf.car, tf.scheme, group)) c = *want;
            }
            for (size_t i = 0; i + 3 < img.pixels.size() && i + 3 < out.pixels.size(); i += 4) {
                const uint8_t a = img.pixels[i + 3];
                if (a < 128) continue;
                if (group >= 1) {
                    const Rgb8 t = tint_texel((img.pixels[i] + img.pixels[i + 1] + img.pixels[i + 2]) / 3, mean, c);
                    out.pixels[i] = t.r;
                    out.pixels[i + 1] = t.g;
                    out.pixels[i + 2] = t.b;
                } else {
                    std::memcpy(&out.pixels[i], &img.pixels[i], 3);
                }
                out.pixels[i + 3] = holes ? a : 255;
            }
        }
        if (holes) dilate(out.pixels.data(), out.width, out.height);
        return out;
    }

    // The tinted frames again in the colours now wanted (the menu's paint, live).
    void retint() {
        if ((tints == tints_made && !tints_stale) || tinted.empty()) return;
        tints_made = tints;
        tints_stale = false;
        std::vector<LayerImage> made(tinted.size());
        parallel(tinted.size(), [&](size_t i) {
            const TintedFrame& tf = tinted[i];
            const Entry& e = entries[tf.mi];
            made[i] = layer_image(e.group, e.tint_layer + tf.frame, compose(tf));
        });
        upload_layers(made);
    }

    // fn(0 .. n - 1) on all CPU threads
    template <class Fn>
    static void parallel(size_t n, const Fn& fn) {
        const unsigned k = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
        std::atomic<size_t> next{0};
        std::vector<std::thread> workers;
        for (unsigned i = 0; i < k; ++i)
            workers.emplace_back([&]() {
                for (size_t j; (j = next.fetch_add(1)) < n;) fn(j);
            });
        for (std::thread& worker : workers) worker.join();
    }

    // Texels that are holes get the colour of the texels beside them (a few passes), so that a
    // filtered or reduced texture does not darken towards its holes.
    static void dilate(uint8_t* px, int w, int h) {
        const size_t n = size_t(w) * size_t(h);
        std::vector<uint8_t> known(n), next_known(n);
        for (size_t i = 0; i < n; ++i) known[i] = px[i * 4 + 3] != 0;
        for (int pass = 0; pass < 4; ++pass) {
            next_known = known;
            bool any = false;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const size_t i = size_t(y) * size_t(w) + size_t(x);
                    if (known[i]) continue;
                    int r = 0, g = 0, b = 0, k = 0;
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx) {
                            const size_t j = size_t((y + dy + h) % h) * size_t(w) + size_t((x + dx + w) % w);
                            if (!known[j]) continue;
                            r += px[j * 4 + 0];
                            g += px[j * 4 + 1];
                            b += px[j * 4 + 2];
                            ++k;
                        }
                    if (!k) continue;
                    px[i * 4 + 0] = uint8_t(r / k);
                    px[i * 4 + 1] = uint8_t(g / k);
                    px[i * 4 + 2] = uint8_t(b / k);
                    next_known[i] = 1;
                    any = true;
                }
            known.swap(next_known);
            if (!any) break;
        }
    }

    // The arrays' filters for FILTER, ANISO and MIPMAPS.
    void set_sampling(bool mips) {
        const int filter = std::clamp(quality.filter, 0, 2);
        const int aniso = std::clamp(quality.aniso, 0, 4);
        if (mips == mip_filter && filter == set_filter && aniso == set_aniso) return;
        mip_filter = mips;
        set_filter = filter;
        set_aniso = aniso;
        const GLint mag = filter ? GL_LINEAR : GL_NEAREST;
        const GLint min = !mips ? mag : filter == 0 ? GL_NEAREST_MIPMAP_NEAREST : filter == 1 ? GL_LINEAR_MIPMAP_NEAREST : GL_LINEAR_MIPMAP_LINEAR;
        const float a = std::min(max_aniso, aniso ? float(1 << aniso) : 1.0f);
        for (const Group& g : groups) {
            glBindTexture(GL_TEXTURE_2D_ARRAY, g.tex);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, mag);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, min);
            if (max_aniso > 1.0f) glTexParameterf(GL_TEXTURE_2D_ARRAY, 0x84FE /* GL_TEXTURE_MAX_ANISOTROPY */, a);
        }
    }

    // the track's sky panorama: its palette indices, and in full colour (a replacement, or the
    // panorama in the track's palette) for filtering
    bool pano_pack_changed = false;
    bool pano_replaced = false;
    void ensure_panorama(const Track& t) {
        const PcxImage* bck = t.background ? &*t.background : nullptr;
        if (bck == pano_of && (pano_tex || !bck) && !pano_pack_changed) return;
        pano_pack_changed = false;
        if (pano_tex) glDeleteTextures(1, &pano_tex);
        if (pano_rgb_tex) glDeleteTextures(1, &pano_rgb_tex);
        pano_tex = pano_rgb_tex = 0;
        pano_of = bck;
        if (!bck || bck->width <= 0 || bck->height <= 0) return;
        pano_tex = make_texture_2d(GL_R8, bck->width, bck->height, GL_RED, GL_UNSIGNED_BYTE, bck->pixels.data());
        std::optional<RgbaImage> img;
        if (pack && !pack->empty())
            if (const uint64_t hash = texture_hash(*bck, t.palette); pack->has(hash)) img = pack->load(hash);
        pano_replaced = img.has_value();
        if (pano_replaced) SDL_Log("hardware renderer: sky replaced (%dx%d)", img->width, img->height);
        else img = panorama_rgba(*bck, t.palette);
        pano_rgb_tex = make_texture_2d(GL_RGBA8, img->width, img->height, GL_RGBA, GL_UNSIGNED_BYTE, img->pixels.data());
        glBindTexture(GL_TEXTURE_2D, pano_rgb_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        pano_filter = -1;
    }
    int pano_filter = -1;  // what the full-colour panorama's filter is set to

    // The sky's uniforms (for the program in use, by its locations).
    void sky_uniforms(const SceneFrame& f, const SkyLoc& s_) {
        const GLint s_sky = s_.sky, s_has_pano = s_.has_pano, s_fill = s_.fill, s_wide = s_.wide, s_a = s_.a, s_b = s_.b, s_rot = s_.rot;
        const Camera& cam = *f.cam;
        gl::Uniform1i(s_sky, f.sky);
        const PcxImage* bck = f.track->background ? &*f.track->background : nullptr;
        gl::Uniform1i(s_has_pano, pano_tex ? 1 : 0);
        // (the panorama by its palette indices, exactly as the software renderer, unless it is
        // replaced or FILTER filters it; the replacement as FILTER says)
        const bool linear = quality.filter > 0;
        gl::Uniform1i(s_.has_rgb, pano_rgb_tex && (pano_replaced || linear) ? 1 : 0);
        if (pano_rgb_tex && pano_filter != int(linear)) {
            pano_filter = int(linear);
            gl::ActiveTexture(GL_TEXTURE2);  // (its unit: the others stay as they are)
            glBindTexture(GL_TEXTURE_2D, pano_rgb_tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR : GL_NEAREST);
            gl::ActiveTexture(GL_TEXTURE0);
        }
        if (pano_tex && bck) {
            const float scale = float(f.height) / 200.0f;
            const float horizon = (cam.center_y + cam.focal * std::sin(cam.pitch * kAngle)) * scale;
            const float top = horizon - 234.0f * scale;
            float s2 = std::sin(cam.roll * kAngle), c2 = std::cos(cam.roll * kAngle);
            if (!f.sky_tilt || s2 == 0.0f) {
                s2 = 0.0f;
                c2 = 1.0f;
            }
            const float cx = float(f.width) * 0.5f, cy = cam.center_y * scale;
            float x_offset;
            if (cam.fine_sky) {
                const float yaw = std::fmod(std::fmod(cam.yaw, 2048.0f) + 2048.0f, 2048.0f);
                x_offset = std::fmod((2047.0f - yaw) * 0.5f + 512.0f, 512.0f);
            } else {
                const int yaw = int(std::lround(cam.yaw)) & 0x7ff;
                x_offset = float(((0x7ff - yaw) >> 1) & 0x1ff);
            }
            const float across = f.wide ? 1.0f / f.unit_x : 320.0f / float(f.width);
            const float down = f.wide ? 1.0f / scale : across;
            const float mid = f.wide ? 160.0f - cx * across : 0.0f;
            gl::Uniform1i(s_fill, bck->pixels[size_t(bck->height - 1) * size_t(bck->width)]);
            gl::Uniform1i(s_wide, f.wide ? 1 : 0);
            gl::Uniform4f(s_a, x_offset, mid, cx, cy);
            gl::Uniform4f(s_b, across, down, scale, top);
            gl::Uniform2f(s_rot, s2, c2);
        }
    }

    void draw_sky(const SceneFrame& f) {
        if (f.backdrop && backdrop_prog) {
            // a menu's backdrop instead of the sky
            if (f.backdrop != backdrop_of) {
                if (backdrop_tex) glDeleteTextures(1, &backdrop_tex);
                backdrop_of = f.backdrop;
                const RgbaImage img = panorama_rgba(*f.backdrop, f.backdrop->palette());
                backdrop_tex = make_texture_2d(GL_RGBA8, img.width, img.height, GL_RGBA, GL_UNSIGNED_BYTE, img.pixels.data());
            }
            gl::UseProgram(backdrop_prog);
            gl::Uniform2f(u_backdrop_size, float(f.width), float(f.height));
            gl::ActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, backdrop_tex);
            gl::BindVertexArray(sky_vao);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            return;
        }
        gl::UseProgram(sky_prog);
        gl::ActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, palette_tex);
        gl::ActiveTexture(GL_TEXTURE3);
        glBindTexture(GL_TEXTURE_2D, pano_tex);
        gl::ActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, pano_rgb_tex);
        gl::ActiveTexture(GL_TEXTURE0);
        sky_uniforms(f, sky_loc);
        gl::BindVertexArray(sky_vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    void add_tri(const detail::Tri& t, const detail::Fill& fl, const std::array<float, 9>* normals) {
        Vertex base{};
        int16_t group = -1, layer = 0;
        const int mi = fl.mat && lib ? int(fl.mat - lib->materials().data()) : -1;
        if (mi >= 0 && size_t(mi) < entries.size() && entries[size_t(mi)].group >= 0) {
            const Entry& e = entries[size_t(mi)];
            group = int16_t(e.group);
            layer = int16_t((fl.paint && e.tint_layer >= 0 ? e.tint_layer : e.layer) + ((fl.frame % e.frames) + e.frames) % e.frames);
        }
        int mode = fl.mode;
        int16_t flags = 0;
        if (fl.clamp_uv) flags |= kClampUv;
        if (fl.seal_behind) flags |= kSealBehind;
        flags |= int16_t((fl.reflect & 3) << kReflectShift);
        if (fl.use_texels && group >= 0) flags |= kTexels;
        if (group < 0 && (mode == int(detail::FillMode::Textured) || mode == int(detail::FillMode::Transparent) ||
                          mode == int(detail::FillMode::Translucent))) {
            if (mode == int(detail::FillMode::Translucent)) return;
            mode = int(detail::FillMode::Flat);
        }
        base.group = std::max<int16_t>(group, 0);
        base.layer = layer;
        base.mode = int16_t(mode);
        base.flags = flags;
        base.tw = float(std::max(1, fl.mat ? fl.mat->width : 1));
        base.th = float(std::max(1, fl.mat ? fl.mat->height : 1));
        base.bias = fl.depth_bias;
        base.flat = float(fl.flat);
        base.lw = group >= 0 ? entries[size_t(mi)].lw : 1.0f;
        base.lh = group >= 0 ? entries[size_t(mi)].lh : 1.0f;
        base.x0 = float(t.x0);
        base.y0 = float(t.y0);
        base.x1 = float(t.x1);
        base.y1 = float(t.y1);
        // the edges moved out (sealing): the corners of the larger triangle, in the weights of
        // the triangle's own (an edge i moved out to weight e[i] < 0)
        float e[3] = {0, 0, 0};
        const detail::Scr& a = t.a;
        const detail::Scr& b = t.b;
        const detail::Scr& c = t.c;
        if (fl.edge_slack > 0) {
            const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
            detail::tri_edge_slack(t, fl.edge_slack, area, e);
        }
        const float ws[3][3] = {{1 - e[1] - e[2], e[1], e[2]}, {e[0], 1 - e[0] - e[2], e[2]}, {e[0], e[1], 1 - e[0] - e[1]}};
        for (const auto& wt : ws) {
            Vertex v = base;
            v.x = wt[0] * a.x + wt[1] * b.x + wt[2] * c.x;
            v.y = wt[0] * a.y + wt[1] * b.y + wt[2] * c.y;
            v.iz = wt[0] * a.iz + wt[1] * b.iz + wt[2] * c.iz;
            v.uz = wt[0] * a.uz + wt[1] * b.uz + wt[2] * c.uz;
            v.vz = wt[0] * a.vz + wt[1] * b.vz + wt[2] * c.vz;
            v.w0 = wt[0];
            v.w1 = wt[1];
            v.w2 = wt[2];
            if (normals) {
                const auto& n = *normals;
                v.nxz = wt[0] * n[0] * a.iz + wt[1] * n[3] * b.iz + wt[2] * n[6] * c.iz;
                v.nyz = wt[0] * n[1] * a.iz + wt[1] * n[4] * b.iz + wt[2] * n[7] * c.iz;
                v.nzz = wt[0] * n[2] * a.iz + wt[1] * n[5] * b.iz + wt[2] * n[8] * c.iz;
            }
            verts.push_back(v);
        }
    }
};

GlScene::GlScene() : d_(std::make_unique<Impl>()) {}
GlScene::~GlScene() = default;

bool GlScene::init() {
    Impl& d = *d_;
    const std::string version = "#version 330 core\n";
    d.scene_prog = gl::make_program("scene", kSceneVs, (version + kSkyFunc + kSceneFs).c_str());
    d.sky_prog = gl::make_program("sky", kSkyVs, (version + kSkyFunc + kSkyFs).c_str());
    d.backdrop_prog = gl::make_program("backdrop", kSkyVs, kBackdropFs);
    if (d.backdrop_prog) {
        gl::UseProgram(d.backdrop_prog);
        gl::Uniform1i(gl::GetUniformLocation(d.backdrop_prog, "u_backdrop"), 0);
        d.u_backdrop_size = gl::GetUniformLocation(d.backdrop_prog, "u_size");
    }
    if (!d.scene_prog || !d.sky_prog) return false;
    gl::UseProgram(d.scene_prog);
    d.u_size = gl::GetUniformLocation(d.scene_prog, "u_size");
    d.u_darken_mul = gl::GetUniformLocation(d.scene_prog, "u_darken_mul");
    d.u_darken_add = gl::GetUniformLocation(d.scene_prog, "u_darken_add");
    d.u_fade = gl::GetUniformLocation(d.scene_prog, "u_fade");
    d.u_true_depth = gl::GetUniformLocation(d.scene_prog, "u_true_depth");
    d.u_bias_add = gl::GetUniformLocation(d.scene_prog, "u_bias_add");
    d.u_grad_scale = gl::GetUniformLocation(d.scene_prog, "u_grad_scale");
    d.u_linear = gl::GetUniformLocation(d.scene_prog, "u_linear");
    d.u_fog = gl::GetUniformLocation(d.scene_prog, "u_fog");
    d.u_a2c = gl::GetUniformLocation(d.scene_prog, "u_a2c");
    d.u_refl = gl::GetUniformLocation(d.scene_prog, "u_refl");
    d.u_refl_soft = gl::GetUniformLocation(d.scene_prog, "u_refl_soft");
    d.u_refl_amount = gl::GetUniformLocation(d.scene_prog, "u_refl_amount");
    d.u_proj = gl::GetUniformLocation(d.scene_prog, "u_proj");
    d.u_cam_to_world = gl::GetUniformLocation(d.scene_prog, "u_cam_to_world");
    d.u_face = gl::GetUniformLocation(d.scene_prog, "u_face");
    d.u_sun = gl::GetUniformLocation(d.scene_prog, "u_sun");
    d.u_spec = gl::GetUniformLocation(d.scene_prog, "u_spec");
    gl::Uniform1i(gl::GetUniformLocation(d.scene_prog, "u_cube"), kCubeUnit);
    d.scene_sky_loc.find(d.scene_prog);
    gl::Uniform1i(gl::GetUniformLocation(d.scene_prog, "u_pano"), 3);
    gl::Uniform1i(gl::GetUniformLocation(d.scene_prog, "u_palette"), 0);
    gl::Uniform1i(gl::GetUniformLocation(d.scene_prog, "u_shade"), 1);
    for (int g = 0; g < kMaxGroups; ++g) {
        const std::string name = "u_tex" + std::to_string(g);
        gl::Uniform1i(gl::GetUniformLocation(d.scene_prog, name.c_str()), kFirstGroupUnit + g);
    }
    gl::UseProgram(d.sky_prog);
    gl::Uniform1i(gl::GetUniformLocation(d.sky_prog, "u_palette"), 0);
    gl::Uniform1i(gl::GetUniformLocation(d.sky_prog, "u_pano"), 3);
    d.sky_loc.find(d.sky_prog);
    {
        GLfloat a = 1.0f;
        glGetFloatv(0x84FF /* GL_MAX_TEXTURE_MAX_ANISOTROPY */, &a);
        if (glGetError() == GL_NO_ERROR) d.max_aniso = std::max(1.0f, a);
        GLint s = 1;
        glGetIntegerv(0x8D57 /* GL_MAX_SAMPLES */, &s);
        if (glGetError() == GL_NO_ERROR) d.max_samples = std::max(1, s);
    }

    gl::GenVertexArrays(1, &d.sky_vao);
    gl::GenVertexArrays(1, &d.vao);
    gl::GenBuffers(1, &d.vbo);
    gl::BindVertexArray(d.vao);
    gl::BindBuffer(GL_ARRAY_BUFFER, d.vbo);
    const auto at = [](size_t o) { return reinterpret_cast<const void*>(o); };
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), at(offsetof(Vertex, x)));
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), at(offsetof(Vertex, iz)));
    gl::EnableVertexAttribArray(2);
    gl::VertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), at(offsetof(Vertex, w0)));
    gl::EnableVertexAttribArray(3);
    gl::VertexAttribIPointer(3, 4, GL_SHORT, sizeof(Vertex), at(offsetof(Vertex, group)));
    gl::EnableVertexAttribArray(4);
    gl::VertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex), at(offsetof(Vertex, tw)));
    gl::EnableVertexAttribArray(5);
    gl::VertexAttribPointer(5, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), at(offsetof(Vertex, lw)));
    gl::EnableVertexAttribArray(6);
    gl::VertexAttribPointer(6, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex), at(offsetof(Vertex, x0)));
    gl::EnableVertexAttribArray(7);
    gl::VertexAttribPointer(7, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), at(offsetof(Vertex, nxz)));
    gl::BindVertexArray(0);
    return glGetError() == GL_NO_ERROR;
}

void GlScene::prepare(const Track& track) {
    d_->ensure_textures(track);
    d_->ensure_panorama(track);
}

void GlScene::set_tints(const TintTable& tints) { d_->tints = tints; }

void GlScene::set_cube_face(int face) {
    d_->cube_face = face >= 0 && face < 6 ? face : -1;
    if (d_->cube_face >= 0) d_->cube_drawn[d_->cube_face] = true;
}

GLuint GlScene::cube_texture() const { return d_->cube_tex; }

void GlScene::set_sun(float x, float y, float z, float strength) {
    const float len = std::max(1e-6f, std::sqrt(x * x + y * y + z * z));
    d_->sun[0] = x / len;
    d_->sun[1] = y / len;
    d_->sun[2] = z / len;
    d_->sun_strength = strength;
}

bool GlScene::read_cube_face(int face, std::vector<uint8_t>& rgba, int& w, int& h) {
    Impl& d = *d_;
    if (!d.cube_tex || face < 0 || face >= 6) return false;
    std::vector<uint8_t> all(size_t(d.cube_w) * size_t(d.cube_h) * 6 * 4);
    glBindTexture(GL_TEXTURE_2D_ARRAY, d.cube_tex);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, GL_UNSIGNED_BYTE, all.data());
    w = d.cube_w;
    h = d.cube_h;
    const size_t n = size_t(w) * size_t(h) * 4;
    rgba.assign(all.begin() + ptrdiff_t(n * size_t(face)), all.begin() + ptrdiff_t(n * size_t(face + 1)));
    return true;
}

void GlScene::set_textures(std::shared_ptr<const TexturePack> pack) {
    if (pack == d_->pack) return;
    d_->pack = std::move(pack);
    d_->pack_changed = d_->pano_pack_changed = true;
    d_->studio_of = nullptr;
}

void GlScene::set_quality(const Quality& q) { d_->quality = q; }

GLuint GlScene::texture() const { return d_->drawn ? d_->color : 0; }
int GlScene::width() const { return d_->w; }
int GlScene::height() const { return d_->h; }

void GlScene::draw_scene(const SceneFrame& f) {
    Impl& d = *d_;
    const int ns = d.quality.msaa > 0 ? 1 << std::clamp(d.quality.msaa, 1, 3) : 0;
    const bool cube = d.cube_face >= 0;  // (a face of the reflections' cube: set_cube_face)
    if (!f.track || !f.cam || f.width <= 0 || f.height <= 0) return;
    if (cube ? !d.ensure_cube(f.width, f.height) : !d.ensure_target(f.width, f.height, ns)) return;
    const int samples = cube ? 0 : d.samples;
    const Palette backdrop_pal = f.backdrop ? f.backdrop->palette() : Palette{};
    d.ensure_textures(*f.track, f.backdrop ? &backdrop_pal : nullptr);
    d.ensure_panorama(*f.track);
    d.retint();
    d.set_sampling(f.mipmaps);
    if (!cube && f.backdrop && d.quality.reflections > 0) d.make_studio(*f.backdrop);
    else if (!f.backdrop) d.studio_of = nullptr;  // (a race: its cube is drawn again)

    // the vertices of every batch, one after another
    d.verts.clear();
    std::vector<std::pair<size_t, size_t>> ranges;  // first vertex, count, per batch
    struct PartRun {
        size_t first, count;
        uint8_t part;
    };
    std::vector<std::vector<PartRun>> part_runs(f.batches.size());  // (cars) the vertices of each part
    for (size_t bi = 0; bi < f.batches.size(); ++bi) {
        const SceneBatch& b = f.batches[bi];
        const size_t first = d.verts.size();
        for (size_t i = 0; i < b.tri_count; ++i) {
            const detail::Fill& fl = b.fills[b.tris[i].fill];
            const size_t at = d.verts.size();
            d.add_tri(b.tris[i], fl, b.normals ? &b.normals[i] : nullptr);
            if (b.kind != SceneBatch::Painter || d.verts.size() == at) continue;
            auto& runs = part_runs[bi];
            if (runs.empty() || runs.back().part != fl.part) runs.push_back({at, 0, fl.part});
            runs.back().count += d.verts.size() - at;
        }
        ranges.emplace_back(first, d.verts.size() - first);
    }

    if (cube) {
        gl::BindFramebuffer(GL_FRAMEBUFFER, d.cube_fbo);
        gl::FramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, d.cube_tex, 0, d.cube_face);
    } else {
        gl::BindFramebuffer(GL_FRAMEBUFFER, samples ? d.ms_fbo : d.fbo);
    }
    glViewport(0, 0, f.width, f.height);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glStencilMask(0xff);
    glClearDepth(0.0);
    glClearStencil(0);
    glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    d.draw_sky(f);

    gl::UseProgram(d.scene_prog);
    gl::Uniform2f(d.u_size, float(f.width), float(f.height));
    gl::Uniform3f(d.u_darken_mul, d.darken_mul[0], d.darken_mul[1], d.darken_mul[2]);
    gl::Uniform3f(d.u_darken_add, d.darken_add[0], d.darken_add[1], d.darken_add[2]);
    gl::Uniform4f(d.u_fade, f.fade ? 1.0f : 0.0f, f.fade_iz, f.fade_start, f.fade_range);
    gl::Uniform1i(d.u_true_depth, 0);
    // the software filler's level: from 1 / sharpness texels a pixel; GL's nearest level
    // is rounded, the filler's rounded down (filtered: the levels as GL picks them)
    const bool linear = d.quality.filter > 0;
    gl::Uniform1f(d.u_grad_scale, linear ? 1.0f : std::exp2(std::log2(std::max(0.01f, f.mip_sharpness)) - 0.5f));
    gl::Uniform1i(d.u_linear, linear ? 1 : 0);
    gl::Uniform1i(d.u_fog, d.quality.fog ? 1 : 0);
    gl::Uniform1i(d.u_a2c, samples ? 1 : 0);
    {
        // the cars' reflections (not in the cube's own faces) and highlights
        const bool refl = !cube && d.quality.reflections > 0 && d.cube_tex && d.cube_drawn[5];
        gl::Uniform1i(d.u_refl, refl ? 1 : 0);
        gl::Uniform1f(d.u_spec, refl && d.quality.specular ? 1.6f * d.sun_strength : 0.0f);
        if (refl) {
            const Camera& cam = *f.cam;
            const float scale = float(f.height) / 200.0f;
            gl::Uniform4f(d.u_proj, float(f.width) * 0.5f, cam.center_y * scale, cam.focal * f.unit_x, cam.focal * scale);
            const Mat3 view = view_matrix(cam);
            gl::UniformMatrix3fv(d.u_cam_to_world, 1, GL_FALSE, &view.m[0][0]);  // (read as columns: the transpose)
            float faces[6 * 9];
            for (int i = 0; i < 6; ++i) {
                const Mat3 fv = view_matrix(cube_face_camera(0, 0, 0, i, 1.0f));
                std::memcpy(faces + i * 9, &fv.m[0][0], sizeof(float) * 9);
            }
            gl::UniformMatrix3fv(d.u_face, 6, GL_TRUE, faces);
            gl::Uniform3f(d.u_refl_amount, 0.09f, 0.4f, 0.03f);
            gl::Uniform1f(d.u_refl_soft, f.backdrop && d.cube_w == Impl::kStudioFaceW ? 0.0f : 1.0f);
            gl::Uniform3f(d.u_sun, d.sun[0], d.sun[1], d.sun[2]);
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kCubeUnit));
            glBindTexture(GL_TEXTURE_2D_ARRAY, d.cube_tex);
            gl::ActiveTexture(GL_TEXTURE0);
        }
    }
    d.sky_uniforms(f, d.scene_sky_loc);
    gl::ActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, d.pano_tex);
    gl::ActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, d.pano_rgb_tex);
    gl::ActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, d.palette_tex);
    gl::ActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, d.shade_tex);
    for (int g = 0; g < kMaxGroups; ++g) {
        gl::ActiveTexture(GLenum(GL_TEXTURE0 + kFirstGroupUnit + g));
        glBindTexture(GL_TEXTURE_2D_ARRAY, size_t(g) < d.groups.size() ? d.groups[size_t(g)].tex : 0);
    }
    gl::ActiveTexture(GL_TEXTURE0);
    gl::BindVertexArray(d.vao);
    gl::BindBuffer(GL_ARRAY_BUFFER, d.vbo);
    gl::BufferData(GL_ARRAY_BUFFER, GLsizeiptr(d.verts.size() * sizeof(Vertex)), d.verts.data(), GL_STREAM_DRAW);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_SRC1_COLOR);
    if (samples) glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    // consecutive Normal batches in one draw
    for (size_t bi = 0; bi < f.batches.size();) {
        const SceneBatch::Kind kind = f.batches[bi].kind;
        const size_t first = ranges[bi].first;
        size_t count = ranges[bi].second;
        size_t next = bi + 1;
        if (kind == SceneBatch::Normal)
            while (next < f.batches.size() && f.batches[next].kind == SceneBatch::Normal) count += ranges[next++].second;
        bi = next;
        if (!count) continue;
        const auto draw = [&]() { glDrawArrays(GL_TRIANGLES, GLint(first), GLsizei(count)); };
        switch (kind) {
        case SceneBatch::Normal:
            glDepthMask(GL_TRUE);
            draw();
            break;
        case SceneBatch::Painter: {
            // A car, part by part as the software renderer draws it (Renderer::set_car_slack):
            // a part's faces in their order over each other; over the car's earlier parts by
            // depth with the slack, or whatever the depth where either is a wheel; over the
            // rest of the scene by depth. The stencil holds 0x80 for the car's pixels, 0x40
            // for a wheel's, 0x01 for the part being drawn; the part's depths are written
            // last (the last face's, as the filler leaves them).
            glEnable(GL_STENCIL_TEST);
            glClearStencil(0);
            glStencilMask(0xff);
            glClear(GL_STENCIL_BUFFER_BIT);
            for (const PartRun& r : part_runs[bi - 1]) {
                const bool wheel = (r.part & 32) != 0;
                const bool card = (r.part & 16) != 0;  // (stencil 0x20: a card's pixel)
                const auto part_draw = [&]() { glDrawArrays(GL_TRIANGLES, GLint(r.first), GLsizei(r.count)); };
                glDepthMask(GL_FALSE);
                glStencilMask(0x01);
                glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
                // over the car's wheels, or anywhere on the car for a wheel: always
                glDepthFunc(GL_ALWAYS);
                glStencilFunc(GL_EQUAL, wheel ? 0x81 : 0xc1, wheel ? 0x80 : 0xc0);
                part_draw();
                // over its other parts: by depth, as if car_slack nearer (a card, or over one:
                // by depth alone)
                glDepthFunc(GL_GEQUAL);
                if (!wheel && card) {
                    glStencilFunc(GL_EQUAL, 0x81, 0xc0);
                    part_draw();
                } else if (!wheel) {
                    glStencilFunc(GL_EQUAL, 0xa1, 0xe0);
                    part_draw();
                    glStencilFunc(GL_EQUAL, 0x81, 0xe0);
                    gl::Uniform1f(d.u_bias_add, f.car_slack);
                    part_draw();
                    gl::Uniform1f(d.u_bias_add, 0.0f);
                }
                // over the rest of the scene: by depth
                glStencilFunc(GL_EQUAL, 0x01, 0x80);
                part_draw();
                // the part's depths where it was drawn, and those pixels the car's
                glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
                glDepthMask(GL_TRUE);
                glDepthFunc(GL_ALWAYS);
                glStencilMask(0xe1);
                glStencilFunc(GL_NOTEQUAL, 0x80 | (wheel ? 0x40 : 0) | (card ? 0x20 : 0), 0x01);  // (bit 0 set; written with it clear)
                part_draw();
                glDepthFunc(GL_GEQUAL);
                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            }
            glStencilMask(0xff);
            glClear(GL_STENCIL_BUFFER_BIT);
            glDisable(GL_STENCIL_TEST);
            glDepthMask(GL_TRUE);
            break;
        }
        case SceneBatch::BiasTest:
            // drawn where the biased depth passes (marked in the stencil), then the real depth
            // written there
            glEnable(GL_STENCIL_TEST);
            glStencilFunc(GL_ALWAYS, 1, 0xff);
            glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
            glDepthMask(GL_FALSE);
            draw();
            glStencilFunc(GL_EQUAL, 1, 0xff);
            glStencilOp(GL_KEEP, GL_ZERO, GL_ZERO);
            glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            glDepthMask(GL_TRUE);
            glDepthFunc(GL_ALWAYS);
            gl::Uniform1i(d.u_true_depth, 1);
            draw();
            gl::Uniform1i(d.u_true_depth, 0);
            glDepthFunc(GL_GEQUAL);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glDisable(GL_STENCIL_TEST);
            break;
        case SceneBatch::Deferred:
            glDepthMask(GL_FALSE);
            draw();
            glDepthMask(GL_TRUE);
            break;
        }
    }
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDepthMask(GL_TRUE);
    gl::BindVertexArray(0);
    if (samples) {
        // the samples averaged into the picture
        gl::BindFramebuffer(GL_READ_FRAMEBUFFER, d.ms_fbo);
        gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, d.fbo);
        gl::BlitFramebuffer(0, 0, f.width, f.height, 0, 0, f.width, f.height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
    gl::BindFramebuffer(GL_FRAMEBUFFER, 0);
    if (cube) {
        if (d.cube_face == 5) {  // (once a picture: they are all six faces')
            glBindTexture(GL_TEXTURE_2D_ARRAY, d.cube_tex);
            gl::GenerateMipmap(GL_TEXTURE_2D_ARRAY);
        }
        return;
    }
    d.drawn = true;
}

} // namespace scr::video
