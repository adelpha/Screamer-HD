#include "video/gl_scene.h"

#include "video/gl_prof.h"
#include "video/rain_shaders.h"

#include "core/image.h"
#include "core/light_bake.h"
#include "core/pcx.h"
#include "core/profiler.h"
#include "core/texture_pack.h"
#include "core/ui_art.h"
#include "core/track.h"
#include "core/flood_lights.h"
#include "core/track_mesh.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <map>
#include <array>
#include <atomic>
#include <thread>
#include <cmath>
#include <cstring>
#include <filesystem>

#include <memory>
#include <set>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace scr::video {
namespace {

constexpr float kAngle = 6.28318530718f / 2048.0f;
// Texture arrays (one per texture size) the fragment shader can sample from.
// assets/studio.png, as it is
constexpr unsigned char kStudioPng[] = {
#include "studio_png.inc"
};
// assets/moon.png (StOo's), as it is
constexpr unsigned char kMoonPng[] = {
#include "moon_png.inc"
};
constexpr int kMaxGroups = 11;
constexpr int kCubeUnit = 15;  // the reflections' cube (after the groups' units)
constexpr int kFirstGroupUnit = 4;
constexpr float kMeshSlack = 0.35f;  // (render3d.cpp's kEdgeSlack)
constexpr int kProbeUnit = 23;   // the glass's probes
constexpr int kProbeDistUnit = 24;
constexpr int kProbeDataUnit = 25;  // where they are
constexpr int kMaxProbes = 2048;    // (a layer each)
constexpr int kProbeOfUnit = 40;    // each triangle's probe
constexpr int kShadowUnit = 22;  // the shadow picture
constexpr int kMaxShadows = 64, kShadowGrid = 8, kShadowTile = 512;  // (as in the shaders)
constexpr int kMeshUnit = 16;  // the track mesh's buffer textures (three; the vertex shader's)
constexpr int kCsmUnit = 26;   // (ours) the sun's shadow cascades
constexpr int kCascades = 4, kCsmSize = 2048;  // (as in the shader)
// (ours) the headlights with shadows: in the layers of the sun's shadow maps after the picture from
// above, each in a square of its own (Impl::draw_head_shadows)
constexpr int kHeadShadows = 16;
constexpr float kHeadShadowNear = 20.0f, kHeadShadowTan = 0.57f;  // (a little more than 28 degrees either way)
constexpr float kCsmEnd[kCascades] = {1400.0f, 6000.0f, 24000.0f, 90000.0f};  // how far from the camera each reaches
constexpr float kAboveReach = 40000.0f;  // the picture from above (what keeps the sky's light off): this far round the camera
constexpr int kLampUnit = 27;  // (ours) the lamps: their rectangles, the grid's cells, its lists (three)
constexpr int kScreenUnit = 32;  // (ours) the live screen's picture
constexpr int kMoonUnit = 33;    // (ours) the moon's picture (the sky's programs only)
constexpr float kMoonRadius = 0.0393f;  // (ours) the moon's size in the reflections' sky: tan of half its width (4.5 degrees across)
constexpr float kMoonPictureRadius = 0.056f;  // (ours) and in the picture, where it is a circle of one size wherever it is: half its width in focal lengths
constexpr int kBakeUnit = 30;
constexpr int kFloodUnit = 36;  // (ours) the floodlights' shadow maps
constexpr int kShadowCellUnit = 37;  // (ours) the shadow picture's cells (kShadowCellsFs)
constexpr int kShadowCell = 8;       // (ours) their size in its texels (as in the shaders)
constexpr int kLatticeUnit = 38;     // (ours) the lamps' light round each moving object (kLatticeFs)
constexpr int kLattice = 8, kLatticeUp = 6, kLatticeObjects = 64;  // (as in the shaders) its points across and up, how many objects
constexpr int kShadowTestUnit = 39;  // (ours) the shadow picture again, compared and smoothed by the card (a sampler of its own)
constexpr int kMaxFloods = 32;  // (ours) floodlights with a shadow map of their own (as in the shader); more: baked as the other lamps
constexpr int kPatchUnit = 34;  // (ours) the animated lamps' patches: their atlas, their tables (two)
// (ours) a texture with holes over less than this share of it is a solid surface (a wall's
// battlements), lit on its side towards the sun only; more (a tree's, a fence's) a card, lit from either
constexpr float kSolidHoles = 0.2f;  // (ours) the baked light: the lightmap, the triangles' patches (two)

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
    float iza, izb, izc;  // Fill::cap_iz: the corners' 1/z (0: not)
    float ground;         // Fill::ground here (0: none)
    float nxz, nyz, nzz;  // (ours) the smooth normal (camera space) times 1/z: interpolated like u/z
};
static_assert(sizeof(Vertex) == 108);

enum Flags : int16_t { kClampUv = 1, kSealBehind = 2, kTexels = 4, kTrueDepth = 8, kReflectShift = 5, kGloss = 128 };  // (bits 5-6: Fill::reflect)

constexpr const char* kSceneVs = R"(#version 330 core
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec3 a_izuv;
layout(location = 2) in vec3 a_w;
layout(location = 3) in ivec4 a_fill;   // group, layer, mode, flags
layout(location = 4) in vec4 a_fill2;   // texture width, height, depth bias, flat colour
layout(location = 5) in vec2 a_layer;   // the layer's width and height
layout(location = 8) in vec3 a_izs;     // the corners' 1/z, 0: the plane's past the edges
layout(location = 6) in vec4 a_box;     // the pixels the triangle may cover: x0, y0, x1, y1 (inclusive)
layout(location = 7) in vec3 a_nz;      // the normal / z
layout(location = 9) in float a_ground; // the ground's 1/z (a car by depth), 0: none
noperspective out float v_ground;
noperspective out vec3 v_nz;
uniform vec2 u_size;
noperspective out float v_iz;
noperspective out vec2 v_uvz;
noperspective out vec3 v_w;
flat out ivec4 v_fill;
flat out vec4 v_fill2;
flat out vec2 v_layer;
flat out vec4 v_box;
flat out vec3 v_izs;
flat out int v_shadow;     // its own shadow (-1: none)
flat out int v_plain;
flat out int v_face;
flat out int v_tri;
flat out float v_emit;
flat out float v_bloom;  // (ours) its glow map's layer (-1: none)
flat out vec2 v_fade;  // (ours) a car's picture fading: the one before's layer from this one's, how much of it shows
out vec2 v_uv;
void main() {
    v_face = 0;
    v_tri = -1;
    v_plain = 0;
    v_emit = -1.0;
    v_bloom = -1.0;
    v_fade = vec2(0.0);
    v_uv = vec2(0.0);
    gl_Position = vec4(a_pos / u_size * 2.0 - 1.0, 0.0, 1.0);
    v_iz = a_izuv.x;
    v_uvz = a_izuv.yz;
    v_w = a_w;
    v_fill = a_fill;
    v_fill2 = a_fill2;
    v_layer = a_layer;
    v_box = a_box;
    v_izs = a_izs;
    v_nz = a_nz;
    v_ground = a_ground;
    v_shadow = ((a_fill.w >> 5) & 3) != 0 ? -2 : -1;  // (a car of the CPU's triangles: it does not know its own)
}
)";

// The track on the graphics card (core/track_mesh.h): per corner, what Renderer::draw_model_into,
// draw_polygon and add_tri do on the CPU. A triangle wholly in front of the near plane is put on
// the screen with its edges moved out, as there (v_plain 0); one that reaches behind it is left to
// the graphics card to clip (v_plain 1: nothing moved out, perspective from its own w).
constexpr const char* kTrackVs = R"(#version 330 core
uniform samplerBuffer u_tris, u_parts, u_mats;
uniform mat3 u_view6[6];   // world -> camera (per face of the cube, else the first)
#define u_view u_view6[FACE]
flat out int v_face;
flat out int v_tri;        // (ours) its triangle: its lightmap patch
uniform vec3 u_cam;
uniform vec4 u_lens;       // cx, cy, fx, fy
uniform float u_slack;     // pixels the road's edges are moved out
uniform int u_anim;        // the animation counter
uniform vec2 u_size;
uniform int u_probe_n;
uniform isamplerBuffer u_probe_of;  // the glass's probes: each triangle's (-1: none)
uniform int u_mask;              // the motion blur's mask: the road's 1 / z where it shows (2: (ours) all of the track's, the SSAO's)
uniform float u_lighting;        // (ours) lit by the sun and the lamps: the normal for every face
flat out float v_emit;           // its emission map's layer (-1: none)
flat out float v_bloom;          // (ours) its glow map's layer (-1: none)
flat out vec2 v_fade;  // (ours) a car's picture fading: the one before's layer from this one's, how much of it shows
uniform int u_bloom;             // (ours) the bloom's pass: only what has a glow map
noperspective out float v_ground;
noperspective out vec3 v_nz;
noperspective out float v_iz;
noperspective out vec2 v_uvz;
noperspective out vec3 v_w;
flat out ivec4 v_fill;
flat out vec4 v_fill2;
flat out vec2 v_layer;
flat out vec4 v_box;
flat out vec3 v_izs;
flat out int v_shadow;     // its own shadow (-1: none)
flat out int v_plain;
out vec2 v_uv;

const float kNear = 16.0;
void hide() { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); }

// clip_outcode's sector (draw_order_index)
int list_of(vec3 e) {
    int i = e.y < 0.0 ? 8 : 0;
    float x = e.x, z = e.z;
    if (x >= 0.0) {
        if (z >= 0.0) return i + (z > x ? 0 : 1);
        return i + 2 + (-z > x ? 1 : 0);
    }
    x = -x;
    if (z < 0.0) return i + 4 + (-z > x ? 0 : 1);
    return i + 6 + (z > x ? 1 : 0);
}

void main() {
    v_face = FACE;
    v_tri = gl_VertexID / 3;
#ifdef LAYERED
    gl_Layer = FACE;
#endif
    int t = gl_VertexID / 3 * 8, k = gl_VertexID % 3;
    vec4 t0 = texelFetch(u_tris, t), t1 = texelFetch(u_tris, t + 1), t2 = texelFetch(u_tris, t + 2), t3 = texelFetch(u_tris, t + 3);
    vec4 t4 = texelFetch(u_tris, t + 4), t5 = texelFetch(u_tris, t + 5), t6 = texelFetch(u_tris, t + 6), t7 = texelFetch(u_tris, t + 7);
    int bits = int(t3.w), part = int(t4.w) * 4;
    if (u_mask == 1 && (bits & 8192) == 0) { hide(); return; }  // (the motion blur's mask: the road alone)
    vec3 origin = texelFetch(u_parts, part).xyz - u_cam;
    v_nz = vec3(0.0);
    v_iz = 1.0;
    v_uvz = v_uv = vec2(0.0);
    v_w = vec3(1.0);
    v_fill = ivec4(0);
    v_fill2 = v_box = vec4(0.0);
    v_layer = vec2(1.0);
    v_izs = vec3(0.0);
    v_shadow = -1;
    v_plain = 0;
    v_emit = -1.0;
    v_bloom = -1.0;
    v_fade = vec2(0.0);
    // the face's draw lists, by where the eye is in the part's own space
    int lists = int(t5.y);
    if (lists != 65535) {
        vec4 c0 = texelFetch(u_parts, part + 1), c1 = texelFetch(u_parts, part + 2), c2 = texelFetch(u_parts, part + 3);
        vec3 o = origin + vec3(c0.w, c1.w, c2.w);
        int which = list_of(-vec3(dot(c0.xyz, o), dot(c1.xyz, o), dot(c2.xyz, o)));
        if (((lists >> which) & 1) == 0) { hide(); return; }
    }
    vec3 a = t0.xyz + origin, b = t1.xyz + origin, c = t2.xyz + origin;
    // facing the eye: by the face's normal, or (folded) by the triangle's own side
    if ((bits & 2048) != 0) {
        if (dot(a, cross(b - a, c - a)) > 0.0) { hide(); return; }
    } else if (dot(a, t4.xyz) < 0.0) { hide(); return; }
    vec3 world_a = a, world_b = b, world_c = c;
    // (the way out of the side seen, for the lighting: a folded face's own normal is the face's
    // from before its corners moved, so the triangle's; worked out again for each pixel, far
    // along a face seen almost edge on it came out the other side, in a hard line that moved
    // with the eye)
    vec3 out_n = -t4.xyz;
    if ((bits & 2048) != 0) {
        vec3 cr = cross(world_b - world_a, world_c - world_a);
        if (dot(cr, cr) > 0.0) out_n = normalize(cr);
    }
    a = u_view * a;
    b = u_view * b;
    c = u_view * c;

    int mode = bits & 7;
    int flags = (bits & 8) != 0 ? 1 : 0;          // clamp
    int mi = int(t5.x);
    vec4 m0 = vec4(-1.0, 0.0, 1.0, 0.0), m1 = vec4(1.0);
    if (mi >= 0) {
        m0 = texelFetch(u_mats, mi * 3);          // group, layer, frames
        m1 = texelFetch(u_mats, mi * 3 + 1);      // layer size, material size
    }
    int group = int(m0.x), layer = 0;
    if (u_bloom != 0 && (bits & 131072) == 0 && (group < 0 || m0.w >= 0.0)) { hide(); return; }  // (the bloom's pass: what has a glow map alone, or glows: a floodlight's disc)
    float flat_color = t6.z;
    if (group >= 0) {
        int frames = int(t5.w), anim = int(t5.z), have = int(m0.z);
        int frame = int(t6.w);
        if (frame < 0) frame = (frames * ((anim >= 0 ? anim >> 2 : u_anim) & 0x3fff)) >> 14;
        int f = ((frame % have) + have) % have;
        layer = int(m0.y) + f;
        if (m0.w != 0.0) v_emit = abs(m0.w) - 1.0 + float(f);
        if (m0.w < 0.0) v_bloom = v_emit + float(have);  // (the glow maps after the emission maps)
        if ((bits & 32) != 0) flags |= 4;         // texels
        vec4 m2 = texelFetch(u_mats, mi * 3 + 2);  // (its gloss map: glass)
        if (m2.w < 0.0) flags |= 16384;            // (a solid surface with a few holes: not a card)
        bool glossed = m2.y >= 0.0 && f < 24 && ((int(m2.z) >> f) & 1) != 0;
        if ((flags & 4) != 0 && mode < 2 && (glossed || m2.w > 0.0)) {
            flags |= 128;
            flat_color = glossed ? m2.y + float(f) : -1.0;  // (-1: matte, no gloss map: a car with them elsewhere)
        }
    } else if (mode < 2) {
        mode = 2;
    }
    if ((flags & 128) != 0 || mode == 3) {  // (glass: a texture's, or a pane one looks through)
        // (its own, always the same: GlassProbes)
        if (u_probe_n > 0) v_shadow = -10 - texelFetch(u_probe_of, gl_VertexID / 3).r;
    }
    float bias = t6.x;
    if (t6.y < u_cam.y) bias = min(bias, -4096.0);  // (flat ground below the eye: kFlatGroundBias)

    vec2 ta = vec2(t0.w, t1.w), tb = vec2(t2.w, t3.x), tc = t3.yz;
    bool seal_behind = (bits & 16) != 0;
    // (a pane of glass always the second way: there a corner's place is worked out from itself alone, the
    // same in every triangle it is of, so that no hairline is left between them)
    if (mode != 3 && -a.z >= kNear && -b.z >= kNear && -c.z >= kNear) {
        vec3 iz = 1.0 / (128.0 - vec3(a.z, b.z, c.z));
        vec2 sa = u_lens.xy - a.xy * u_lens.zw * iz.x, sb = u_lens.xy - b.xy * u_lens.zw * iz.y, sc = u_lens.xy - c.xy * u_lens.zw * iz.z;
        float area = (sb.x - sa.x) * (sc.y - sa.y) - (sb.y - sa.y) * (sc.x - sa.x);
        if (abs(area) < 1e-6) { hide(); return; }
        float slack = (bits & 512) != 0 ? u_slack : 0.0;
        int seal = (bits >> 6) & 7;
        bool cap = (bits & 4096) != 0 && slack > 0.0;
        if ((bits & 1024) != 0 && slack > 0.0) {
            // a painted line, kept a pixel wide (at most three times its width)
            float area2 = abs(area);
            float longest = max(length(sb - sa), max(length(sc - sb), length(sa - sc)));
            if (t7.w != 0.0) {
                // (the fourth corner: a b c d, or a d b c)
                vec3 d = u_view * (t7.xyz + origin);
                if (-d.z >= kNear) {
                    vec2 sd = u_lens.xy - d.xy * u_lens.zw / (128.0 - d.z);
                    vec2 q1 = t7.w < 1.5 ? sb : sd, q2 = t7.w < 1.5 ? sc : sb, q3 = t7.w < 1.5 ? sd : sc;
                    area2 = abs((sa.x * q1.y - q1.x * sa.y) + (q1.x * q2.y - q2.x * q1.y) + (q2.x * q3.y - q3.x * q2.y) + (q3.x * sa.y - sa.x * q3.y));
                    longest = max(max(length(q1 - sa), length(q2 - q1)), max(length(q3 - q2), length(sa - q3)));
                }
            }
            float width = longest > 0.0 ? area2 * 0.5 / longest : 0.0;
            if (width < 1.0) {
                slack = (min(1.0, width * 3.0) - width) * 0.5;
                bias += 32.0;
                seal_behind = false;
                cap = false;
                // (every edge of the polygon)
                seal = t7.w == 0.0 ? 7 : t7.w < 1.5 ? 5 : 3;
            }
        }
        vec3 e = vec3(0.0);
        if (slack > 0.0) {
            float s = -slack / abs(area);
            if ((seal & 1) != 0) e.x = s * length(sc - sb);
            if ((seal & 2) != 0) e.y = s * length(sa - sc);
            if ((seal & 4) != 0) e.z = s * length(sb - sa);
        }
        vec3 w = k == 0 ? vec3(1.0 - e.y - e.z, e.y, e.z) : k == 1 ? vec3(e.x, 1.0 - e.x - e.z, e.z) : vec3(e.x, e.y, 1.0 - e.x - e.y);
        vec2 p = w.x * sa + w.y * sb + w.z * sc;
        gl_Position = vec4(p / u_size * 2.0 - 1.0, 0.0, 1.0);
        v_iz = dot(w, iz);
        v_uvz = w.x * iz.x * ta + w.y * iz.y * tb + w.z * iz.z * tc;
        v_w = w;
        v_box = vec4(max(vec2(0.0), floor(min(sa, min(sb, sc)))), min(u_size - 1.0, ceil(max(sa, max(sb, sc)))));
        if (cap) v_izs = iz;
    } else {
        vec3 q = k == 0 ? a : k == 1 ? b : c;
        float d = 128.0 - q.z;
        vec2 s = u_lens.xy * d - q.xy * u_lens.zw;   // the screen times d
        gl_Position = vec4(s / u_size * 2.0 - d, d - 2.0 * (128.0 + kNear), d);
        v_uv = k == 0 ? ta : k == 1 ? tb : tc;
        v_box = vec4(0.0, 0.0, u_size);
        v_plain = 1;
    }
    if (seal_behind) flags |= 2;
    if ((bits & 8192) != 0 && (bits & 16384) == 0) flags |= (bits & 1024) != 0 ? 256 | 512 : 256;  // the road (a painted line) under the sky
    if ((bits & 16384) != 0) flags |= 1024;  // sheltered (a tunnel): little light from the sky
    if ((bits & 32768) != 0) flags |= 2048;  // lit as its upper side (a flat of the track editor's)
    flags |= 4096;                           // the side seen: v_nz's
    if ((bits & 65536) != 0) flags |= 32768;   // (ours) its flat colour as red, green, blue (the floodlights' rig)
    if ((bits & 131072) != 0) flags |= 65536;  // (ours) glowing, unlit: a floodlight's disc
    v_fill = ivec4(max(group, 0), layer, mode, flags);
    v_fill2 = vec4(max(m1.zw, vec2(1.0)), bias, flat_color);
    // (the way out, for the glass, the road's sheen and the lighting)
    v_nz = u_view * out_n * ((flags & (128 | 256)) == 0 && u_lighting <= 0.0 ? 0.0 : v_plain != 0 ? 1.0 : v_iz);
    // (a pane's one normal, in v_izs, which it has no other use for: v_nz, straight across the screen, is no
    // number where some of a triangle is behind the eye, with Mesa's software driver at least)
    if (mode == 3) v_izs = u_view * out_n;
    v_layer = group >= 0 ? m1.xy : vec2(1.0);
}
)";

// Moving objects from their meshes (core/track_mesh.h, ObjectMesh): per corner, what
// Renderer::draw_model_into and draw_polygon do on the CPU. What to draw is a list: which triangle,
// which of SceneFrame::object_parts.
constexpr const char* kObjectVs = R"(#version 330 core
uniform samplerBuffer u_tris, u_parts, u_mats;
uniform isamplerBuffer u_list;
uniform mat3 u_view6[6];
#define u_view u_view6[FACE]
flat out int v_face;
flat out int v_tri;        // (ours) the track mesh's triangle (none: -1)
uniform vec3 u_shift;      // the camera from the one the parts' origins are from
uniform vec4 u_lens;
uniform int u_anim;
uniform int u_first;       // the first of the list that is drawn
uniform int u_ground;      // the bodywork below the ground counts as on it (Fill::ground)
uniform int u_bloom;       // (ours) the bloom's pass: only what has a glow map
uniform vec2 u_size;
flat out float v_emit;
flat out float v_bloom;  // (ours) its glow map's layer (-1: none)
flat out vec2 v_fade;  // (ours) a car's picture fading: the one before's layer from this one's, how much of it shows
noperspective out float v_ground;
noperspective out vec3 v_nz;
noperspective out float v_iz;
noperspective out vec2 v_uvz;
noperspective out vec3 v_w;
flat out ivec4 v_fill;
flat out vec4 v_fill2;
flat out vec2 v_layer;
flat out vec4 v_box;
flat out vec3 v_izs;
flat out int v_shadow;     // its own shadow (-1: none)
flat out int v_box_of;     // (ours) its lattice (kLatticeFs; -1: none)
flat out int v_plain;
out vec2 v_uv;
out vec3 v_obj, v_obj_n;    // (ours, kCarRainFunc) where on the part, its way out there
flat out mat3 v_to_cam;
flat out vec3 v_wet_car;           // (kCarRainFunc) from the car it is of
uniform int u_wet_n;
uniform vec4 u_wet_at[16];         // the cars, from the camera; how far their drops have been blown back
uniform vec2 u_wet_car[16];        // how much they are blown back, how many sit

const float kNear = 16.0;
void hide() { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); }

int list_of(vec3 e) {
    int i = e.y < 0.0 ? 8 : 0;
    float x = e.x, z = e.z;
    if (x >= 0.0) {
        if (z >= 0.0) return i + (z > x ? 0 : 1);
        return i + 2 + (-z > x ? 1 : 0);
    }
    x = -x;
    if (z < 0.0) return i + 4 + (-z > x ? 0 : 1);
    return i + 6 + (z > x ? 1 : 0);
}

// the glass's texture coordinates: the view direction reflected off the corner's normal
vec2 env_uv(vec3 p, vec3 n, vec2 scroll, vec2 size) {
    float len = length(p);
    vec3 v = len > 0.0 ? p / len : vec3(0.0);
    float d2 = 2.0 * dot(v, n);
    return (roundEven(vec2(n.x * d2 - v.x, n.z * d2 - v.z) * 127.0) + 127.0 - scroll) * size / 256.0;
}

void main() {
    v_face = FACE;
    v_tri = -1;
#ifdef LAYERED
    gl_Layer = FACE;
#endif
    ivec2 what = texelFetch(u_list, u_first + gl_VertexID / 3).xy;
    int t = what.x * 12, k = gl_VertexID % 3, inst = what.y * 6;
    vec4 t0 = texelFetch(u_tris, t), t1 = texelFetch(u_tris, t + 1), t2 = texelFetch(u_tris, t + 2), t3 = texelFetch(u_tris, t + 3);
    vec4 t4 = texelFetch(u_tris, t + 4), t5 = texelFetch(u_tris, t + 5);
    vec4 p0 = texelFetch(u_parts, inst), p1 = texelFetch(u_parts, inst + 1), p2 = texelFetch(u_parts, inst + 2);
    vec4 p3 = texelFetch(u_parts, inst + 3), p4 = texelFetch(u_parts, inst + 4), p5 = texelFetch(u_parts, inst + 5);
    mat3 rot = mat3(p0.xyz, p1.xyz, p2.xyz);
    vec3 origin = vec3(p0.w, p1.w, p2.w) - u_shift;
    int bits = int(t3.w), bits2 = int(t4.w);
    v_nz = vec3(0.0);
    v_iz = 1.0;
    v_uvz = v_uv = vec2(0.0);
    v_w = vec3(1.0);
    v_fill = ivec4(0);
    v_fill2 = v_box = vec4(0.0);
    v_layer = vec2(1.0);
    v_izs = vec3(0.0);
    v_shadow = int(p5.z);
    v_box_of = int(p5.w);
    v_plain = 0;
    v_obj = v_obj_n = vec3(0.0);
    int rc_of = bits2 & 3;
    v_wet_car = vec3(0.0, 0.0, 1.0);
    v_to_cam = mat3(1.0);
    v_emit = -1.0;
    v_bloom = -1.0;
    v_fade = vec2(0.0);
    v_ground = 0.0;
    int lists = int(t5.y);
    if (lists != 65535 && ((lists >> list_of(-(origin * rot))) & 1) == 0) { hide(); return; }
    mat3 to_cam = u_view * rot;
    vec3 o = u_view * origin;
    v_to_cam = to_cam;
    v_wet_car = vec3(0.0, 0.0, 1.0);
    if (u_wet_n > 0 && rc_of > 0) {
        float nearest = 1000.0 * 1000.0;
        for (int i = 0; i < u_wet_n; ++i) {
            vec3 off = u_wet_at[i].xyz - origin;
            float far = dot(off, off);
            if (far < nearest) nearest = far, v_wet_car = vec3(u_wet_at[i].w, u_wet_car[i]);
        }
    }
    v_obj = k == 0 ? t0.xyz : k == 1 ? t1.xyz : t2.xyz;
    v_obj_n = texelFetch(u_tris, t + 6 + k).xyz;
    vec3 a = to_cam * t0.xyz + o, b = to_cam * t1.xyz + o, c = to_cam * t2.xyz + o;
    // (ours) a car's faces: each triangle by its own side, and its back drawn too, a little further off
    // than it is: the models fold through themselves here and there (a ledge over the rear bumper
    // that comes out through the bumper's side, seen from low and close), and where nothing of
    // the body's front is there the back is what is seen, not the road through it
    bool back = false;
    if ((bits & 2048) != 0) {
        if (dot(a, cross(b - a, c - a)) > 0.0) {
            if ((bits2 & 3) == 0 || (bits2 & 32) != 0) { hide(); return; }
            bits2 |= 32;
            back = true;
        }
    } else {
        float facing = dot(a, to_cam * t4.xyz);
        if ((bits2 & 32) != 0 ? facing >= 0.0 : facing < 0.0) { hide(); return; }
    }

    int mode = bits & 7;
    int flags = (bits & 8) != 0 ? 1 : 0;
    int rc = bits2 & 3;
    flags |= rc << 5;
    if (back && rc == 3) flags |= 131072;  // (a wheel's inner side: black)
    if (back) flags = (flags & ~96) | 8192;  // (and no reflection: seen edge on its back caught the sky, as bright as a hole)
    int mi = int(t5.x);
    vec4 m0 = vec4(-1.0, 0.0, 1.0, 0.0), m1 = vec4(1.0), m2 = vec4(-1.0, -1.0, 0.0, 0.0);
    if (mi >= 0) {
        m0 = texelFetch(u_mats, mi * 3);
        m1 = texelFetch(u_mats, mi * 3 + 1);
        m2 = texelFetch(u_mats, mi * 3 + 2);
    }
    int group = int(m0.x), layer = 0;
    if (u_bloom != 0 && (group < 0 || m0.w >= 0.0)) { hide(); return; }  // (the bloom's pass: what has a glow map alone)
    float flat_color = t5.w;
    if (group >= 0) {
        int frames = int(t5.z), anim = int(p3.y), have = int(m0.z);
        // (frames * reflection >> 16: the product in two halves, it may be past 31 bits)
        int refl = int(p3.z);
        int frame = (bits2 & 8) != 0 ? (frames * (refl >> 8) + ((frames * (refl & 255)) >> 8)) >> 8
                                     : (frames * ((anim >= 0 ? anim >> 2 : u_anim) & 0x3fff)) >> 14;
        int f = ((frame % have) + have) % have;
        int look = int(p3.w);
        if ((look & 2) != 0 && m0.w < 0.0 && (bits2 & 8) == 0) {  // (a car's picture with glow maps: fading from one to the next)
            f = ((frames * (((look >> 5) & 7) << 11)) >> 14) % have;
            int was = ((frames * (((look >> 2) & 7) << 11)) >> 14) % have;
            v_fade = vec2(float(was - f), was == f ? 0.0 : 1.0 - float(look >> 8) / 255.0);
        }
        layer = (int(p3.w) & 1) != 0 && m2.x >= 0.0 ? int(m2.x) + f : int(m0.y) + f;
        if (m0.w != 0.0) v_emit = abs(m0.w) - 1.0 + float(f);
        if (m0.w < 0.0) v_bloom = v_emit + float(have);  // (the glow maps after the emission maps)
        if ((bits & 32) != 0) flags |= 4;
        if (m2.w < 0.0) flags |= 16384;  // (a solid surface with a few holes: not a card)
        bool glossed = m2.y >= 0.0 && f < 24 && ((int(m2.z) >> f) & 1) != 0;
        if (rc != 0 && (flags & 4) != 0 && mode != 2 && (glossed || m2.w > 0.0)) {
            flags |= 128;
            flat_color = glossed ? m2.y + float(f) : -1.0;  // (-1: matte, no gloss map: a car with them elsewhere)
        }
    } else if (mode < 2) {
        mode = 2;
    }
    float bias = p3.x + ((bits2 & 4) != 0 || back ? p5.y : 0.0);  // (a face seen from behind: as far again as the linings, too)

    vec2 ta = vec2(t0.w, t1.w), tb = vec2(t2.w, t3.x), tc = t3.yz;
    if ((bits2 & 16) != 0) {
        vec2 scroll = vec2(p4.w, p5.x);
        ta = env_uv(a, to_cam * texelFetch(u_tris, t + 9).xyz, scroll, m1.zw);
        tb = env_uv(b, to_cam * texelFetch(u_tris, t + 10).xyz, scroll, m1.zw);
        tc = env_uv(c, to_cam * texelFetch(u_tris, t + 11).xyz, scroll, m1.zw);
        vec2 lo = min(ta, min(tb, tc)), hi = max(ta, max(tb, tc));
        flags &= ~1;
        if ((bits & 8) != 0 && all(greaterThanEqual(lo, vec2(0.0))) && all(lessThanEqual(hi, m1.zw))) flags |= 1;
    }
    vec3 n = to_cam * texelFetch(u_tris, t + 6 + k).xyz;
    // (the corners' smooth ways out: a face seen at a narrow angle may have them leaning away from
    // the eye, which is no reason to turn them round, as the side towards the eye would be (the
    // lighting, dark grey patches that moved with the camera). The side seen is known here: the
    // front, or the back of a face drawn from behind)
    // (a car's faces tested by their triangles' own side, too: the front)
    if ((bits & 2048) == 0 || (bits2 & 3) != 0) {
        if ((bits2 & 32) != 0) n = -n;
        flags |= 4096;
    }
    if (-a.z >= kNear && -b.z >= kNear && -c.z >= kNear) {
        vec3 iz = 1.0 / (128.0 - vec3(a.z, b.z, c.z));
        vec2 sa = u_lens.xy - a.xy * u_lens.zw * iz.x, sb = u_lens.xy - b.xy * u_lens.zw * iz.y, sc = u_lens.xy - c.xy * u_lens.zw * iz.z;
        float area = (sb.x - sa.x) * (sc.y - sa.y) - (sb.y - sa.y) * (sc.x - sa.x);
        if (abs(area) < 1e-6) { hide(); return; }
        vec2 p = k == 0 ? sa : k == 1 ? sb : sc;
        gl_Position = vec4(p / u_size * 2.0 - 1.0, 0.0, 1.0);
        v_iz = iz[k];
        v_obj *= iz[k];
        v_obj_n *= iz[k];
        v_uvz = iz[k] * (k == 0 ? ta : k == 1 ? tb : tc);
        v_nz = n * iz[k];
        v_w = vec3(k == 0 ? 1.0 : 0.0, k == 1 ? 1.0 : 0.0, k == 2 ? 1.0 : 0.0);
        v_box = vec4(max(vec2(0.0), floor(min(sa, min(sb, sc)))), min(u_size - 1.0, ceil(max(sa, max(sb, sc)))));
        if (u_ground != 0) v_ground = p4.x * p.x + p4.y * p.y + p4.z;
    } else {
        vec3 q = k == 0 ? a : k == 1 ? b : c;
        float d = 128.0 - q.z;
        vec2 s = u_lens.xy * d - q.xy * u_lens.zw;
        gl_Position = vec4(s / u_size * 2.0 - d, d - 2.0 * (128.0 + kNear), d);
        v_uv = k == 0 ? ta : k == 1 ? tb : tc;
        v_box = vec4(0.0, 0.0, u_size);
        v_nz = n;
        v_plain = 1;
    }
    v_fill = ivec4(max(group, 0), layer, mode, flags);
    v_fill2 = vec4(max(m1.zw, vec2(1.0)), bias, flat_color);
    v_layer = group >= 0 ? m1.xy : vec2(1.0);
}
)";

// The moving objects from the sun, each in its square of the shadow picture.
constexpr const char* kShadowVs = R"(#version 330 core
uniform samplerBuffer u_tris, u_parts, u_mats;
uniform isamplerBuffer u_list;
uniform int u_first, u_anim;
uniform vec4 u_shadow_c[64];
uniform vec4 u_shadow_x[64], u_shadow_y[64], u_shadow_l[64];
flat out ivec3 v_tex;   // group, layer, its texels have holes
out vec2 v_at;          // in the texture layer
const int kGrid = 8;
void main() {
    ivec2 what = texelFetch(u_list, u_first + gl_VertexID / 3).xy;
    int t = what.x * 12, k = gl_VertexID % 3, inst = what.y * 6;
    vec4 t0 = texelFetch(u_tris, t), t1 = texelFetch(u_tris, t + 1), t2 = texelFetch(u_tris, t + 2), t3 = texelFetch(u_tris, t + 3);
    vec4 t5 = texelFetch(u_tris, t + 5);
    vec4 p0 = texelFetch(u_parts, inst), p1 = texelFetch(u_parts, inst + 1), p2 = texelFetch(u_parts, inst + 2);
    vec4 p3 = texelFetch(u_parts, inst + 3), p5 = texelFetch(u_parts, inst + 5);
    vec3 v = k == 0 ? t0.xyz : k == 1 ? t1.xyz : t2.xyz;
    vec3 p = mat3(p0.xyz, p1.xyz, p2.xyz) * v + vec3(p0.w, p1.w, p2.w);
    int i = int(p5.z);
    vec3 q = p - u_shadow_c[i].xyz;
    float r = u_shadow_c[i].w;
    vec2 uv = vec2(dot(q, u_shadow_x[i].xyz), dot(q, u_shadow_y[i].xyz)) / r;
    vec2 at = (vec2(i % kGrid, i / kGrid) + uv * 0.5 + 0.5) / float(kGrid);
    gl_Position = vec4(at * 2.0 - 1.0, -dot(q, u_shadow_l[i].xyz) / r, 1.0);
    v_tex = ivec3(-1, 0, 0);
    v_at = vec2(0.0);
    int mi = int(t5.x);
    if ((int(t3.w) & 7) == 1 && mi >= 0) {
        vec4 m0 = texelFetch(u_mats, mi * 3), m1 = texelFetch(u_mats, mi * 3 + 1);
        int frames = int(t5.z), anim = int(p3.y), have = int(m0.z);
        int frame = (frames * ((anim >= 0 ? anim >> 2 : u_anim) & 0x3fff)) >> 14;
        v_tex = ivec3(int(m0.x), int(m0.y) + ((frame % have) + have) % have, 1);
        v_at = (k == 0 ? vec2(t0.w, t1.w) : k == 1 ? vec2(t2.w, t3.x) : t3.yz) / m1.xy;
    }
}
)";
// (ours) The track mesh from the sun, into one of its shadow cascades: every face that hides
// anything (not the translucent or darkening ones, nor the painted lines), with the holes of
// transparent texels (kShadowFs).
constexpr const char* kCsmVs = R"(#version 330 core
uniform samplerBuffer u_tris, u_parts, u_mats;
uniform mat4 u_mat;        // (world, from u_cam) -> the cascade
uniform vec3 u_cam;
uniform int u_anim;
flat out ivec3 v_tex;
out vec2 v_at;
void main() {
    int t = gl_VertexID / 3 * 8, k = gl_VertexID % 3;
    vec4 t0 = texelFetch(u_tris, t), t1 = texelFetch(u_tris, t + 1), t2 = texelFetch(u_tris, t + 2), t3 = texelFetch(u_tris, t + 3);
    vec4 t4 = texelFetch(u_tris, t + 4), t5 = texelFetch(u_tris, t + 5), t6 = texelFetch(u_tris, t + 6);
    int bits = int(t3.w), mode = bits & 7;
    v_tex = ivec3(-1, 0, 0);
    v_at = vec2(0.0);
    if (mode >= 3 || (bits & 1024) != 0) { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); return; }
    vec3 origin = texelFetch(u_parts, int(t4.w) * 4).xyz - u_cam;
    gl_Position = u_mat * vec4((k == 0 ? t0.xyz : k == 1 ? t1.xyz : t2.xyz) + origin, 1.0);
    int mi = int(t5.x);
    if (mode == 1 && mi >= 0) {
        vec4 m0 = texelFetch(u_mats, mi * 3), m1 = texelFetch(u_mats, mi * 3 + 1);
        int frames = int(t5.w), anim = int(t5.z), have = int(m0.z);
        int frame = int(t6.w);
        if (frame < 0) frame = (frames * ((anim >= 0 ? anim >> 2 : u_anim) & 0x3fff)) >> 14;
        v_tex = ivec3(int(m0.x), int(m0.y) + ((frame % have) + have) % have, 1);
        v_at = (k == 0 ? vec2(t0.w, t1.w) : k == 1 ? vec2(t2.w, t3.x) : t3.yz) / m1.xy;
    }
}
)";
// (ours) The moving objects from a headlight of the player's car (its own car left out).
constexpr const char* kHeadShadowVs = R"(#version 330 core
uniform samplerBuffer u_tris, u_parts, u_mats;
uniform isamplerBuffer u_list;
uniform int u_first, u_anim;
uniform uvec2 u_skip;      // the objects left out (a bit each, by their number among the shadows)
uniform mat4 u_mat;        // (world, from the camera) -> the headlight's picture
flat out ivec3 v_tex;
out vec2 v_at;
void main() {
    ivec2 what = texelFetch(u_list, u_first + gl_VertexID / 3).xy;
    int t = what.x * 12, k = gl_VertexID % 3, inst = what.y * 6;
    v_tex = ivec3(-1, 0, 0);
    v_at = vec2(0.0);
    vec4 p5 = texelFetch(u_parts, inst + 5);
    int i = int(p5.z);
    if (((i < 32 ? u_skip.x : u_skip.y) >> uint(i & 31) & 1u) != 0u) { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); return; }
    vec4 t0 = texelFetch(u_tris, t), t1 = texelFetch(u_tris, t + 1), t2 = texelFetch(u_tris, t + 2), t3 = texelFetch(u_tris, t + 3);
    vec4 t5 = texelFetch(u_tris, t + 5);
    vec4 p0 = texelFetch(u_parts, inst), p1 = texelFetch(u_parts, inst + 1), p2 = texelFetch(u_parts, inst + 2), p3 = texelFetch(u_parts, inst + 3);
    vec3 v = k == 0 ? t0.xyz : k == 1 ? t1.xyz : t2.xyz;
    gl_Position = u_mat * vec4(mat3(p0.xyz, p1.xyz, p2.xyz) * v + vec3(p0.w, p1.w, p2.w), 1.0);
    int mi = int(t5.x);
    if ((int(t3.w) & 7) == 1 && mi >= 0) {
        vec4 m0 = texelFetch(u_mats, mi * 3), m1 = texelFetch(u_mats, mi * 3 + 1);
        int frames = int(t5.z), anim = int(p3.y), have = int(m0.z);
        int frame = (frames * ((anim >= 0 ? anim >> 2 : u_anim) & 0x3fff)) >> 14;
        v_tex = ivec3(int(m0.x), int(m0.y) + ((frame % have) + have) % have, 1);
        v_at = (k == 0 ? vec2(t0.w, t1.w) : k == 1 ? vec2(t2.w, t3.x) : t3.yz) / m1.xy;
    }
}
)";
constexpr const char* kShadowFs = R"(#version 330 core
flat in ivec3 v_tex;
in vec2 v_at;
uniform sampler2DArray u_tex0, u_tex1, u_tex2, u_tex3, u_tex4, u_tex5, u_tex6, u_tex7, u_tex8, u_tex9, u_tex10;
void main() {
    if (v_tex.z == 0 || v_tex.x < 0) return;
    vec3 c = vec3(v_at, float(v_tex.y));
    int g = v_tex.x;
    float a = g == 0 ? textureLod(u_tex0, c, 0.0).a : g == 1 ? textureLod(u_tex1, c, 0.0).a : g == 2 ? textureLod(u_tex2, c, 0.0).a : g == 3 ? textureLod(u_tex3, c, 0.0).a
            : g == 4 ? textureLod(u_tex4, c, 0.0).a : g == 5 ? textureLod(u_tex5, c, 0.0).a : g == 6 ? textureLod(u_tex6, c, 0.0).a : g == 7 ? textureLod(u_tex7, c, 0.0).a
            : g == 8 ? textureLod(u_tex8, c, 0.0).a : g == 9 ? textureLod(u_tex9, c, 0.0).a : textureLod(u_tex10, c, 0.0).a;
    if (a < 0.5) discard;
}
)";

// (ours) The shadow picture's cells, 8 of its texels across: the nearest and the furthest depth in each
// (u_step 0), then those of the cells up to 3 away in the same square (u_step 1; past it: nothing, 1):
// sun_light looks at most 20 texels round a point, and where this says that it would find nothing, or
// only what hides the sun, it need not.
constexpr const char* kShadowCellsFs = R"(#version 330 core
uniform sampler2D u_from;
uniform int u_step;
out vec4 o_color;
void main() {
    ivec2 px = ivec2(gl_FragCoord.xy);
    vec2 span = vec2(1.0, 0.0);
    if (u_step == 0) {
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x) {
                float d = texelFetch(u_from, px * 8 + ivec2(x, y), 0).r;
                span = vec2(min(span.x, d), max(span.y, d));
            }
    } else {
        ivec2 tile = px / 64;
        for (int y = -3; y <= 3; ++y)
            for (int x = -3; x <= 3; ++x) {
                ivec2 q = px + ivec2(x, y);
                vec2 d = q.x < tile.x * 64 || q.y < tile.y * 64 || q.x >= (tile.x + 1) * 64 || q.y >= (tile.y + 1) * 64 ? vec2(1.0) : texelFetch(u_from, q, 0).rg;
                span = vec2(min(span.x, d.x), max(span.y, d.y));
            }
    }
    o_color = vec4(span, 0.0, 1.0);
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
// (per face of the cube drawn in one go, else the first)
uniform vec4 u_a6[6];       // x_offset, mid, cx, cy
uniform vec4 u_b6[6];       // across, down, scale, top
uniform vec2 u_rot6[6];     // sin, cos of the roll (0, 1: level)
flat in int v_face;
#define u_a u_a6[v_face]
#define u_b u_b6[v_face]
#define u_rot u_rot6[v_face]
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
// (ours) The cubes' faces: the panorama by the direction, not laid across the screen, which only
// suits a camera that looks ahead: a column is 2 of the 2048 to a turn, the horizon is at row 234 and
// straight up at row 0 (about as the picture has it: there a row is a pixel of 200 at a focal length of
// about 160). Towards straight up, where the columns meet, the top rows' average.
uniform int u_sky_dir;
uniform mat3 u_sky_face[6];  // each face's camera -> world
uniform vec4 u_sky_proj;     // cx, cy, fx, fy
uniform mat3 u_sky_cam;      // (the picture) its camera -> world
uniform vec4 u_sun_disc;     // (ours) towards the sun, how bright its disc (0: none)
uniform vec3 u_sun_shift;    // (ours) the sun's colour against the usual one, less 1 (0: the usual)
uniform int u_moon_on;        // (ours) the sun is a moon: 1 its picture and a faint white glow, 2 the glow only
uniform float u_moon_size;   // and its size: tan of half its width (the picture: half its width in focal lengths)
uniform float u_overcast;    // (ours) how grey the rain makes the sky (0: as it is)
uniform float u_moon_show;   // and how much its picture shows (the SUN option, not the track's sun strength: a dim moon light still shows a solid moon)
#ifdef MOON_SKY
uniform sampler2D u_moon;    // (the sky's programs) its picture, the moon filling it
const float kMoonCrop = 0.97;
#endif
// a colour of the sky under the rain's clouds: greyer, flatter, a little darker
vec3 overcast(vec3 c) {
    float grey = dot(c, vec3(0.3, 0.59, 0.11));
    return mix(c, mix(grey, 0.55, 0.45) * vec3(0.84, 0.89, 0.95), 0.85 * u_overcast);
}
// the sun in the sky: a small bright disc, a glow round it and a wide faint halo (behind the rain's
// clouds: a soft bright patch, no disc)
vec3 sun_disc(vec3 d) {
    if (u_sun_disc.w <= 0.0) return vec3(0.0);
    float c = dot(normalize(d), u_sun_disc.xyz);
    if (c < 0.0) return vec3(0.0);
    float disc = smoothstep(0.99986, 0.99992, c);  // (about 0.9 degrees across)
    vec3 glow = vec3(1.0, 0.9, 0.7) * (1.0 + u_sun_shift) * (pow(c, 2000.0) * 0.6 + pow(c, 200.0) * 0.25 + pow(c, 24.0) * 0.12);
    vec3 clear = (vec3(1.0, 0.98, 0.92) * (1.0 + u_sun_shift) * disc * 1.5 + glow);
    vec3 hazy = vec3(0.95, 0.97, 1.0) * (pow(c, 600.0) * 0.2 + pow(c, 90.0) * 0.16 + pow(c, 14.0) * 0.1);
    return mix(clear, hazy, u_overcast) * u_sun_disc.w;
}
// Where d falls on the moon: p across it (its edge at length 1, its picture's top up), and the cosine
// of the angle to it for its glow. In the picture (not the cubes' faces) it is laid out on the screen
// round where it stands, not in the sky: perspective stretches what is off the middle (and the
// original's everything, by 1.2 down), which shows on a circle.
bool on_moon(vec3 d, vec2 ray, out vec2 p, out float k) {
    vec3 s = u_sun_disc.xyz;
    vec3 right = abs(s.y) < 0.999 ? normalize(cross(s, vec3(0.0, 1.0, 0.0))) : vec3(1.0, 0.0, 0.0);
    vec3 up = cross(right, s);
    if (u_sky_dir != 0) {
        vec3 n = normalize(d);
        k = dot(n, s);
        p = vec2(dot(n, right), dot(n, up)) / (max(k, 0.01) * u_moon_size);
        return k > 0.0;
    }
    const vec2 square = vec2(1.0, 1.2);  // (focal lengths across and down -> the same length on the screen)
    vec3 c = s * u_sky_cam, u = up * u_sky_cam;  // (world -> camera, which looks along -z)
    p = vec2(2.0);
    k = 0.0;
    if (c.z > -0.01) return false;
    vec2 off = (ray + c.xy / c.z) * square;
    vec2 top = normalize((c.xy * u.z - u.xy * c.z) * square);  // (the way up the sky there, on the screen)
    p = vec2(dot(off, vec2(top.y, -top.x)), dot(off, top)) / u_moon_size;
    k = inversesqrt(1.0 + dot(off, off));
    return true;
}
// the sky's colour c towards d (ray: across the picture) with the sun (or the moon) over it
vec3 with_sun(vec3 c, vec3 d, vec2 ray) {
    if (u_overcast > 0.0) c = overcast(c);
    if (u_moon_on == 0) return min(c + sun_disc(d), vec3(1.0));
    if (u_sun_disc.w <= 0.0) return c;
    vec2 p;
    float k, inside = 0.0;
    bool ahead = on_moon(d, ray, p, k);
#ifdef MOON_SKY
    // its picture, in a circle with a smooth edge (a little of the picture's own rim left out: it
    // touches the picture's sides, which cut it flat there)
    float r = length(p), soft = max(fwidth(r), 1e-4);
    vec4 m = texture(u_moon, vec2(0.5 + 0.5 * kMoonCrop * p.x, 0.5 - 0.5 * kMoonCrop * p.y));
    if (u_moon_on == 1 && ahead) {
        inside = m.a * clamp((1.0 - r) / soft + 0.5, 0.0, 1.0) * min(u_moon_show, 1.0);
        c = mix(c, m.rgb, inside);
    }
#endif
    // a soft white glow round it (as the SUN option, not the moon's dim light; not over the moon)
    if (ahead) c += vec3(0.85, 0.9, 1.0) * (pow(k, 800.0) * 0.4 + pow(k, 180.0) * 0.2 + pow(k, 120.0) * 0.07) * min(u_moon_show, 1.0) * (1.0 - inside);
    return min(c, vec3(1.0));
}
vec3 sky_of(vec3 d) {
    vec2 size = vec2(textureSize(u_pano_rgb, 0));
    float up = atan(d.y, length(d.xz));
    float yaw = atan(d.x, -d.z) * 1024.0 / 3.14159265;
    float u = ((2047.0 - yaw) * 0.5 + 672.0) / 512.0, v = clamp((234.0 - up * 234.0 / 1.5707963) / 256.0, 0.002, 0.998);
    vec3 c = textureLod(u_pano_rgb, vec2(u, v), 0.0).rgb;
    float top = smoothstep(0.75, 1.35, up);
    if (top > 0.0) {
        vec3 sum = vec3(0.0);
        for (int i = 0; i < 16; ++i) sum += textureLod(u_pano_rgb, vec2((float(i) + 0.5) / 16.0, 0.04 + 0.02 * float(i % 4)), 0.0).rgb;
        c = mix(c, sum / 16.0, top);
    }
    return c;
}
// the sky's colour at a pixel (a replacement panorama: filtered)
vec3 sky_color(vec2 frag) {
    vec3 ray = vec3((u_sky_proj.x - frag.x) / u_sky_proj.z, (u_sky_proj.y - frag.y) / u_sky_proj.w, -1.0);
    if (u_sky_dir != 0) {
        vec3 d = u_sky_face[v_face] * ray;
        if (u_has_pano != 0) return with_sun(sky_of(d), d, ray.xy);
        return with_sun(texelFetch(u_palette, ivec2(sky_index(frag), 0), 0).rgb, d, ray.xy);
    }
    vec3 d = u_sky_cam * ray;
    vec2 p;
    if (u_has_pano != 0 && u_has_rgb != 0 && sky_pos(frag, p))
        return with_sun(texture(u_pano_rgb, p / vec2(textureSize(u_pano, 0))).rgb, d, ray.xy);
    return with_sun(texelFetch(u_palette, ivec2(sky_index(frag), 0), 0).rgb, d, ray.xy);
}
)";

// (ours) The lamps' light round a moving object: at each point of a lattice about it (kLattice by
// kLatticeUp by kLattice, world axes) the light of all the lamps that reach it, as what a face gets
// whichever way it faces: a + b.n + n.Qn (a diffuse surface's light from anywhere to within a few
// hundredths), 9 colours in 7 texels. The objects' pixels look it up (lattice_at) in place of going
// through the lamps each. A layer of the texture a height and a texel of the 7.
constexpr const char* kLatticeFs = R"(#version 330 core
uniform sampler2D u_ldata;
uniform isampler2D u_lcell, u_llist;
uniform vec4 u_lgrid;
uniform ivec2 u_lgrid_n;
uniform vec4 u_box[64];  // each object's: its middle (world), half its side
uniform int u_up;        // the height drawn
layout(location = 0) out vec4 o_c[7];
vec4 lamp_texel(int i) { return texelFetch(u_ldata, ivec2(i & 1023, i >> 10), 0); }
void main() {
    ivec2 at = ivec2(gl_FragCoord.xy);
    vec4 box = u_box[at.y / 8];
    vec3 w = box.xyz + box.w * (vec3(float(at.x) / 7.0, float(u_up) / 5.0, float(at.y % 8) / 7.0) * 2.0 - 1.0);
    vec3 a = vec3(0.0), b[3] = vec3[3](a, a, a), q[6] = vec3[6](a, a, a, a, a, a);
    ivec2 c = ivec2(floor((w.xz - u_lgrid.xy) * u_lgrid.z));
    ivec2 range = any(lessThan(c, ivec2(0))) || any(greaterThanEqual(c, u_lgrid_n)) ? ivec2(0) : texelFetch(u_lcell, c, 0).rg;
    for (int k = 0; k < range.y; ++k) {
        int j = range.x + k;
        int i = texelFetch(u_llist, ivec2(j & 1023, j >> 10), 0).r * 4;
        vec4 m = lamp_texel(i);
        vec3 d = m.xyz - w;
        float dd = dot(d, d), rr = m.w * m.w;
        if (dd >= rr) continue;
        vec3 a1 = lamp_texel(i + 1).xyz, a2 = lamp_texel(i + 2).xyz, front = cross(a1, a2);
        float facing = -dot(front, d);
        if (facing <= 0.0) continue;
        vec4 rgb = lamp_texel(i + 3);
        float area = length(front), id = inversesqrt(max(dd, 1.0)), out_of = facing * id / area;
        area *= 4.0;
        float x = dd / rr, win = 1.0 - x * x;
        win *= win;
        if (rgb.w > 0.0) win *= pow(out_of, rgb.w);
        // (as lamps_at: near a lamp no more than its rectangle fills of the view)
        float close = clamp(1.0 - dd / (16.0 * (dot(a1, a1) + dot(a2, a2))), 0.0, 1.0);
        vec3 much = rgb.rgb * (win * area * out_of / 3.14159265);
        vec3 fill = much * (0.38 / (dd + area)), l = d * id;
        a += fill * 0.6;
        fill *= 0.4;
        b[0] += fill * l.x; b[1] += fill * l.y; b[2] += fill * l.z;
        // (and near one in parts, along its longer side: a tunnel's tube is far from a point)
        int parts = close > 0.0 ? 8 : 1;
        vec3 along = dot(a1, a1) > dot(a2, a2) ? a1 : a2;
        for (int e = 0; e < parts; ++e) {
            vec3 to = d + along * ((float(e) * 2.0 + 1.0) / float(parts) - 1.0);
            float tt = dot(to, to), part = area / float(parts);
            l = to * inversesqrt(max(tt, 1.0));
            vec3 direct = rgb.rgb * (win * part * max(-dot(front, l), 0.0) * 4.0 / area / 3.14159265 / (tt + part * close));
            // max(n.l, 0) as 3/32 + n.l / 2 + 15/32 (n.l)^2; the fill: 0.6 + 0.4 n.l
            a += direct * 0.09375;
            vec3 one = direct * 0.5, two = direct * 0.46875;
            b[0] += one * l.x; b[1] += one * l.y; b[2] += one * l.z;
            q[0] += two * l.x * l.x; q[1] += two * l.y * l.y; q[2] += two * l.z * l.z;
            q[3] += two * 2.0 * l.x * l.y; q[4] += two * 2.0 * l.x * l.z; q[5] += two * 2.0 * l.y * l.z;
        }
    }
    q[0] += a; q[1] += a; q[2] += a;  // (n.n = 1)
    o_c[0] = vec4(b[0], q[3].r);
    o_c[1] = vec4(b[1], q[3].g);
    o_c[2] = vec4(b[2], q[3].b);
    o_c[3] = vec4(q[0], q[4].r);
    o_c[4] = vec4(q[1], q[4].g);
    o_c[5] = vec4(q[2], q[4].b);
    o_c[6] = vec4(q[5], 0.0);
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
flat in vec3 v_izs;
flat in int v_shadow;
#ifndef CAR_RAIN
flat in int v_plain;
#endif
in vec2 v_uv;
noperspective in vec3 v_nz;
noperspective in float v_ground;
uniform sampler2D u_shade;    // 64 x 2: multiply, add (the translucency table, fitted)
// (ours) the cars' reflections and highlights
uniform sampler2DArray u_cube;   // the cube's faces (cube_face_camera)
uniform int u_refl;              // 0: off
uniform int u_dist;              // (the cubes) the distance from the middle in alpha
#ifdef GLASS
uniform sampler2DArray u_probes;      // a layer each, the six faces in it (three by two)
uniform sampler2DArray u_probe_dist;  // and how far off what they show is (log2, smoothed)
uniform int u_probe_n;                // 0: no glass
uniform sampler2D u_probe_data;       // where they are (world)
uniform vec3 u_probe_cam;             // and the camera
#endif
uniform vec3 u_refl_amount;      // paint, glass, wheels
uniform vec2 u_fresnel;          // (--fresnel) paint and wheels: their reflection head on (times the amount), at the most glancing angle

uniform vec4 u_proj;             // the camera's projection: cx, cy, fx, fy
uniform mat3 u_cam_to_world;
uniform mat3 u_face[6];          // world -> each face's camera
uniform vec3 u_sun;              // towards the sun, world space
uniform float u_spec;            // the highlights' strength (0: none)
uniform float u_sheen;           // (the track mesh) the sun's sheen on the road (0: none)
uniform ivec3 u_screen;          // (ours) the live screen's material: group, first layer, frames (0: none)
uniform sampler2D u_screen_pic;  // and the picture it shows (top row first)
uniform vec3 u_darken_mul, u_darken_add;
uniform sampler2DArray u_tex0, u_tex1, u_tex2, u_tex3, u_tex4, u_tex5, u_tex6, u_tex7, u_tex8, u_tex9, u_tex10;
uniform vec4 u_fade;          // on, 1/z where it starts, start depth, range
uniform int u_true_depth;     // the second pass of a BiasTest batch: the real depth
uniform float u_bias_add;     // added to every polygon's depth bias (a car's parts over its earlier ones)
uniform float u_back_off;     // (ours) a car's faces seen from behind: this much further off than they are
uniform float u_grad_scale;   // texel gradients times this pick the mipmap level
uniform int u_linear;         // the textures are filtered (bilinear, trilinear)
uniform int u_fog;            // the fade as fog towards the sky (else the dither)
uniform int u_a2c;            // multisampled: transparent texels by alpha to coverage
uniform int u_mask;           // (the track mesh) the motion blur's mask: 1 / z, 1 where the road shows
flat in float v_emit;         // (ours) the emission map's layer (-1: none)
flat in float v_bloom;        // (ours) the glow map's layer (-1: none)
flat in vec2 v_fade;          // (ours) its picture fading from another: that one's layer from its, how much of it shows
uniform int u_bloom;          // (ours) the bloom's pass: each pixel's glow, where what has one shows
uniform float u_lighting;     // (ours) lit by the sun, the sky and the lamps (0: the textures as they are)
uniform float u_lamps_only;   // (ours, to look at) only the lamps' light, on grey
uniform float u_lamp_dim;     // (ours) how much the open sky outshines the lamps (0.75 by day, less at night)
uniform vec3 u_light_sun;     // the sun's light: its colour times how strong
uniform vec3 u_light_sky, u_light_ground;  // the light from the sky above and the ground below
uniform vec3 u_cam_world;     // the camera (world): the lamps are in world terms
uniform vec4 u_lgrid;         // the lamps' grid (world x, z): its corner, 1 / a cell's side
uniform ivec2 u_lgrid_n;      // how many cells across and down (0: no lamps)
uniform int u_depth_only;     // (ours) only the depth is wanted (and which samples): nothing lit or coloured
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
// (ours) the picture, with what still shows of the one it fades from (PictureFade)
vec4 sample_faded(int g, vec3 c, vec2 dx, vec2 dy) {
    vec4 now = sample_group(g, c, dx, dy);
    return v_fade.y > 0.0 ? mix(now, sample_group(g, vec3(c.xy, c.z + v_fade.x), dx, dy), v_fade.y) : now;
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

// (ours) The sun's soft shadows of what moves: each has a square of the shadow picture to itself, drawn
// from the sun (depths 0 nearest it to 1). 1: lit.
float g_lit = 1.0;
#ifdef SHADOWS
uniform sampler2D u_shadow_map;
uniform int u_shadows;            // how many
uniform vec4 u_shadow_c[64];      // the middle (world, from the camera), the radius
uniform vec4 u_shadow_x[64], u_shadow_y[64], u_shadow_l[64];  // across, up, towards the light; w: how far it reaches, softness, how dark
uniform float u_shadow_pixel;     // a pixel's size at distance 1
uniform float u_self_shadow;      // (--self-shadow) a car in its own shadow: how far off its surface it is tested from (0: not)
const int kGrid = 8;
const float kTile = 512.0;
#ifdef SHADOW_CELLS
uniform sampler2D u_shadow_cells;  // the nearest and the furthest depth round each cell of it (kShadowCellsFs)
#endif
float shadow_depth(int i, vec2 uv) {
    if (max(abs(uv.x), abs(uv.y)) >= 1.0) return 1.0;
    vec2 t = (uv * 0.5 + 0.5) * kTile;
    return texelFetch(u_shadow_map, ivec2(clamp(t, vec2(0.0), vec2(kTile - 1.0))) + ivec2(i % kGrid, i / kGrid) * int(kTile), 0).r;
}
// the same against a depth, between its four texels (the squares' edges are empty: nothing of the next one)
#ifdef SHADOW_TEST
uniform sampler2DShadow u_shadow_test;
#endif
float shadow_test(int i, vec2 uv, float z) {
    if (max(abs(uv.x), abs(uv.y)) >= 1.0) return 0.0;
#ifdef SHADOW_TEST
    return textureLod(u_shadow_test, vec3((uv * 0.5 + 0.5 + vec2(i % kGrid, i / kGrid)) / float(kGrid), z), 0.0);
#else
    vec2 t = (uv * 0.5 + 0.5) * kTile - 0.5, f = fract(t), at = (floor(t) + 0.5) / kTile * 2.0 - 1.0;
    float s = 2.0 / kTile;
    vec4 hit = step(vec4(shadow_depth(i, at), shadow_depth(i, at + vec2(s, 0.0)), shadow_depth(i, at + vec2(0.0, s)), shadow_depth(i, at + vec2(s, s))), vec4(z));
    return mix(mix(hit.x, hit.y, f.x), mix(hit.z, hit.w, f.x), f.y);
#endif
}
// the taps' places, a spiral: sqrt(k + 1/2) along the angle k * 2.3999632 (over sqrt(n): a disc of n)
// (a uniform: as a constant of the shader's own the card copied it for every pixel, 3 times slower)
uniform vec2 u_spiral[64];
// p: from the camera, world axes; n: the surface's way out
float sun_light(vec3 p, vec3 n, float d) {
    float lit = 1.0;
    float turn = 0.0;
    for (int i = 0; i < u_shadows; ++i) {
        bool own = i == v_shadow;
        if (own && u_self_shadow <= 0.0) continue;
        // (its own: from a little off the surface, towards the sun, so that it does not shade itself where it is lit)
        vec3 q = p + (own ? (n + u_shadow_l[i].xyz) * u_self_shadow : vec3(0.0)) - u_shadow_c[i].xyz;
        float r = u_shadow_c[i].w;
        float along = -dot(q, u_shadow_l[i].xyz);
        if (along < -r || along > u_shadow_x[i].w) continue;
        vec2 uv = vec2(dot(q, u_shadow_x[i].xyz), dot(q, u_shadow_y[i].xyz)) / r;
        if (max(abs(uv.x), abs(uv.y)) > 1.3) continue;
        float facing = smoothstep(0.02, 0.2, dot(n, u_shadow_l[i].xyz));
        if (facing <= 0.0) continue;
        float z = along / (2.0 * r) + 0.5 - 4.0 / (2.0 * r);
#ifdef SHADOW_CELLS
        // (nothing between it and the sun anywhere near here, or something everywhere: no need to look closer)
        vec2 cell = clamp(floor((uv * 0.5 + 0.5) * (kTile / 8.0)), vec2(0.0), vec2(kTile / 8.0 - 1.0));
        vec2 span = texelFetch(u_shadow_cells, ivec2(cell) + ivec2(i % kGrid, i / kGrid) * int(kTile / 8.0), 0).rg;
        if (span.x >= min(z, 0.9999)) continue;
        if (span.y < min(z, 0.9999) && max(abs(uv.x), abs(uv.y)) < 1.0) {
            lit = min(lit, 1.0 - facing * (1.0 - smoothstep(0.75, 1.0, along / u_shadow_x[i].w)) * u_shadow_l[i].w);
            continue;
        }
#endif
        // what is between it and the sun: how far off, so how soft
        float soft = u_shadow_y[i].w;
        float wide = clamp(soft * (along + r) / r, 8.0 / kTile, 40.0 / kTile);  // (twice the widest penumbra)
        float sum = 0.0, count = 0.0;
        // (the same taps for every pixel: with them turned per pixel, a pixel at the penumbra's
        // edge whose taps all missed came out lit among shaded ones, and fizzed as it moved)
        for (int k = 0; k < 32; ++k) {
            float m = shadow_depth(i, uv + u_spiral[k] * (wide * 0.1767767));
            if (m < z && m < 0.9999) {
                sum += m;
                count += 1.0;
            }
        }
        if (count == 0.0) continue;
        float gap = (z - sum / count) * 2.0 * r;
        // (a wide penumbra, as under something big and high up, the helmet at MAP1's start: at
        // most 10 texels across, with more taps the wider, else 20 taps over it came out grainy)
        float radius = clamp(soft * gap / r, max(3.0 / kTile, u_shadow_pixel * d / r), 20.0 / kTile);
        int taps = int(clamp(radius * kTile * 4.0, 20.0, 64.0));
        float s = 0.0;
        // (the same taps for every pixel too: turned per pixel they left a fine grain)
        float step_out = radius * inversesqrt(float(taps)), test = min(z, 0.9999);
        for (int k = 0; k < taps; ++k) s += shadow_test(i, uv + u_spiral[k] * step_out, test);
        s = s / float(taps) * facing * (1.0 - smoothstep(0.75, 1.0, along / u_shadow_x[i].w));
        lit = min(lit, 1.0 - s * u_shadow_l[i].w);
    }
    return lit;
}
#endif

// (ours) The sun's shadows of the track itself: three cascades about the camera, each a picture of
// the track's depths from the sun. 1: lit.
#ifdef LIGHTING
uniform sampler2DArrayShadow u_csm;
uniform mat4 u_csm_mat[4];   // (world, from the camera the cascades were drawn from) -> each
uniform vec4 u_csm_end;      // how far each reaches
uniform float u_csm_on;      // 0: none
uniform vec3 u_csm_shift;    // this camera from that one
uniform vec4 u_csm_texel;    // a texel's size in each (world)
uniform mat4 u_above_mat;    // (the same) -> the picture from straight above (layer 3)
uniform float u_above_texel;
// How much of the sky a point sees, roughly: none of it under a roof, a bridge or in a tunnel
// (anything of the track above it, from the picture from above), softened round the edges.
float sky_open(vec3 p, vec3 n) {
    if (u_csm_on <= 0.0) return 1.0;
    vec3 q = p + u_csm_shift + n * u_above_texel * 2.0;
    vec4 c = u_above_mat * vec4(q, 1.0);
    vec3 t = c.xyz * 0.5 + 0.5;
    vec2 off = abs(t.xy - 0.5);
    if (max(off.x, off.y) >= 0.5) return 1.0;
    float texel = 1.0 / float(textureSize(u_csm, 0).x);
    float a = 6.2831853 * fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    float sum = 0.0;
    for (int k = 0; k < 8; ++k) {
        float r = sqrt((float(k) + 0.5) / 8.0) * 8.0;
        float b = a + float(k) * 2.3999632;
        sum += texture(u_csm, vec4(t.xy + r * texel * vec2(cos(b), sin(b)), 4.0, t.z));
    }
    // (towards the picture's edge: open)
    return mix(sum / 8.0, 1.0, smoothstep(0.4, 0.5, max(off.x, off.y)));
}
float csm_at(int i, vec3 q, vec3 n) {
    // (looked up from off the surface, the further the more the sun grazes it, so that it does not
    // shade itself; in place of a slope-scaled offset in the shadow map, which pushed the walls the
    // sun grazes back past the walls they meet: a lit strip along the join)
    // Only half a texel of it along the normal: the rest towards the sun, which moves where the
    // point is looked up in the picture not at all, only how near the sun it seems. All of it along
    // the normal moved the shadows across the ground by many texels, more in each cascade than in
    // the one before (a low sun: some hundreds of units in the far ones), so they jumped about as
    // the camera came nearer and a nearer cascade took over.
    vec3 l = normalize(vec3(u_sun.x, max(u_sun.y, 0.05), u_sun.z));
    float ndl = abs(dot(n, l));
    float slope = sqrt(max(1.0 - ndl * ndl, 0.0)) / max(ndl, 0.05);
    vec4 c = u_csm_mat[i] * vec4(q + (n * 0.5 + l * min(1.0 + 2.5 * slope, 12.0)) * u_csm_texel[i], 1.0);
    vec3 t = c.xyz * 0.5 + 0.5;
    if (any(lessThan(t.xy, vec2(0.0))) || any(greaterThan(t.xy, vec2(1.0)))) return 1.0;
    float texel = 1.0 / float(textureSize(u_csm, 0).x);
    // (the same taps for every pixel, and more of them: turned per pixel, 8 left a fine diagonal
    // hatching over the penumbras, crawling as the mill wheel's shadow moved)
    float sum = 0.0;
    // (the outermost taps first: all lit or all dark, and so are those between)
    for (int k = 15; k >= 0; --k) {
        if (k == 10 && (sum <= 0.0 || sum >= 5.0)) return sum / 5.0;
        float r = sqrt((float(k) + 0.5) / 16.0) * 1.5;
        float b = float(k) * 2.3999632;
        sum += texture(u_csm, vec4(t.xy + r * texel * vec2(cos(b), sin(b)), float(i), t.z));
    }
    return sum / 16.0;
}
float sun_shadow(vec3 p, vec3 n, float dist) {
    if (u_csm_on <= 0.0) return 1.0;
    vec3 q = p + u_csm_shift;
    for (int i = 0; i < 4; ++i) {
        float end = u_csm_end[i];
        if (dist >= end) continue;
        float s = csm_at(i, q, n);
        // (towards its far end: into the next one, or into none)
        float edge = (dist - end * 0.85) / (end * 0.15);
        if (edge > 0.0) s = mix(s, i < 3 ? csm_at(i + 1, q, n) : 1.0, edge);
        return s;
    }
    return 1.0;
}
#else
float sun_shadow(vec3 p, vec3 n, float dist) { return 1.0; }
float sky_open(vec3 p, vec3 n) { return 1.0; }
#endif
)" R"(
// (ours) The lamps: the glowing parts of the emission maps, each a rectangle that lights what is in
// front of it as much as it fills of its view (the exact light of a diffuse rectangle, cut at the
// surface's horizon). A grid over the track lists the lamps that reach each of its cells.
#ifdef LAMPS
uniform sampler2D u_ldata;    // 4 texels a lamp: its middle (world) and reach; its half sides (2); its light
uniform isampler2D u_lcell;   // each cell: where its lamps start in the list, how many; the floodlights that reach it (a bit each)
uniform isampler2D u_llist;   // the cells' lamps
vec4 lamp_texel(int i) { return texelFetch(u_ldata, ivec2(i & 1023, i >> 10), 0); }
// (one edge of the polygon as seen from the point: its angle over its sine, times their cross, over 2 pi)
vec3 edge_light(vec3 a, vec3 b) {
    float x = dot(a, b), y = abs(x);
    float v = (0.8543985 + (0.4965155 + 0.0145206 * y) * y) / (3.4175940 + (4.1616724 + y) * y);
    float t = x > 0.0 ? v : 0.5 * inversesqrt(max(1.0 - x * x, 1e-7)) - v;
    return cross(a, b) * t;
}
const float kLampFill = 0.38;
#ifdef LATTICE
uniform sampler3D u_lattice;  // (kLatticeFs)
uniform vec4 u_box[64];
flat in int v_box_of;         // the object's (-1: none)
vec4 lattice_texel(vec3 t, int k) { return texture(u_lattice, vec3(t.xy, (t.z + float(k * 6)) / 42.0)); }
vec3 lattice_at(vec3 w, vec3 n) {
    vec4 box = u_box[v_box_of];
    vec3 t = clamp((w - box.xyz) / box.w * 0.5 + 0.5, 0.0, 1.0) * vec3(7.0, 5.0, 7.0) + 0.5;
    t = vec3(t.x / 8.0, (t.z + float(v_box_of * 8)) / 512.0, t.y);
    vec4 c0 = lattice_texel(t, 0), c1 = lattice_texel(t, 1), c2 = lattice_texel(t, 2), c3 = lattice_texel(t, 3);
    vec4 c4 = lattice_texel(t, 4), c5 = lattice_texel(t, 5), c6 = lattice_texel(t, 6);
    vec3 sum = c0.rgb * n.x + c1.rgb * n.y + c2.rgb * n.z + c3.rgb * (n.x * n.x) + c4.rgb * (n.y * n.y) + c5.rgb * (n.z * n.z);
    return max(sum + vec3(c0.a, c1.a, c2.a) * (n.x * n.y) + vec3(c3.a, c4.a, c5.a) * (n.x * n.z) + c6.rgb * (n.y * n.z), 0.0);
}
#endif
vec3 lamps_at(vec3 p, vec3 n, bool cards) {
    if (u_lgrid_n.x <= 0) return vec3(0.0);
    vec3 w = p + u_cam_world;
#ifdef LATTICE
    if (v_box_of >= 0) return lattice_at(w, n);
#endif
    ivec2 c = ivec2(floor((w.xz - u_lgrid.xy) * u_lgrid.z));
    if (any(lessThan(c, ivec2(0))) || any(greaterThanEqual(c, u_lgrid_n))) return vec3(0.0);
    ivec2 range = texelFetch(u_lcell, c, 0).rg;
    vec3 sum = vec3(0.0);
    for (int k = 0; k < range.y; ++k) {
        int j = range.x + k;
        int i = texelFetch(u_llist, ivec2(j & 1023, j >> 10), 0).r * 4;
        vec4 m = lamp_texel(i);
        vec3 d = m.xyz - w;
        float dd = dot(d, d), rr = m.w * m.w;
        if (dd >= rr) continue;
        vec3 a1 = lamp_texel(i + 1).xyz, a2 = lamp_texel(i + 2).xyz;
        if (dot(cross(a1, a2), d) >= 0.0) continue;  // (behind it)
        vec3 nn = n;
        if (cards && dot(nn, d) < 0.0) nn = -nn;
        // (and some of its light back off all that it lights: the walls beside it, the ceiling
        // over it; as from a point, softly whichever way the surface faces)
        vec3 front = cross(a1, a2);
        float fl = length(front), area4 = fl * 4.0, id = inversesqrt(max(dd, 1.0));
        float out_of = max(-dot(front, d), 0.0) * id / fl;  // (the cosine at the lamp)
        float fill = kLampFill * area4 * out_of / (3.14159265 * (dd + area4)) * (0.6 + 0.4 * dot(nn, d) * id);
        float direct = 0.0;
        if (dd > 16.0 * (dot(a1, a1) + dot(a2, a2))) {
            // (far off for its size: as from a point)
            direct = area4 * out_of * max(dot(nn, d), 0.0) * id / (3.14159265 * dd);
        } else {
            vec3 q[4] = vec3[4](d - a1 - a2, d + a1 - a2, d + a1 + a2, d - a1 + a2);
            vec3 poly[5];
            int np = 0;
            for (int e = 0; e < 4; ++e) {
                vec3 a = q[e], b = q[(e + 1) & 3];
                float da = dot(a, nn), db = dot(b, nn);
                if (da >= 0.0) { poly[np] = a; np++; }
                if ((da >= 0.0) != (db >= 0.0)) { poly[np] = a + (b - a) * (da / (da - db)); np++; }
            }
            if (np >= 3) {
                vec3 f = vec3(0.0);
                for (int e = 0; e < np; ++e) f += edge_light(normalize(poly[e]), normalize(poly[e + 1 < np ? e + 1 : 0]));
                direct = abs(dot(f, nn));
            }
        }
        // (to nothing at its reach, where it gives next to nothing)
        float x = dd / rr, win = clamp(1.0 - x * x, 0.0, 1.0);
        vec4 rgb = lamp_texel(i + 3);
        if (rgb.w > 0.0) win *= sqrt(pow(out_of, rgb.w));  // (ours) a beam (Lamp::focus; win is squared)
        sum += rgb.rgb * ((direct + fill) * win * win);
    }
    return sum;
}
#else
vec3 lamps_at(vec3 p, vec3 n, bool cards) { return vec3(0.0); }
#endif
)" R"(
// (ours) The floodlights (LIGHTS.TXT): spotlights, each with a shadow map of the track of its own,
// drawn once; on the track and on what moves alike. (Their light off what is round them: in the
// lightmap; what has none, a car: some of it as from a point.)
#ifdef FLOODS
uniform sampler2DArrayShadow u_flood;
uniform ivec2 u_floods;       // where they start in u_ldata (texels), how many (0: none)
uniform int u_flood_mask;     // those whose light gets into the picture (a bit each)
const float kFloodNear = 60.0;  // (as Impl::kFloodNear)
// (ours) The cars in the floodlights' light (Impl::draw_flood_cars): a square of the maps' last layer
// each (1, 2, 4 or 8 across: the fewer, the larger), seen from the middle of a row of floodlights (one that hangs from no row:
// from itself) and just wide enough for the car; the track's shadows are in the floodlight's own map,
// so these hold the cars only.
uniform vec4 u_ft[96];    // each: the way it looks, tan of half its view; across it, its near; where it looks from (world), how far its car's shadow can reach
uniform ivec4 u_ft_of[8]; // each floodlight's (a bit each)
uniform int u_ft_n;       // how many
float flood_cars(int mine, vec3 q0, vec3 at) {
    float lit = 1.0;
    ivec3 ts = textureSize(u_flood, 0);
    int across = u_ft_n <= 1 ? 1 : u_ft_n <= 4 ? 2 : u_ft_n <= 16 ? 4 : 8;  // (as Impl::draw_flood_cars)
    float part = 1.0 / float(across), layer = float(ts.z - 1), tile = float(ts.x) * part;
    for (int j = 0; j < u_ft_n && (mine >> j) != 0; ++j) {
        if (((mine >> j) & 1) == 0) continue;
        vec4 a = u_ft[j * 3], b = u_ft[j * 3 + 1], c = u_ft[j * 3 + 2];
        vec3 q = q0 + (at - c.xyz);  // (from where it looks from)
        float z = dot(q, a.xyz);
        if (z <= b.w || z >= c.w) continue;  // (nearer the light than the car, or past where its shadow ends)
        vec2 t = vec2(dot(q, b.xyz), dot(q, cross(a.xyz, b.xyz))) / (z * a.w) * 0.5 + 0.5;
        if (any(lessThan(t, vec2(0.0))) || any(greaterThan(t, vec2(1.0)))) continue;
        float depth = (c.w - c.w * b.w / z) / (c.w - b.w);
        vec2 corner = vec2(float(j % across), float(j / across)) * part;
        float s = 0.0;
        // (the outermost taps first: all lit or all dark, and so are those between)
        for (int i = 7; i >= 0; --i) {
            if (i == 3 && (s <= 0.0 || s >= 4.0)) { s *= 2.0; break; }
            float r = sqrt((float(i) + 0.5) / 8.0) * 1.5 / tile, ang = float(i) * 2.3999632;
            vec2 u = clamp(t + r * vec2(cos(ang), sin(ang)), vec2(0.5 / tile), vec2(1.0 - 0.5 / tile));
            s += texture(u_flood, vec4(corner + u * part, layer, depth));
        }
        lit *= s / 8.0;
    }
    return lit;
}
vec3 floods_at(vec3 p, vec3 n, bool cards, bool baked) {
    vec3 sum = vec3(0.0);
    vec3 w = p + u_cam_world;
    int mask = u_flood_mask;
    int cars_of = 0;      // (the cars' shadows last looked up: whose, and how lit; a row's lights share them)
    float cars_lit = 1.0;
    ivec2 c = ivec2(floor((w.xz - u_lgrid.xy) * u_lgrid.z));
    if (all(greaterThanEqual(c, ivec2(0))) && all(lessThan(c, u_lgrid_n))) mask &= texelFetch(u_lcell, c, 0).b;  // (those that reach the cell)
    for (int k = 0; k < u_floods.y && (mask >> k) != 0; ++k) {
        if ((mask & (1 << k)) == 0) continue;
        int i = u_floods.x + k * 4;
        vec4 at = lamp_texel(i), way = lamp_texel(i + 1);  // its middle, its reach; the way it shines, its focus
        vec3 d = at.xyz - w;
        float dd = dot(d, d), rr = at.w * at.w;
        if (dd >= rr) continue;
        float id = inversesqrt(max(dd, 1.0)), out_of = -dot(d, way.xyz) * id;
        vec4 side = lamp_texel(i + 2);                     // across it, tan of half its map's view
        float edge = inversesqrt(1.0 + side.w * side.w);   // (the cosine at the edge of its map's circle)
        if (out_of <= edge) continue;
        vec4 rgb = lamp_texel(i + 3);                      // its light times its area, its area
        vec3 nn = n;
        if (cards && dot(nn, d) < 0.0) nn = -nn;
        float ndl = dot(nn, d) * id;
        float direct = max(ndl, 0.0) / (3.14159265 * (dd + rgb.w)) * out_of;
        float fill = baked ? 0.0 : kLampFill * out_of / (3.14159265 * (dd + rgb.w)) * (0.6 + 0.4 * ndl);
        float x = dd / rr, win = 1.0 - x * x;
        float much = win * win * pow(out_of, way.w) * smoothstep(edge, mix(edge, 1.0, 0.15), out_of);
        if (direct > 0.0) {
            // (looked up from off the surface, the further the more the light grazes it: csm_at)
            float size = float(textureSize(u_flood, 0).x);
            float texel = 2.0 * side.w * dot(-d, way.xyz) / size;
            float slope = sqrt(max(1.0 - ndl * ndl, 0.0)) / max(ndl, 0.05);
            vec3 q = nn * (texel * (1.5 + min(1.5 * slope, 8.0)) + 4.0) - d;
            float z = dot(q, way.xyz);
            vec3 high = cross(way.xyz, side.xyz);
            vec2 t = vec2(dot(q, side.xyz), dot(q, high)) / (z * side.w) * 0.5 + 0.5;
            float depth = (at.w - at.w * kFloodNear / max(z, kFloodNear)) / (at.w - kFloodNear);
            float lit = 0.0;
            // (the outermost taps first: all lit or all dark, and so are those between)
            for (int s = 11; s >= 0; --s) {
                if (s == 6 && (lit <= 0.0 || lit >= 5.0)) { lit *= 12.0 / 5.0; break; }
                float r = sqrt((float(s) + 0.5) / 12.0) * 2.0 / size, b = float(s) * 2.3999632;
                lit += texture(u_flood, vec4(t + r * vec2(cos(b), sin(b)), float(k), depth));
            }
            direct *= lit / 12.0;
            if (lit > 0.0 && u_ft_n > 0) {
                int mine = u_ft_of[k >> 2][k & 3];
                if (mine != 0 && mine != cars_of) cars_of = mine, cars_lit = flood_cars(mine, q, at.xyz);
                if (mine != 0) direct *= cars_lit;
            }
        }
        sum += rgb.rgb * ((direct + fill) * much);
    }
    return sum;
}
#else
vec3 floods_at(vec3 p, vec3 n, bool cards, bool baked) { return vec3(0.0); }
#endif
// (ours) The track's baked light (core/light_bake.h): each triangle of the track mesh its patch of
// the lightmap, holding the lamps' light (with their shadows and a bounce) and the sky it sees.
#ifdef BAKED
uniform sampler2D u_bake;     // the lightmap: the lamps' light, the sky seen
uniform sampler2D u_charts;   // 3 texels a triangle: its patch's corner (world) and x; first way and y; second way and size
uniform int u_baked;
flat in int v_tri;
#ifdef PATCHES
uniform sampler2D u_patch;    // (ours) the animated lamps' patches (their light, colour 1)
uniform isampler2D u_pdata;   // the animated lamps' colours now (as floats' bits); per triangle its first entry, how many; the entries: lamp, x, y
uniform ivec2 u_pdata_at;     // where the triangles' and the entries' start (0: none)
ivec4 pdata(int i) { return texelFetch(u_pdata, ivec2(i & 1023, i >> 10), 0); }
#endif
// (n: the side seen; the back of a face has none)
vec4 baked_at(vec3 p, vec3 n) {
    if (u_baked == 0 || v_tri < 0) return vec4(-1.0);
    int i = v_tri * 3;
    vec4 r2 = texelFetch(u_charts, ivec2((i + 2) & 1023, (i + 2) >> 10), 0);
    if (r2.w <= 0.0) return vec4(-1.0);
    vec4 r0 = texelFetch(u_charts, ivec2(i & 1023, i >> 10), 0), r1 = texelFetch(u_charts, ivec2((i + 1) & 1023, (i + 1) >> 10), 0);
    if (dot(cross(r1.xyz, r2.xyz), n) <= 0.0) return vec4(-1.0);
    vec3 d = p + u_cam_world - r0.xyz;
    vec2 size = vec2(mod(r2.w, 4096.0), floor(r2.w / 4096.0));
    vec2 at = clamp(vec2(dot(d, r1.xyz), dot(d, r2.xyz)), vec2(0.5), size - 0.5);
    vec4 b = texture(u_bake, (at + vec2(r0.w, r1.w)) / vec2(textureSize(u_bake, 0)));
#ifdef PATCHES
    // (ours) the animated lamps' light here: each one's patch of the triangle times its colour now
    if (u_pdata_at.x > 0) {
        ivec4 ix = pdata(u_pdata_at.x + v_tri);
        for (int k = 0; k < ix.y; ++k) {
            ivec4 e = pdata(u_pdata_at.y + ix.x + k);
            vec3 rgb = intBitsToFloat(pdata(e.x).xyz);
            if (rgb == vec3(0.0)) continue;
            b.rgb += texture(u_patch, (at + vec2(e.yz)) / vec2(textureSize(u_patch, 0))).r * rgb;
        }
    }
#endif
    return b;
}
#else
vec4 baked_at(vec3 p, vec3 n) { return vec4(-1.0); }
#endif
)" R"(
// The light on a surface: the sky's and the ground's from all round, the sun's where it is not in a
// shadow (sun: how much of it gets here) and the lamps', with a gentle knee for the brightest.
// cards: transparent texels (leaves, fences): lit from either side.
// (baked: the lamps' light and the sky seen from the lightmap; a < 0: none)
// (ours) The cars' headlights (SceneFrame::headlights): spotlights, a soft edge between 12 and 28
// degrees off their way, as bright as a point's light (falling off softly near it) out to 1500, then
// more gently (nearer 1 / distance: the road well ahead lit), to nothing at their reach
// (--headlight-reach); a little of it whichever way the surface faces.
uniform int u_hl_n;
uniform vec4 u_hl[32];  // two each: where (from the camera), how bright; the way it shines, how far
#ifdef LIGHTING
uniform int u_hl_shadows;     // the first so many have shadow maps (Impl::draw_head_shadows)
uniform vec4 u_hl_side[16];   // across each; how much its shadows count (fading in and out)
uniform vec4 u_hl_map[16];    // its square in the shadow maps: corner, size (texels), layer
uniform int u_hl_wide;        // the filter: 5 texels across, or 3
const float kHeadNear = 20.0, kHeadTan = 0.57;  // (kHeadShadowNear, kHeadShadowTan)
float hl_tap(vec2 at, float layer, float z) { return texture(u_csm, vec4(at / float(textureSize(u_csm, 0).x), layer, z)); }
// How much of headlight i gets to a point: d towards it, ndl the surface's angle to it.
float hl_shadow(int i, vec3 d, vec3 n, float ndl, bool cards) {
    vec3 way = u_hl[i * 2 + 1].xyz, side = u_hl_side[i].xyz;
    vec4 map = u_hl_map[i];
    float reach = u_hl[i * 2 + 1].w;
    // (looked up from off the surface, the further the more the light grazes it: csm_at; a side turned
    // away from it too, so that nothing changes at once where a round body turns away)
    if (cards && ndl < 0.0) n = -n, ndl = -ndl;
    float texel = 2.0 * kHeadTan * dot(-d, way) / map.z;
    float slope = sqrt(max(1.0 - ndl * ndl, 0.0)) / max(ndl, 0.05);
    vec3 q = n * (texel * (1.5 + min(1.5 * slope, 8.0)) + 2.0) - d;
    float z = dot(q, way);
    if (z <= kHeadNear) return 1.0;
    vec2 uv = (vec2(dot(q, side), dot(q, cross(way, side))) / (z * kHeadTan) * 0.5 + 0.5) * map.z;
    if (any(lessThan(uv, vec2(3.0))) || any(greaterThan(uv, vec2(map.z - 3.0)))) return 1.0;
    uv += map.xy;
    float l = map.w;
    float depth = (reach - reach * kHeadNear / z) / (reach - kHeadNear);
    // Ignacio Castano's filter of The Witness, after Matt Pettineo's Shadows sample (MIT licence,
    // Copyright (c) 2016 MJP): a smooth one 5 texels across from nine filtered lookups,
    // or 3 across from four
    vec2 base = floor(uv + 0.5), s = uv + 0.5 - base;
    base -= 0.5;
    if (u_hl_wide == 0) {
        vec2 v0 = 3.0 - 2.0 * s, v1 = 1.0 + 2.0 * s, p0 = (2.0 - s) / v0 - 1.0, p1 = s / v1 + 1.0;
        return (hl_tap(base + p0, l, depth) * v0.x * v0.y + hl_tap(base + vec2(p1.x, p0.y), l, depth) * v1.x * v0.y +
                hl_tap(base + vec2(p0.x, p1.y), l, depth) * v0.x * v1.y + hl_tap(base + p1, l, depth) * v1.x * v1.y) / 16.0;
    }
    vec2 w0 = 4.0 - 3.0 * s, w2 = 1.0 + 3.0 * s;
    vec2 o0 = (3.0 - 2.0 * s) / w0 - 2.0, o1 = (3.0 + s) / 7.0, o2 = s / w2 + 2.0;
    float a = hl_tap(base + o0, l, depth), b = hl_tap(base + vec2(o2.x, o0.y), l, depth);
    float c = hl_tap(base + vec2(o0.x, o2.y), l, depth), e = hl_tap(base + o2, l, depth);
    float m = hl_tap(base + o1, l, depth);
    float all5 = a + b + c + e + m;
    if (all5 <= 0.0 || all5 >= 5.0) return all5 / 5.0;
    float sum = a * w0.x * w0.y + b * w2.x * w0.y + c * w0.x * w2.y + e * w2.x * w2.y + m * 49.0;
    sum += 7.0 * (hl_tap(base + vec2(o1.x, o0.y), l, depth) * w0.y + hl_tap(base + vec2(o0.x, o1.y), l, depth) * w0.x +
                  hl_tap(base + vec2(o2.x, o1.y), l, depth) * w2.x + hl_tap(base + vec2(o1.x, o2.y), l, depth) * w2.y);
    return sum / 144.0;
}
#endif
vec3 headlights_at(vec3 p, vec3 n, bool cards) {
    float sum = 0.0;
    for (int i = 0; i < u_hl_n; ++i) {
        vec4 at = u_hl[i * 2];
        vec3 d = at.xyz - p;
        float dd = dot(d, d);
        float reach2 = u_hl[i * 2 + 1].w * u_hl[i * 2 + 1].w;
        if (dd >= reach2) continue;
        vec3 l = d * inversesqrt(max(dd, 1.0));
        float spot = smoothstep(0.883, 0.978, -dot(l, u_hl[i * 2 + 1].xyz));  // (cos 28, cos 12 degrees)
        if (spot <= 0.0) continue;
        float ndl = dot(n, l);
        if (cards) ndl = abs(ndl);
        float lambert = clamp(ndl, 0.0, 1.0) * 0.75 + 0.25 * smoothstep(-0.2, 0.0, ndl);
        float x = dd / reach2, win = 1.0 - x * x;
        float far_on = 1.0 + max(sqrt(dd) - 1500.0, 0.0) / 2500.0;
        float much = spot * lambert * win * win * far_on * at.w / (dd + 250000.0);
#ifdef LIGHTING
        if (i < u_hl_shadows && much > 0.002) much *= mix(1.0, hl_shadow(i, d, n, dot(n, l), cards), u_hl_side[i].w);
#endif
        sum += much;
    }
    return sum * vec3(1.0, 0.94, 0.84);
}
vec3 light_at(vec3 p, vec3 n, float sun, float obj, bool sheltered, bool cards, vec4 baked, bool car) {
    float ndl = dot(n, u_sun);
    // (a car's side turned away from the sun is in its own body's shadow: as dark as its shadow on the
    // ground, which keeps half the sky's light off too)
    float amb_obj = car ? min(obj, smoothstep(-0.15, 0.1, ndl)) : obj;
    if (cards) ndl = 0.3 + 0.7 * abs(ndl);
#ifdef ALL_BAKED  // (track_baked_prog: what has no patch gets no lamps' light; the code for it alone costs a lot)
    float open = max(baked.a, 0.0);
    vec3 lamps = max(baked.rgb, 0.0);
#else
    float open = baked.a >= 0.0 ? baked.a : sheltered ? 0.0 : sky_open(p, n);
    vec3 lamps = baked.a >= 0.0 ? baked.rgb : lamps_at(p, n, cards);
#endif
    vec3 amb = mix(u_light_ground, u_light_sky, clamp(n.y * 0.5 + 0.5, 0.0, 1.0)) * mix(0.5, 1.0, open);
    // (what moves keeps some of the sky's light off what is under it too)
    vec3 l = (amb * mix(1.0, amb_obj, 0.5) + u_light_sun * max(ndl, 0.0) * sun * obj) * (1.0 - u_lamps_only);
    l += lamps * (1.0 - u_lamp_dim * open);  // (in the open the day outshines them)
    l += floods_at(p, n, cards, baked.a >= 0.0) * (1.0 - u_lamp_dim * open);
    if (u_hl_n > 0) l += headlights_at(p, n, cards) * (1.0 - u_lamp_dim * open);
    vec3 k = max(l - 0.9, 0.0);
    return min(l, vec3(0.9)) + k / (1.0 + k * 1.5);
}
vec3 g_light = vec3(1.0);

// (ours) The sun's sheen on the road: a broad highlight of a rough surface (GGX, Schlick's
// Fresnel, Kelemen's visibility), strongest seen towards the sun at a low angle; the painted
// lines a little smoother and shinier. Where a moving object's shadow falls, less of it.
vec3 road_sheen(vec3 col, float iz, bool line) {
    float d = 1.0 / iz;
    vec3 p = u_cam_to_world * vec3((u_proj.x - gl_FragCoord.x) * d / u_proj.z, (u_proj.y - gl_FragCoord.y) * d / u_proj.w, 128.0 - d);
    vec3 eye = u_cam_to_world * vec3(0.0, 0.0, 128.0);
    vec3 v = normalize(eye - p);
    // (the faces' own ways up leant well towards straight up: the pieces of road do not show as bands)
    vec3 n = u_cam_to_world * v_nz;
    if (dot(n, n) < 1e-12) return col;
    n = normalize(n);
    if (n.y < 0.0) n = -n;
    n = normalize(n + vec3(0.0, 3.0, 0.0));
    if (u_sun.y <= 0.0) return col;
    // a broad lobe about the sun's mirror image, a gentle rise at a low angle
    vec3 r = reflect(-v, n);
    float glow = pow(smoothstep(0.6, 1.0, dot(r, u_sun)), 2.0);  // (nothing beyond about 50 degrees)
    float grazing = 0.35 + 0.65 * pow(1.0 - max(dot(n, v), 0.0), 3.0);
    return col + vec3(1.0, 0.96, 0.88) * (1.0 + u_sun_shift) * glow * grazing * (line ? 0.5 : 0.45) * u_sheen * smoothstep(0.5, 1.0, g_lit);
}

// The sun seen in a mirror-like surface along r (world): its disc, small and far brighter than
// white, a glow round it and, the rougher the surface (0 glass .. 1 paint), a wider sheen.
vec3 sun_glint(vec3 r, float rough) {
    float c = dot(r, u_sun);
    if (c <= 0.0) return vec3(0.0);
    float disc = smoothstep(0.9997, 0.99992, c);                       // (about 1.4 degrees)
    float glow = pow(c, 2000.0) * 1.5 + pow(c, 300.0) * 0.5;
    float sheen = pow(c, 64.0);
    return vec3(1.0, 0.97, 0.9) * (1.0 + u_sun_shift) * (mix(disc * 6.0 + glow, disc * 2.0 + glow, rough) + sheen * mix(0.15, 1.0, rough));
}

// A car's surface (class rc: 1 paint, 2 glass, 3 wheels) with the world reflected in it (the
// cube) and the sun's highlight, by the angle it is seen at (Fresnel).
// gloss: how much of it the texture's gloss map lets through (white the most there is, black
// nothing), or -1 without one.
vec3 car_surface(vec3 col, int rc, float iz, float gloss) {
    bool mirrors = u_refl != 0;
#ifdef CAR_RAIN
    if ((!mirrors && u_wet <= 0.0) || rc == 0) return col;
#else
    if (!mirrors || rc == 0) return col;
#endif
    float d = 1.0 / iz;
    vec3 p = vec3((u_proj.x - gl_FragCoord.x) * d / u_proj.z, (u_proj.y - gl_FragCoord.y) * d / u_proj.w, -d);
    vec3 v = normalize(p);
    vec3 n = v_nz / iz;
    if (dot(n, n) < 1e-8) return col;
    n = normalize(n);
    // (seen from behind: the side towards the eye; or, the side seen known (4096), a smooth way
    // out leaning away from the eye at a narrow angle: leant back to no further than edge on)
    if (dot(n, v) > 0.0) n = (v_fill.w & 4096) != 0 ? normalize(n - v * (dot(n, v) + 0.01)) : -n;
#ifdef CAR_RAIN
    vec2 lean = vec2(0.0);  // where in the drop: right, up as it is seen
    vec3 sky_light = vec3(0.0), dry_n = n;
    float wet = min(u_wet, 1.0), film = 0.0;
    if (wet > 0.0) {
        if (rc != 3) {
            vec3 across, along;
            car_water(iz, d / u_proj.w, across, along);
            vec3 out_to = across * g_lean.x + along * g_lean.y;
            vec2 up = vec2(across.y, along.y), right = vec2(across.x, along.x);
            lean = vec2(dot(right, g_lean) / max(length(right), 1e-3), dot(up, g_lean) / max(length(up), 1e-3));
            n = normalize(n + out_to * 0.45 * max(g_bead, 0.6 * g_trail));
            if (dot(n, v) > -0.02) n = normalize(n - v * (dot(n, v) + 0.02));
            film = wet * (0.45 + 0.55 * g_film);
        } else {
            film = 0.4 * wet;
        }
        sky_light = vec3(0.60, 0.64, 0.68) * clamp(dot(g_light, vec3(0.34)), 0.12, 1.0);
        // (wet: the colour a little deeper, and even the matt parts shine)
        if (rc != 2) col *= 1.0 - 0.22 * film;
        if (gloss >= 0.0) gloss = max(gloss, 0.2 * film);
    }
    if (!mirrors && rc == 2) return col + (sky_light - col) * 0.35 * g_bead * smoothstep(-0.1, 0.8, -lean.y) + sky_light * 0.4 * g_hit;
#endif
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
    vec3 env = textureLod(u_cube, vec3(uv, float(face)), rc == 2 ? 0.0 : rc == 1 ? 1.0 : 2.0).rgb;
#ifdef CAR_RAIN
    if (!mirrors) env = sky_light * smoothstep(-0.2, 0.5, r.y);
#endif
    if (rc == 2) col = vec3(0.035, 0.04, 0.045);  // (dark glass: its texture is the original's painted reflection)
    float amount = rc == 1 ? u_refl_amount.x : rc == 2 ? u_refl_amount.y : u_refl_amount.z;
    // (squared: mid grey is about the paint's own amount, white the glass's)
    if (gloss >= 0.0) amount = u_refl_amount.y * gloss * gloss;
    float shine = gloss >= 0.0 ? clamp(gloss * 2.0, 0.0, 1.0) : 1.0;  // (the glancing angle's and the sun's share)
    float facing = clamp(dot(-v, n), 0.0, 1.0);
    // (Schlick: amount head on, more at a glancing angle. Paint and wheels (--fresnel): a clear
    // coat reflects little head on, so the colour shows, and the more the more glancing, up to
    // u_fresnel.y of it there)
    if (rc != 2) amount *= u_fresnel.x;
    float graze = pow(1.0 - facing, 5.0);
    float fresnel = amount + (1.0 - amount) * graze * (rc == 2 ? 1.0 : u_fresnel.y) * shine;
#ifdef CAR_RAIN
    if (!mirrors) fresnel = 0.0;
    if (wet > 0.0 && rc != 2) {
        // (the film of water: the sky in it, the more the more it faces up, and at a glancing angle)
        float up = max((u_cam_to_world * dry_n).y, 0.0);
        fresnel = max(fresnel, film * (0.02 + 0.05 * up + 0.25 * pow(1.0 - clamp(dot(-v, dry_n), 0.0, 1.0), 3.0)));
    }
    if (g_trail > 0.0) {
        // (clear water: the paint under it a little darker, and a faint line of light along one edge)
        col *= 1.0 - g_trail * (0.08 + 0.14 * smoothstep(-0.1, 0.6, g_lean.x));
        col += sky_light * 0.13 * g_trail * smoothstep(0.1, 0.6, -g_lean.x);
        fresnel = max(fresnel, 0.05 * g_trail);
    }
    if (g_bead > 0.0) {
        // (a drop: a small lens, the picture in it upside down: dark at its upper side, the sky's
        // light at its lower one; a dark rim)
        float r2 = dot(g_lean, g_lean);
        col *= 1.0 - g_bead * (0.5 * smoothstep(-0.1, 0.9, lean.y) + 0.22 * smoothstep(0.5, 1.0, r2));
        col += sky_light * 0.27 * g_bead * smoothstep(0.05, 0.75, -lean.y) * (1.0 - 0.6 * smoothstep(0.75, 1.0, r2));
        fresnel = max(fresnel, 0.08 * g_bead);
    }
#endif
    fresnel = clamp(fresnel, 0.0, 1.0);
    vec3 outc = mix(col, env, fresnel);
    // (paint and wheels: a clear coat over the colour; what the coat reflects lightens the paint
    // under it (screen) more than it replaces it, so dark surroundings leave the colour as it is)
    if (rc != 2) outc = mix(outc, 1.0 - (1.0 - col) * (1.0 - env * fresnel), 0.7);
    if (u_spec > 0.0) {
        vec3 s = sun_glint(r, rc == 2 ? 0.0 : 1.0) * u_spec * shine * (rc == 3 ? 0.2 : 1.0);
        outc += s * smoothstep(0.6, 1.0, g_lit);
    }
#ifdef CAR_RAIN
    if (g_bead > 0.0) {  // (the sky's own small highlight on it)
        vec2 h = lean - vec2(-0.2, 0.38);
        outc += sky_light * 0.85 * g_bead * exp(-dot(h, h) * 22.0);
        if (rc == 2) outc += sky_light * 0.3 * g_bead * smoothstep(0.0, 0.7, -lean.y);  // (its drops lean away from the sky: dark without)
    }
    outc += max(sky_light * 1.2 - outc, 0.0) * g_hit * 0.5;
#endif
    return outc;
}

)"
R"(
float dist_alpha(float d) { return clamp(log2(max(d, 32.0) / 32.0) / 12.0, 0.0, 0.996); }
#ifdef GLASS
// a probe's texture coordinates for a point h round its middle (half: half a texel of a face)
vec3 probe_uv(int probe, vec3 h, vec2 half_texel) {
    int face = 0;
    float best = 1e9;
    vec3 cf = vec3(0.0, 0.0, -1.0);
    vec3 n = normalize(h);
    for (int i = 0; i < 6; ++i) {
        vec3 c = u_face[i] * n;
        if (c.z < best) {
            best = c.z;
            face = i;
            cf = u_face[i] * h;
        }
    }
    // (each face is seen from 128 behind the middle)
    vec2 at = clamp(vec2(0.5) - 0.5 * cf.xy / (128.0 - cf.z), half_texel, 1.0 - half_texel);
    return vec3((at + vec2(face % 3, face / 3)) / vec2(3.0, 2.0), float(probe));
}
// The scenery's glass: the ray it reflects, followed from here through what the probe in front of it sees
// (its distances) to what it meets, so that windows with different probes show the same thing at the same place.
float probe_far(int probe, vec3 h) {
    float a = textureLod(u_probe_dist, probe_uv(probe, h, 0.5 / (vec2(textureSize(u_probe_dist, 0).xy) / vec2(3.0, 2.0))), 0.0).r;
    return a > 0.998 ? 17.0 : a * 12.0 + 5.0;
}
// (hit: the clearest place it meets something, sure: how clear that is. Where the distance jumps there, the ray
// may only go by behind something nearer to the probe: that fades into what is far away that way)
// rise: how fast the ray leaves the pane (what lies in its plane, its own frame, is not met)
void probe_ray(int probe, vec3 x, vec3 r, float rise, out vec3 hit, out float sure) {
    hit = x + r * 60000.0;
    sure = 0.0;
    float before = 0.0, t = 100.0;
    bool in_front = true;
    for (int k = 0; k < 36 && sure < 0.95; ++k) {
        vec3 h = x + r * t;
        bool front = length(h) < exp2(probe_far(probe, h));
        if (in_front && !front) {
            float a = before, b = t;
            for (int i = 0; i < 5; ++i) {
                float m = (a + b) * 0.5;
                vec3 q = x + r * m;
                if (length(q) < exp2(probe_far(probe, q))) a = m;
                else b = m;
            }
            h = x + r * b;
            float d = length(h) * 0.02;
            float s = 1.0 - smoothstep(0.3, 1.5, abs(probe_far(probe, h - r * d) - probe_far(probe, h + r * d)));
            s *= smoothstep(0.02, 0.05, (b * rise - 10.0) / length(h));
            if (s > sure) {
                sure = s;
                hit = h;
            }
        }
        in_front = front;
        before = t;
        t *= 1.18;
    }
}
vec4 probe_at(int probe, vec3 h) {
    return vec4(textureLod(u_probes, probe_uv(probe, h, vec2(1.5, 1.0) / vec2(textureSize(u_probes, 0).xy)), 0.0).rgb, probe_far(probe, h));
}
// facing: how squarely it is looked at (0: edge on); r: the way the ray goes; far: how far what it
// shows is (log2; the sky: 17). to_us: the pane's normal, in the camera's axes. False: none.
bool glass_ray(vec3 to_us, float iz, int probe, out vec3 env, out float facing, out vec3 r, out float far) {
    env = r = vec3(0.0);
    facing = far = 0.0;
    float d = 1.0 / iz;
    vec3 p = u_cam_to_world * vec3((u_proj.x - gl_FragCoord.x) * d / u_proj.z, (u_proj.y - gl_FragCoord.y) * d / u_proj.w, 128.0 - d);
    vec3 eye = u_cam_to_world * vec3(0.0, 0.0, 128.0);
    vec3 v = normalize(p - eye);
    vec3 n = u_cam_to_world * to_us;
    if (dot(n, n) < 1e-12) return false;
    n = normalize(n);
    if (dot(n, v) > 0.0) n = -n;
    r = reflect(v, n);
    vec3 x = p + u_probe_cam - texelFetch(u_probe_data, ivec2(probe, 0), 0).xyz, h;
    float sure;
    probe_ray(probe, x, r, dot(r, n), h, sure);
    vec4 seen = mix(probe_at(probe, x + r * 60000.0), probe_at(probe, h), sure);
    env = seen.rgb;
    far = seen.a;
    facing = clamp(dot(-v, n), 0.0, 1.0);
    return true;
}
vec3 glass(vec3 col, float gloss, float iz, int probe) {
    vec3 env, r;
    float facing, far;
    if (!glass_ray(v_nz, iz, probe, env, facing, r, far)) return col;
    // (its texture is mostly a painted reflection: what is left of that under the real one)
    float amount = 0.6 + 0.4 * pow(1.0 - facing, 5.0);
    vec3 o = mix(col, mix(col * 0.45, env, amount), gloss);
    if (u_spec > 0.0) o += sun_glint(r, 0.0) * u_spec * gloss * smoothstep(0.6, 1.0, g_lit);
    return o;
}
// A pane of glass one looks through (Mode::Darken): what it reflects, and how much of what is behind it
// that takes away (a). Clear glass reflects little head on and much at a glancing angle.
const float kPaneShine = 0.5;  // (all of it, times this: StOo's taste)
vec4 pane(float iz, int probe) {
    vec3 env, r;
    float facing, far;
    if (!glass_ray(v_izs, iz, probe, env, facing, r, far)) return vec4(0.0);
    float amount = kPaneShine * (0.14 + 0.86 * pow(1.0 - facing, 5.0));
    vec3 o = env * amount;
    // (the sun in it, where the probe sees the sky that way)
    if (u_spec > 0.0) o += sun_glint(r, 0.0) * u_spec * kPaneShine * smoothstep(15.5, 16.5, far);
    return vec4(o, amount);
}
#endif

)"
R"(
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
    vec2 uv = v_plain != 0 ? v_uv : v_uvz / v_iz;
    vec2 uvn = uv / v_layer;
    vec2 gx = dFdx(uvn) * u_grad_scale, gy = dFdy(uvn) * u_grad_scale;

    float iz = v_plain != 0 ? gl_FragCoord.w : v_iz;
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
    float diz = iz;
    if (mode != 3 && v_izs.x > 0.0 && any(lessThan(v_w, vec3(0.0)))) {
        // (past an edge: no nearer than the edge there)
        vec3 k = max(v_w, vec3(0.0));
        diz = min(iz, dot(k, v_izs) / (k.x + k.y + k.z));
    }
    float tz = bias != 0.0 ? diz / max(1e-3, 1.0 - bias * diz) : diz;
    // pixels past the polygon's own edges (sealing): as if a little further away
    if ((flags & 2) != 0 && any(lessThan(v_w, vec3(0.0)))) tz *= 0.995;
    // a pane of glass lies in the plane of its frame (MAP5's box by the start), and goes over it
    if (mode == 3) tz *= 1.004;
    // below the ground: on it (a little of the distance kept, so that nearer faces still win)
    // (no further than it takes: seen at a low angle the ground is a long way nearer, and what is between
    // must still hide the car)
    if (v_ground > tz) tz = 1.0 / max(mix(1.0 / v_ground, 1.0 / tz, 0.02), max(1.0 / tz - 200.0, 1.0));
    float dz = u_true_depth != 0 ? iz : tz;
    if ((flags & 8192) != 0) dz /= 1.0 + u_back_off * dz;  // (a car's face seen from behind: further off than it is)
    gl_FragDepth = depth_value(dz);
    if (u_mask != 0) {  // (drawn again: where it is what shows, half a step of depth to spare)
        gl_FragDepth += 0.5 / 131072.0;
        if (u_mask == 2) {  // (ours) the SSAO's: the solid faces, not the holes of the see-through
            if (mode >= 3) discard;
            // (and how much it glows: its emission map's colour or full brightness, its glow map's;
            // that much of it is left out of the SSAO)
            float glows = 0.0;
            if ((flags & 4) != 0) {
                vec2 bu = uv;
                if ((flags & 1) != 0) bu = clamp(bu, vec2(0.0), size - vec2(1.0 / 256.0));
                else bu -= size * floor(bu / size);
                if (mode == 1 && sample_group(group, vec3(bu / v_layer, float(layer)), gx, gy).a < 0.5) discard;
                if (v_emit >= 0.0) {
                    vec4 e = sample_group(group, vec3(bu / v_layer, v_emit), gx, gy);
                    glows = max(e.a, max(e.r, max(e.g, e.b)));
                }
                if (v_bloom >= 0.0) {
                    vec4 b = sample_group(group, vec3(bu / v_layer, v_bloom), gx, gy);
                    glows = max(glows, max(b.r, max(b.g, b.b)) * b.a);
                }
            }
            o_add = vec4(iz, 1.0, clamp(glows, 0.0, 1.0), 0.0);
            o_mul = vec4(0.0);
            return;
        }
        o_add = vec4(iz, 1.0, 0.0, 0.0);
        o_mul = vec4(0.0);
        return;
    }
    if (u_bloom != 0) {  // (ours, drawn again: its glow map where it is what shows, as the mask)
        gl_FragDepth += 0.5 / 131072.0;
        if ((flags & 65536) != 0) {  // (ours) a floodlight's disc: its light's colour
            int p = int(v_fill2.w);
            o_add = vec4(vec3((p >> 16) & 255, (p >> 8) & 255, p & 255) / 255.0 * 1.5 * (1.0 - fog), 1.0);
            o_mul = vec4(0.0);
            return;
        }
        if (v_bloom < 0.0 || mode >= 2 || (flags & 4) == 0) discard;
        vec2 bu = uv;
        if ((flags & 1) != 0) bu = u_linear != 0 ? clamp(bu, vec2(0.5), size - vec2(0.5)) : clamp(bu, vec2(0.0), size - vec2(1.0 / 256.0));
        else bu -= size * floor(bu / size);
        if (mode == 1 && sample_group(group, vec3(bu / v_layer, float(layer)), gx, gy).a < 0.5) discard;
        o_add = vec4(sample_faded(group, vec3(bu / v_layer, v_bloom), gx, gy).rgb * (1.0 - fog), 1.0);
        o_mul = vec4(0.0);
        return;
    }

#ifdef AGAIN  // (track_again_prog: for those two passes alone)
    o_add = o_mul = vec4(0.0);
#else
    if (u_depth_only != 0) {  // (covering the samples that all of what follows would, by its alpha)
        o_mul = vec4(0.0);
        if (mode >= 3) {
            o_add = vec4(0.0);
            return;
        }
        o_add = vec4(1.0);
        bool shows_race = u_screen.z > 0 && group == u_screen.x && layer >= u_screen.y && layer < u_screen.y + u_screen.z;
        if (mode != 1 || (flags & 4) == 0 || shows_race) return;
        if ((flags & 1) != 0) uv = u_linear != 0 ? clamp(uv, vec2(0.5), size - vec2(0.5)) : clamp(uv, vec2(0.0), size - vec2(1.0 / 256.0));
        else uv -= size * floor(uv / size);
        float a = sample_group(group, vec3(uv / v_layer, float(layer)), gx, gy).a;
        if (u_a2c != 0) {
            o_add.a = clamp((a - 0.5) / max(fwidth(a), 1e-4) + 0.5, 0.0, 1.0);
            if (o_add.a <= 0.0) discard;
        } else if (a < 0.5) {
            discard;
        }
        return;
    }

    vec3 fog_rgb = fog > 0.0 ? sky_color(gl_FragCoord.xy) : vec3(0.0);
#ifdef SHADOWS
    if (u_shadows > 0) {
        float sd = 1.0 / iz;
        vec3 sp = u_cam_to_world * vec3((u_proj.x - gl_FragCoord.x) * sd / u_proj.z, (u_proj.y - gl_FragCoord.y) * sd / u_proj.w, 128.0 - sd);
        vec3 sn = cross(dFdx(sp), dFdy(sp));
        sn = dot(sn, sn) > 1e-12 ? normalize(sn) : vec3(0.0, 1.0, 0.0);
        if (dot(sn, sp) > 0.0) sn = -sn;
        if ((flags & 2048) != 0 && sn.y < 0.0) sn = -sn;
        if (mode < 3 && v_shadow != -2) g_lit = sun_light(sp, sn, sd);
    }
#endif
    g_light = vec3(g_lit);
    if (u_lighting > 0.0 && mode != 3) {  // (a pane of glass: what is behind it is lit already)
        float ld = 1.0 / iz;
        mat3 c2w = u_sky_dir != 0 ? u_sky_face[v_face] : u_cam_to_world;
        vec3 lp = c2w * vec3((u_proj.x - gl_FragCoord.x) * ld / u_proj.z, (u_proj.y - gl_FragCoord.y) * ld / u_proj.w, 128.0 - ld);
        vec3 dn = cross(dFdx(lp), dFdy(lp));
        vec3 ln = v_plain != 0 ? v_nz : v_nz / iz;
        ln = dot(ln, ln) > 1e-12 ? c2w * ln : dn;
        ln = dot(ln, ln) > 1e-12 ? normalize(ln) : vec3(0.0, 1.0, 0.0);
        if ((flags & 4096) == 0 && dot(ln, c2w * vec3(0.0, 0.0, 128.0) - lp) < 0.0) ln = -ln;  // (the side towards the eye)
        if ((flags & 2048) != 0 && ln.y < 0.0) ln = -ln;  // (or the upper one: ground seen from under it)
        // (see-through cards, lit from either side: their shadows looked up off the side towards
        // the sun, else a card turned away from it shadows itself in bands)
        // (a car's faces with see-through texels, the wheel arches' and the like, are its body, not cards)
        // (a wall with a few holes, its battlements', is no card: its side away from the sun is in shade)
        bool cards = mode == 1 && ((flags >> 5) & 3) == 0 && (flags & 16384) == 0;
        // (looked up only where it is seen: on what faces the sun and is not in a moving object's shadow
        // already, or has its highlight)
        bool shiny = (u_sheen > 0.0 && (flags & 256) != 0) || (u_spec > 0.0 && (flags & (96 | 128)) != 0);
        float sun = g_lit > 0.0 && (cards || shiny || dot(ln, u_sun) > 0.0) ? sun_shadow(lp, cards && dot(ln, u_sun) < 0.0 ? -ln : ln, ld - 128.0) : 1.0;
        vec3 lit = light_at(lp, ln, sun, g_lit, (flags & 1024) != 0, cards, baked_at(lp, ln), ((flags >> 5) & 3) != 0);
        g_light = mix(g_light, lit, u_lighting);
        g_lit *= mix(1.0, sun, u_lighting);  // (the highlights: none in a shadow)
    }

    o_mul = vec4(0.0);
    if (mode == 3) {  // darken: a pane of glass (fading out with the fog)
        vec4 shine = vec4(0.0);
#ifdef GLASS
        if (u_probe_n > 0 && v_shadow <= -10) shine = pane(iz, -10 - v_shadow);
#endif
        o_add = vec4((u_darken_add * (1.0 - shine.a) + shine.rgb) * (1.0 - fog), 0.0);
        o_mul = vec4(mix(u_darken_mul * (1.0 - shine.a), vec3(1.0), fog), 1.0);
        return;
    }
    float far_alpha = 1.0;
    if (u_dist != 0) far_alpha = dist_alpha(length(vec3((u_proj.x - gl_FragCoord.x) / iz / u_proj.z, (u_proj.y - gl_FragCoord.y) / iz / u_proj.w, 128.0 - 1.0 / iz)));
    int rc = (flags >> 5) & 3;
    if (mode == 2 || (flags & 4) == 0) {  // flat
        vec3 flat_rgb = texelFetch(u_palette, ivec2(int(v_fill2.w), 0), 0).rgb;
        if ((flags & 32768) != 0) {  // (ours) the floodlights' rig: its own colour
            int p = int(v_fill2.w);
            flat_rgb = vec3((p >> 16) & 255, (p >> 8) & 255, p & 255) / 255.0;
            if ((flags & 65536) != 0) {  // (a lamp's disc: at full brightness, whatever the light)
                o_add = vec4(mix(flat_rgb, fog_rgb, fog), 1.0);
                return;
            }
        }
        vec3 flat_surface = car_surface(mix(flat_rgb, vec3(0.75), u_lamps_only) * g_light, rc, iz, -1.0);
        if (u_sheen > 0.0 && (flags & 256) != 0) flat_surface = road_sheen(flat_surface, iz, (flags & 512) != 0);
        if ((flags & 131072) != 0) flat_surface = vec3(0.0);  // (a wheel from its inner side)
        o_add = vec4(mix(flat_surface, fog_rgb, fog), u_dist != 0 ? far_alpha : 1.0);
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
    vec4 c = sample_faded(group, vec3(uv / v_layer, float(layer)), gx, gy);
    // (ours) the live screen: the picture of the race across the material, lit by itself
    bool screen = u_screen.z > 0 && group == u_screen.x && layer >= u_screen.y && layer < u_screen.y + u_screen.z;
    if (screen) {
        vec2 k = v_layer / size;
        c = vec4(textureGrad(u_screen_pic, uv / size, gx * k, gy * k).rgb, 1.0);
    }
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
    float gloss = (flags & 128) == 0 ? -1.0 : v_fill2.w < 0.0 ? 0.0 : sample_group(group, vec3(uv / v_layer, v_fill2.w), gx, gy).r;  // (its layer, where a flat polygon has its colour)
    vec3 surface = car_surface(mix(c.rgb, vec3(0.75), u_lamps_only) * (screen ? vec3(1.0) : g_light), rc, iz, gloss);
    if (u_lighting > 0.0 && v_emit >= 0.0 && !screen) {
        // (its emission map: those texels glow in their own colour, whatever the light; its alpha,
        // the full-brightness map: those show the texture's own colour, unlit)
        vec4 e = sample_faded(group, vec3(uv / v_layer, v_emit), gx, gy);
        surface = mix(surface, max(surface, e.rgb) + e.rgb * 0.25, u_lighting);
        surface = mix(surface, c.rgb, e.a * u_lighting);
    }
#ifdef GLASS
    if (rc == 0 && gloss > 0.02 && u_probe_n > 0 && v_shadow <= -10 && !screen) surface = glass(surface, gloss, iz, -10 - v_shadow);
#endif
    if (u_sheen > 0.0 && (flags & 256) != 0) surface = road_sheen(surface, iz, (flags & 512) != 0);
    // (ours) a wheel from its inner side: black, not its rim over again (the rear wheels have no top
    // half, so that side shows over them as the car leans)
    if ((flags & 131072) != 0) surface = vec3(0.0);
    o_add = vec4(mix(surface, fog_rgb, fog), u_dist != 0 ? far_alpha : alpha);
#endif
}
)";

// (ours) The motion blur: each pixel of the road (the mask: its 1 / z times how much of the pixel
// it covers, and that) is drawn as the average of the road along the way it moved on the screen
// since the last picture, so many taps a pixel, a little offset from one pixel to the next.
constexpr const char* kBlurFs = R"(#version 330 core
flat in int v_face;
uniform sampler2D u_color, u_mask;
uniform mat3 u_rot;         // the camera's space now -> then
uniform vec3 u_shift;
uniform vec4 u_proj, u_proj_prev;  // cx, cy, fx, fy
uniform float u_scale, u_max;      // the movement's share blurred; the longest in pixels
uniform int u_taps;
uniform vec2 u_size;
out vec4 o_color;
void main() {
    ivec2 px = ivec2(gl_FragCoord.xy);
    vec4 c = texelFetch(u_color, px, 0);
    vec2 m = texelFetch(u_mask, px, 0).rg;
    o_color = c;
    if (m.g < 0.01) return;
    float d = m.g / max(m.r, 1e-12);
    vec3 p = vec3((u_proj.x - gl_FragCoord.x) * d / u_proj.z, (u_proj.y - gl_FragCoord.y) * d / u_proj.w, 128.0 - d);
    vec3 q = u_rot * p + u_shift;
    float dq = 128.0 - q.z;
    if (dq < 16.0) return;
    vec2 then = vec2(u_proj_prev.x - q.x * u_proj_prev.z / dq, u_proj_prev.y - q.y * u_proj_prev.w / dq);
    vec2 v = (gl_FragCoord.xy - then) * u_scale;
    float len = length(v);
    if (len < 0.75) return;
    if (len > u_max) v *= u_max / len;
    float jitter = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    vec3 sum = c.rgb;
    float w = 1.0;
    for (int i = 0; i < u_taps; ++i) {
        vec2 s = gl_FragCoord.xy + v * ((float(i) + jitter) / float(u_taps) - 0.5);
        if (texelFetch(u_mask, clamp(ivec2(s), ivec2(0), ivec2(u_size) - 1), 0).g > 0.5) {
            sum += textureLod(u_color, s / u_size, 0.0).rgb;
            w += 1.0;
        }
    }
    o_color = vec4(mix(c.rgb, sum / w, clamp(m.g, 0.0, 1.0)), c.a);
}
)";

// (ours) SSAO: how much of what is round each pixel of the track (the mask: its 1 / z, 1 where it
// shows) hides it, from the track's own depths. Samples over the half sphere off its face, within
// u_radius (world units), turned pixel by pixel; those behind something nearer count, less the
// further that is from the pixel.
constexpr const char* kAoFs = R"(#version 330 core
flat in int v_face;
uniform sampler2D u_mask;
uniform vec4 u_proj;  // cx, cy, fx, fy
uniform vec2 u_size;
uniform float u_radius, u_bias, u_far, u_power;
uniform int u_samples;
out vec4 o_color;
float dist_at(ivec2 q) {
    vec2 m = texelFetch(u_mask, clamp(q, ivec2(0), ivec2(u_size) - 1), 0).rg;
    return m.g > 0.5 && m.r > 0.0 ? 1.0 / m.r : -1.0;
}
vec3 pos(vec2 s, float d) { return vec3((u_proj.x - s.x) * d / u_proj.z, (u_proj.y - s.y) * d / u_proj.w, -d); }
vec3 side(vec3 p, float d, vec2 at, vec2 step, float d1, float d0, vec3 none) {
    // (towards the neighbour nearer in depth: not across an edge)
    if (d1 > 0.0 && (d0 <= 0.0 || abs(d1 - d) <= abs(d0 - d))) return pos(at + step, d1) - p;
    if (d0 > 0.0) return p - pos(at - step, d0);
    return none;
}
void main() {
    ivec2 px = ivec2(gl_FragCoord.xy);
    float d = dist_at(px);
    if (d <= 0.0 || d > u_far) { o_color = vec4(1.0); return; }
    vec2 at = gl_FragCoord.xy;
    vec3 p = pos(at, d);
    vec3 ex = side(p, d, at, vec2(1.0, 0.0), dist_at(px + ivec2(1, 0)), dist_at(px - ivec2(1, 0)), vec3(-1.0, 0.0, 0.0));
    vec3 ey = side(p, d, at, vec2(0.0, 1.0), dist_at(px + ivec2(0, 1)), dist_at(px - ivec2(0, 1)), vec3(0.0, -1.0, 0.0));
    vec3 n = cross(ex, ey);
    n = dot(n, n) > 1e-20 ? normalize(n) : vec3(0.0, 0.0, 1.0);
    if (dot(n, p) > 0.0) n = -n;  // (the side towards the eye)
    float a = 6.2831853 * fract(52.9829189 * fract(dot(at, vec2(0.06711056, 0.00583715))));
    vec3 tt = normalize(abs(n.y) < 0.9 ? cross(n, vec3(0.0, 1.0, 0.0)) : cross(n, vec3(1.0, 0.0, 0.0)));
    vec3 bb = cross(n, tt);
    vec3 t2 = tt * cos(a) + bb * sin(a), b2 = bb * cos(a) - tt * sin(a);
    float occ = 0.0;
    for (int i = 0; i < u_samples; ++i) {
        float fi = (float(i) + 0.5) / float(u_samples);
        float phi = float(i) * 2.39996323;
        float r = sqrt(fi);
        vec3 h = t2 * (cos(phi) * r) + b2 * (sin(phi) * r) + n * sqrt(1.0 - fi);
        float len = u_radius * mix(0.1, 1.0, fract(fi * 7.31 + a * 0.159));
        vec3 s = p + h * len;
        float sz = -s.z;
        if (sz < 16.0) continue;
        vec2 sp = vec2(u_proj.x - s.x * u_proj.z / sz, u_proj.y - s.y * u_proj.w / sz);
        if (any(lessThan(sp, vec2(0.0))) || any(greaterThanEqual(sp, u_size))) continue;
        float sd = dist_at(ivec2(sp));
        if (sd <= 0.0) continue;
        if (sz - sd > u_bias) occ += clamp(u_radius / max(abs(d - sd), 1e-3), 0.0, 1.0);
    }
    float ao = clamp(1.0 - occ / float(u_samples), 0.0, 1.0);
    ao = mix(ao, 1.0, smoothstep(u_far * 0.6, u_far, d));
    o_color = vec4(pow(ao, u_power));
}
)";
// (ours) The SSAO blurred (4 x 4, not across depth) and put on the picture: its colour times it,
// none where it glows (by as much as its emission, full-brightness or glow maps say), less where
// the picture is bright (lamps, lit windows)
constexpr const char* kAoApplyFs = R"(#version 330 core
flat in int v_face;
uniform sampler2D u_ao, u_mask, u_color;
uniform vec2 u_size;
uniform float u_strength, u_keep;
uniform int u_show;
out vec4 o_color;
float dist_at(ivec2 q) {
    vec2 m = texelFetch(u_mask, clamp(q, ivec2(0), ivec2(u_size) - 1), 0).rg;
    return m.g > 0.5 && m.r > 0.0 ? 1.0 / m.r : -1.0;
}
void main() {
    ivec2 px = ivec2(gl_FragCoord.xy);
    vec4 c = texelFetch(u_color, px, 0);
    float d = dist_at(px);
    float ao = 1.0;
    if (d > 0.0) {
        float sum = 0.0, wsum = 0.0;
        for (int y = -2; y < 2; ++y)
            for (int x = -2; x < 2; ++x) {
                ivec2 q = clamp(px + ivec2(x, y), ivec2(0), ivec2(u_size) - 1);
                float sd = dist_at(q);
                if (sd <= 0.0) continue;
                float w = exp(-abs(sd - d) / (0.01 * d + 4.0));
                sum += texelFetch(u_ao, q, 0).r * w;
                wsum += w;
            }
        if (wsum > 0.0) ao = sum / wsum;
    }
    if (u_show != 0) { o_color = vec4(vec3(ao), 1.0); return; }
    float lum = dot(c.rgb, vec3(0.3, 0.59, 0.11));
    // (what glows (its emission, full-brightness or glow map) left out by as much as it glows)
    float glows = texelFetch(u_mask, px, 0).b;
    float k = u_strength * (1.0 - glows) * (1.0 - u_keep * smoothstep(0.45, 0.9, lum));
    o_color = vec4(c.rgb * mix(1.0, ao, k), c.a);
}
)";

// (ours) The lamps' glow (brake lights, and the headlights marked in _glow maps): a soft halo and a
// short streak across about each lit lamp in its colour, as a camera's lens makes of a bright lamp,
// depth-tested a little in front of the lamp.
constexpr const char* kGlowVs = R"(#version 330 core
uniform vec4 u_gl[64];   // x, y (pixels), 1 / depth, radius (pixels)
uniform vec4 u_gc[64];   // colour times strength
uniform vec2 u_size;
flat out int v_id;
out vec2 v_q;            // from the middle, in radii
void main() {
    int id = gl_VertexID / 6, k = gl_VertexID % 6;
    vec2 c = vec2((k == 1 || k == 2 || k == 4) ? 1.0 : -1.0, (k == 2 || k == 4 || k == 5) ? 1.0 : -1.0);
    vec2 ext = vec2(5.0, 2.0);
    v_q = c * ext;
    v_id = id;
    vec2 p = u_gl[id].xy + v_q * u_gl[id].w;
    gl_Position = vec4(p / u_size * 2.0 - 1.0, 0.0, 1.0);
}
)";
constexpr const char* kGlowFs = R"(#version 330 core
uniform vec4 u_gl[64];
uniform vec4 u_gc[64];
uniform vec4 u_gk[64];   // its hot middle's colour times strength
flat in int v_id;
in vec2 v_q;
out vec4 o_color;
float depth_value(float tz) {
    float steps = floor(log2(max(tz, exp2(-40.0))) * 1386.64);
    return (steps + 60000.0) / 131072.0;
}
void main() {
    float r = length(v_q);
    float glow = exp(-r * 1.5) * 0.9 + exp(-r * 0.6) * 0.3;
    float streak = exp(-abs(v_q.y) * 4.0) * exp(-abs(v_q.x) * 0.55) * 0.45;
    float edge = 1.0 - smoothstep(0.75, 1.0, max(abs(v_q.x) / 5.0, abs(v_q.y) / 2.0));
    vec3 core = u_gk[v_id].rgb * exp(-r * 3.0) * 0.6;
    vec3 c = (u_gc[v_id].rgb * (glow + streak) + core) * edge;
    gl_FragDepth = depth_value(u_gl[v_id].z);
    o_color = vec4(c, 1.0);
}
)";

// (ours) The headlights' lens flares (set_headlight_flares): about each headlight that faces the
// camera a white-hot middle, a halo, a long thin streak across and a few rays at a slant, as a
// camera's lens makes of a bright lamp in the dark. How much of each lamp shows is the last
// picture's occlusion query of a square about it (kHeadTestFs, at the lamp's depth).
constexpr const char* kHeadTestVs = R"(#version 330 core
uniform vec4 u_rect;  // x0, y0, x1, y1 (-1..1)
void main() {
    gl_Position = vec4((gl_VertexID & 1) != 0 ? u_rect.z : u_rect.x, (gl_VertexID & 2) != 0 ? u_rect.w : u_rect.y, 0.0, 1.0);
}
)";
constexpr const char* kHeadTestFs = R"(#version 330 core
uniform float u_tz;   // the lamp's 1 / depth
out vec4 o_color;
float depth_value(float tz) {
    float steps = floor(log2(max(tz, exp2(-40.0))) * 1386.64);
    return (steps + 60000.0) / 131072.0;
}
void main() {
    gl_FragDepth = depth_value(u_tz);
    o_color = vec4(0.0);
}
)";
constexpr const char* kHeadFlareVs = R"(#version 330 core
uniform vec4 u_hf[32];   // x, y (pixels), its strength, radius (pixels)
uniform vec2 u_size;
flat out int v_id;
out vec2 v_q;            // from the middle, in radii
const vec2 kExt = vec2(18.0, 8.0);
void main() {
    int id = gl_VertexID / 6, k = gl_VertexID % 6;
    vec2 c = vec2((k == 1 || k == 2 || k == 4) ? 1.0 : -1.0, (k == 2 || k == 4 || k == 5) ? 1.0 : -1.0);
    v_q = c * kExt;
    v_id = id;
    vec2 p = u_hf[id].xy + v_q * u_hf[id].w;
    gl_Position = vec4(p / u_size * 2.0 - 1.0, 0.0, 1.0);
}
)";
constexpr const char* kHeadFlareFs = R"(#version 330 core
uniform vec4 u_hf[32];
flat in int v_id;
in vec2 v_q;
out vec4 o_color;
const vec2 kExt = vec2(18.0, 8.0);
float ray(vec2 q, float a, float width, float len) {
    vec2 u = vec2(cos(a), sin(a));
    float along = abs(dot(q, u)), across = abs(dot(q, vec2(-u.y, u.x)));
    return exp(-across / (width * (1.0 + along * 0.12))) * exp(-along / len);
}
void main() {
    vec2 q = v_q;
    float r = length(q);
    // the white-hot middle and its halo
    float core = exp(-r * r * 1.4);
    float halo = exp(-r * 1.1) * 0.45 + exp(-r * 0.45) * 0.12;
    // the long thin streak across, thinning towards its ends, and the slanting rays
    float streak = exp(-abs(q.y) * 5.0 / (1.0 + abs(q.x) * 0.06)) * exp(-abs(q.x) * 0.17) * 0.85;
    float rays = (ray(q, 0.36, 0.1, 3.6) + ray(q, -0.36, 0.1, 3.6)) * 0.6 + (ray(q, 1.25, 0.08, 1.2) + ray(q, -1.25, 0.08, 1.2)) * 0.25;
    float edge = 1.0 - smoothstep(0.7, 1.0, max(abs(q.x) / kExt.x, abs(q.y) / kExt.y));
    vec3 c = vec3(1.0) * core * 1.3 + vec3(0.82, 0.9, 1.0) * halo + vec3(0.7, 0.8, 1.0) * (streak + rays);
    o_color = vec4(c * edge * u_hf[v_id].z, 1.0);
}
)";

// (ours) The sun's flare: where its disc shows (an occlusion query of a square of it at the sky's
// depth), and over the picture a glow round it, a streak across and ghosts along the line from it
// through the middle of the screen, as a camera's lens would make them.
constexpr const char* kSunTestVs = R"(#version 330 core
uniform vec4 u_rect;  // x0, y0, x1, y1 (-1..1)
void main() {
    gl_Position = vec4((gl_VertexID & 1) != 0 ? u_rect.z : u_rect.x, (gl_VertexID & 2) != 0 ? u_rect.w : u_rect.y, 0.0, 1.0);
}
)";
constexpr const char* kSunTestFs = R"(#version 330 core
out vec4 o_color;
void main() {
    gl_FragDepth = 0.0;  // (the sky's: only where nothing was drawn)
    o_color = vec4(0.0);
}
)";
constexpr const char* kFlareFs = R"(#version 330 core
flat in int v_face;
uniform vec2 u_sun;     // its middle, in pixels
uniform vec2 u_size;
uniform float u_amount; // how much of it shows, times the strength
uniform vec3 u_sun_shift;  // the sun's colour against the usual one, less 1 (0: the usual)
out vec4 o_color;
vec3 ghost(vec2 p, vec2 at, float r, vec3 tint) {
    float d = length(p - at) / r;
    return tint * (smoothstep(1.0, 0.75, d) * (0.4 + 0.6 * d * d) + smoothstep(1.25, 1.0, d) * smoothstep(0.9, 1.0, d) * 0.6);
}
void main() {
    vec2 p = gl_FragCoord.xy;
    float s = u_size.y;
    vec2 axis = u_size * 0.5 - u_sun;
    vec2 q = (p - u_sun) / s;
    float r = length(q);
    // the bloom: a bright middle, a glow and a wide veil
    vec3 c = vec3(1.0, 0.93, 0.8) * (1.0 + u_sun_shift) * (exp(-r * 60.0) * 0.9 + exp(-r * 14.0) * 0.35 + exp(-r * 3.5) * 0.12);
    // rays round it and a streak across
    float a = atan(q.y, q.x);
    c += vec3(1.0, 0.95, 0.85) * (1.0 + u_sun_shift) * pow(abs(cos(a * 6.0)), 40.0) * exp(-r * 12.0) * 0.25;
    c += vec3(0.85, 0.9, 1.0) * exp(-abs(q.y) * 400.0) * exp(-abs(q.x) * 2.5) * 0.35;
    // the ghosts, fainter the further the sun is from the middle
    float far = clamp(length(axis) / (0.6 * length(u_size)), 0.0, 1.0);
    vec3 g = ghost(p, u_sun + axis * 0.45, s * 0.018, vec3(0.35, 0.55, 0.3));
    g += ghost(p, u_sun + axis * 0.7, s * 0.045, vec3(0.25, 0.35, 0.5));
    g += ghost(p, u_sun + axis * 1.15, s * 0.03, vec3(0.5, 0.35, 0.2));
    g += ghost(p, u_sun + axis * 1.45, s * 0.09, vec3(0.18, 0.28, 0.35));
    g += ghost(p, u_sun + axis * 1.9, s * 0.055, vec3(0.4, 0.25, 0.35));
    g += ghost(p, u_sun + axis * 2.3, s * 0.14, vec3(0.12, 0.2, 0.16));
    c += g * 0.35 * (1.0 - 0.6 * far);
    o_color = vec4(c * u_amount, 1.0);
}
)";

// The sky: the background panorama (or the sky colour) under everything, as
// Renderer::draw_background_rows works it out for each pixel.
// (ours) The bloom (_bloom glow maps): the glow drawn beside the picture made smaller and softer
// step by step (each a half of the last: four taps about the middle and the middle), then larger
// again, each step's added to the one above (eight taps on a wider ring), and the largest added
// onto the picture.
constexpr const char* kBloomDownFs = R"(#version 330 core
uniform sampler2D u_src;
uniform vec2 u_src_size, u_dst_size;
out vec4 o_color;
void main() {
    vec2 uv = gl_FragCoord.xy / u_dst_size, h = 1.0 / u_src_size;
    vec3 s = texture(u_src, uv).rgb * 4.0;
    s += texture(u_src, uv + vec2(-h.x, -h.y)).rgb + texture(u_src, uv + vec2(h.x, -h.y)).rgb;
    s += texture(u_src, uv + vec2(-h.x, h.y)).rgb + texture(u_src, uv + vec2(h.x, h.y)).rgb;
    o_color = vec4(s / 8.0, 1.0);
}
)";
constexpr const char* kBloomUpFs = R"(#version 330 core
uniform sampler2D u_src;
uniform vec2 u_src_size, u_dst_size;
uniform float u_gain;
out vec4 o_color;
void main() {
    vec2 uv = gl_FragCoord.xy / u_dst_size, h = 1.0 / u_src_size;
    vec3 s = texture(u_src, uv + vec2(-2.0 * h.x, 0.0)).rgb + texture(u_src, uv + vec2(2.0 * h.x, 0.0)).rgb;
    s += texture(u_src, uv + vec2(0.0, -2.0 * h.y)).rgb + texture(u_src, uv + vec2(0.0, 2.0 * h.y)).rgb;
    s += (texture(u_src, uv + vec2(-h.x, -h.y)).rgb + texture(u_src, uv + vec2(h.x, -h.y)).rgb) * 2.0;
    s += (texture(u_src, uv + vec2(-h.x, h.y)).rgb + texture(u_src, uv + vec2(h.x, h.y)).rgb) * 2.0;
    o_color = vec4(s / 12.0 * u_gain, 1.0);
}
)";
constexpr const char* kSkyVs = R"(#version 330 core
flat out int v_face;
void main() {
    v_face = FACE;
#ifdef LAYERED
    gl_Layer = FACE;
#endif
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
    std::shared_ptr<const TexturePack> backdrop_pack;  // (its replacement's, made at the picture's size)
    int backdrop_w = 0, backdrop_h = 0;
    // the uniforms both scene programs have (the triangles' and the track mesh's)
    struct SceneLoc {
        GLint u_size = -1, u_darken_mul = -1, u_darken_add = -1, u_fade = -1, u_true_depth = -1, u_grad_scale = -1, u_bias_add = -1, u_back_off = -1, u_depth_only = -1;
        GLint u_linear = -1, u_fog = -1, u_a2c = -1;
        GLint u_dist = -1, u_probe_n = -1, u_probe_cam = -1, u_screen = -1;
        GLint u_shadows = -1, u_shadow_c = -1, u_shadow_x = -1, u_shadow_y = -1, u_shadow_l = -1, u_shadow_pixel = -1, u_self_shadow = -1;
        GLint u_refl = -1, u_refl_amount = -1, u_fresnel = -1, u_proj = -1, u_cam_to_world = -1, u_face = -1, u_sun = -1, u_spec = -1, u_wet = -1, u_wet_time = -1, u_wet_down = -1, u_wet_n = -1, u_wet_at = -1, u_wet_car = -1, u_sheen = -1, u_sun_shift = -1;
        GLint u_lamps_only = -1, u_lamp_dim = -1, u_lighting = -1, u_light_sun = -1, u_light_sky = -1, u_light_ground = -1, u_cam_world = -1, u_lgrid = -1, u_lgrid_n = -1, u_baked = -1, u_pdata_at = -1, u_floods = -1, u_flood_mask = -1, u_ft = -1, u_ft_of = -1, u_ft_n = -1;
        GLint u_hl_n = -1, u_hl = -1, u_hl_shadows = -1, u_hl_side = -1, u_hl_map = -1, u_hl_wide = -1, u_box = -1;
        GLint u_csm_mat = -1, u_csm_end = -1, u_csm_shift = -1, u_csm_texel = -1, u_csm_on = -1, u_above_mat = -1, u_above_texel = -1;
        void find(GLuint p) {
            u_hl_n = gl::GetUniformLocation(p, "u_hl_n");
            u_hl = gl::GetUniformLocation(p, "u_hl");
            u_hl_shadows = gl::GetUniformLocation(p, "u_hl_shadows");
            u_hl_side = gl::GetUniformLocation(p, "u_hl_side");
            u_hl_map = gl::GetUniformLocation(p, "u_hl_map");
            u_hl_wide = gl::GetUniformLocation(p, "u_hl_wide");
            u_box = gl::GetUniformLocation(p, "u_box");
            if (u_box >= 0) gl::Uniform1i(gl::GetUniformLocation(p, "u_lattice"), kLatticeUnit);
            u_above_mat = gl::GetUniformLocation(p, "u_above_mat");
            u_above_texel = gl::GetUniformLocation(p, "u_above_texel");
            u_lighting = gl::GetUniformLocation(p, "u_lighting");
            u_lamps_only = gl::GetUniformLocation(p, "u_lamps_only");
            u_lamp_dim = gl::GetUniformLocation(p, "u_lamp_dim");
            u_light_sun = gl::GetUniformLocation(p, "u_light_sun");
            u_sun_shift = gl::GetUniformLocation(p, "u_sun_shift");
            u_light_sky = gl::GetUniformLocation(p, "u_light_sky");
            u_light_ground = gl::GetUniformLocation(p, "u_light_ground");
            u_cam_world = gl::GetUniformLocation(p, "u_cam_world");
            u_lgrid = gl::GetUniformLocation(p, "u_lgrid");
            u_lgrid_n = gl::GetUniformLocation(p, "u_lgrid_n");
            gl::Uniform1i(gl::GetUniformLocation(p, "u_ldata"), kLampUnit);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_lcell"), kLampUnit + 1);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_llist"), kLampUnit + 2);
            u_baked = gl::GetUniformLocation(p, "u_baked");
            gl::Uniform1i(gl::GetUniformLocation(p, "u_bake"), kBakeUnit);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_charts"), kBakeUnit + 1);
            u_pdata_at = gl::GetUniformLocation(p, "u_pdata_at");
            gl::Uniform1i(gl::GetUniformLocation(p, "u_patch"), kPatchUnit);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_pdata"), kPatchUnit + 1);
            u_floods = gl::GetUniformLocation(p, "u_floods");
            u_flood_mask = gl::GetUniformLocation(p, "u_flood_mask");
            u_ft = gl::GetUniformLocation(p, "u_ft");
            u_ft_of = gl::GetUniformLocation(p, "u_ft_of");
            u_ft_n = gl::GetUniformLocation(p, "u_ft_n");
            gl::Uniform1i(gl::GetUniformLocation(p, "u_flood"), kFloodUnit);
            u_csm_mat = gl::GetUniformLocation(p, "u_csm_mat");
            u_csm_end = gl::GetUniformLocation(p, "u_csm_end");
            u_csm_on = gl::GetUniformLocation(p, "u_csm_on");
            u_csm_shift = gl::GetUniformLocation(p, "u_csm_shift");
            u_csm_texel = gl::GetUniformLocation(p, "u_csm_texel");
            gl::Uniform1i(gl::GetUniformLocation(p, "u_csm"), kCsmUnit);
            u_size = gl::GetUniformLocation(p, "u_size");
            u_darken_mul = gl::GetUniformLocation(p, "u_darken_mul");
            u_darken_add = gl::GetUniformLocation(p, "u_darken_add");
            u_fade = gl::GetUniformLocation(p, "u_fade");
            u_true_depth = gl::GetUniformLocation(p, "u_true_depth");
            u_bias_add = gl::GetUniformLocation(p, "u_bias_add");
            u_back_off = gl::GetUniformLocation(p, "u_back_off");
            u_depth_only = gl::GetUniformLocation(p, "u_depth_only");
            u_grad_scale = gl::GetUniformLocation(p, "u_grad_scale");
            u_linear = gl::GetUniformLocation(p, "u_linear");
            u_fog = gl::GetUniformLocation(p, "u_fog");
            u_a2c = gl::GetUniformLocation(p, "u_a2c");
            u_refl = gl::GetUniformLocation(p, "u_refl");
            u_dist = gl::GetUniformLocation(p, "u_dist");
            u_probe_n = gl::GetUniformLocation(p, "u_probe_n");
            u_probe_cam = gl::GetUniformLocation(p, "u_probe_cam");
            gl::Uniform1i(gl::GetUniformLocation(p, "u_probe_of"), kProbeOfUnit);
            u_screen = gl::GetUniformLocation(p, "u_screen");
            gl::Uniform1i(gl::GetUniformLocation(p, "u_screen_pic"), kScreenUnit);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_probe_data"), kProbeDataUnit);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_probe_dist"), kProbeDistUnit);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_probes"), kProbeUnit);
            u_shadows = gl::GetUniformLocation(p, "u_shadows");
            u_shadow_c = gl::GetUniformLocation(p, "u_shadow_c");
            u_shadow_x = gl::GetUniformLocation(p, "u_shadow_x");
            u_shadow_y = gl::GetUniformLocation(p, "u_shadow_y");
            u_shadow_l = gl::GetUniformLocation(p, "u_shadow_l");
            u_shadow_pixel = gl::GetUniformLocation(p, "u_shadow_pixel");
            u_self_shadow = gl::GetUniformLocation(p, "u_self_shadow");
            gl::Uniform1i(gl::GetUniformLocation(p, "u_shadow_map"), kShadowUnit);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_shadow_test"), kShadowTestUnit);
            if (const GLint at = gl::GetUniformLocation(p, "u_spiral"); at >= 0) {
                float spiral[128];
                for (int k = 0; k < 64; ++k) {
                    const float r = std::sqrt(float(k) + 0.5f), b = float(k) * 2.3999632f;
                    spiral[k * 2] = r * std::cos(b), spiral[k * 2 + 1] = r * std::sin(b);
                }
                gl::Uniform2fv(at, 64, spiral);
            }
            gl::Uniform1i(gl::GetUniformLocation(p, "u_shadow_cells"), kShadowCellUnit);
            u_refl_amount = gl::GetUniformLocation(p, "u_refl_amount");
            u_fresnel = gl::GetUniformLocation(p, "u_fresnel");
            u_proj = gl::GetUniformLocation(p, "u_proj");
            u_cam_to_world = gl::GetUniformLocation(p, "u_cam_to_world");
            u_face = gl::GetUniformLocation(p, "u_face");
            u_sun = gl::GetUniformLocation(p, "u_sun");
            u_spec = gl::GetUniformLocation(p, "u_spec");
            u_wet = gl::GetUniformLocation(p, "u_wet");
            u_wet_time = gl::GetUniformLocation(p, "u_wet_time");
            u_wet_down = gl::GetUniformLocation(p, "u_wet_down");
            u_wet_n = gl::GetUniformLocation(p, "u_wet_n");
            u_wet_at = gl::GetUniformLocation(p, "u_wet_at");
            u_wet_car = gl::GetUniformLocation(p, "u_wet_car");
            u_sheen = gl::GetUniformLocation(p, "u_sheen");
            gl::Uniform1i(gl::GetUniformLocation(p, "u_cube"), kCubeUnit);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_pano"), 3);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_palette"), 0);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_shade"), 1);
            for (int g = 0; g < kMaxGroups; ++g) {
                const std::string name = "u_tex" + std::to_string(g);
                gl::Uniform1i(gl::GetUniformLocation(p, name.c_str()), kFirstGroupUnit + g);
            }
        }
    };
    SceneLoc loc;
    // The track mesh (core/track_mesh.h): its program, and what it holds in buffer textures
    GLuint track_prog = 0;
    // (the same without what lights and colours it, much quicker: what is drawn again for the motion
    // blur's mask and the bloom)
    GLuint track_again_prog = 0;
    // The reflections' cube, half its faces a picture (draw_cube): asked for (set_cube_halves), how many
    // pictures of it there have been since it last had to be all, its size and where it was then
    bool cube_halves = false;
    unsigned cube_count = 0;
    int cube_was_w = 0;
    decltype(TrackMesh::serial) cube_was_serial{};
    float cube_was[3]{};
    GLint layer_from[3] = {-1, -1, -1};  // u_face_from: the sky's, the track's, the moving objects'
    SceneLoc track_loc;
    struct MeshLoc {
        GLint view = -1, cam = -1, lens = -1, slack = -1, anim = -1, mask = -1;
        void find(GLuint p) {
            mask = gl::GetUniformLocation(p, "u_mask");
            view = gl::GetUniformLocation(p, "u_view6");
            cam = gl::GetUniformLocation(p, "u_cam");
            lens = gl::GetUniformLocation(p, "u_lens");
            slack = gl::GetUniformLocation(p, "u_slack");
            anim = gl::GetUniformLocation(p, "u_anim");
            gl::Uniform1i(gl::GetUniformLocation(p, "u_tris"), kMeshUnit);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_parts"), kMeshUnit + 1);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_mats"), kMeshUnit + 2);
        }
    };
    MeshLoc track_mesh_loc;
    SceneLoc track_again_loc;
    MeshLoc track_again_mesh_loc;
    GLint track_again_bloom = -1;
    // The track once its light is baked: the same without the lamps' light worked out in the shader
    GLuint track_baked_prog = 0;
    SceneLoc track_baked_loc;
    MeshLoc track_baked_mesh_loc;
    // The cube's faces in one go (draw_cube): the sky and the mesh with the vertex shader choosing
    // the layer, where the driver can do that
    GLuint layer_track_prog = 0, layer_sky_prog = 0;
    SceneLoc layer_loc;
    MeshLoc layer_mesh_loc;
    GLuint cube_all_fbo = 0, cube_all_depth = 0;
    // Moving objects (SceneFrame::objects): programs for the picture and for the cube's layers, all of
    // their meshes one after another in a buffer texture, the frame's parts and the list of what to draw
    GLuint object_prog = 0, layer_object_prog = 0;
    SceneLoc object_loc, layer_object_scene_loc;
    struct ObjectLoc {
        GLint view = -1, shift = -1, lens = -1, anim = -1, first = -1, ground = -1;
        void find(GLuint p) {
            view = gl::GetUniformLocation(p, "u_view6");
            shift = gl::GetUniformLocation(p, "u_shift");
            lens = gl::GetUniformLocation(p, "u_lens");
            anim = gl::GetUniformLocation(p, "u_anim");
            first = gl::GetUniformLocation(p, "u_first");
            ground = gl::GetUniformLocation(p, "u_ground");
            gl::Uniform1i(gl::GetUniformLocation(p, "u_mats"), kMeshUnit + 2);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_tris"), kMeshUnit + 3);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_parts"), kMeshUnit + 4);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_list"), kMeshUnit + 5);
        }
    };
    ObjectLoc object_obj_loc, layer_object_loc;
    GLuint object_buf[3]{}, object_tex[3]{};  // meshes, parts, list
    std::map<uint64_t, uint32_t> object_first;  // ObjectMesh::serial -> its first triangle
    std::vector<float> object_tris;
    std::vector<std::array<int32_t, 2>> object_list;
    struct ListRange {
        GLint first = 0;
        GLsizei count = 0;
    };
    ListRange list_plain, list_cube, list_shadow;  // (triangles)
    struct CarRange {
        ListRange under, body;
        float dist = 0;
    };
    std::vector<CarRange> list_cars;  // the cars in view, far to near
    // The scenery's glass: where it is (of the mesh and materials as they are), and its probes
    bool glass_ok = false, glass_on = false, probing = false;
    bool glass_stale = true;
    uint64_t glass_serial = 0;
    std::vector<std::array<float, 6>> glass_points;
    std::vector<int> glass_tris;  // their numbers in the mesh's buffer (the panes after the rest)
    size_t glass_all = 0;         // how many that has
    const TrackMesh* glass_mesh = nullptr;
    const TrackMesh* glass_mesh_now = nullptr;  // the last picture's
    GLuint probe_tex = 0, probe_fbo = 0, probe_data_tex = 0;
    int probe_n = 0, probe_w = 0, probe_h = 0;
    bool probe_small = false;                    // compressed (S3TC: an eighth)
    GLuint probe_enc_tex = 0, probe_enc_prog = 0, probe_enc_buf = 0;  // one compressed, on its way
    GLint probe_enc_size = -1;
    GLuint probe_of_tex = 0, probe_of_buf = 0;   // each triangle's
    GLuint probe_dist_tex = 0, probe_dist_prog = 0;
    void find_glass(const TrackMesh& mesh) {
        if (!glass_stale && glass_mesh == &mesh && glass_mesh_serial == mesh.serial) return;
        glass_stale = false;
        glass_mesh = &mesh;
        glass_mesh_serial = mesh.serial;
        glass_points.clear();
        glass_tris.clear();
        ++glass_serial;
        probe_n = 0;
        const size_t step = size_t(TrackMesh::kTriTexels) * 4;
        const float* last = nullptr;
        const auto add = [&](const float* v, size_t number) {
            const float* o = mesh.parts.data() + size_t(v[19]) * size_t(TrackMesh::kPartTexels) * 4;
            glass_points.push_back({o[0] + (v[0] + v[4] + v[8]) / 3, o[1] + (v[1] + v[5] + v[9]) / 3, o[2] + (v[2] + v[6] + v[10]) / 3, -v[16], -v[17], -v[18]});
            // (the two triangles of one face: both at the face's middle, so that they get the same probe)
            if (last && last[19] == v[19] && last[20] == v[20] && last[16] * v[16] + last[17] * v[17] + last[18] * v[18] > 0.999f) {
                int shared = 0;
                for (int a = 0; a < 12; a += 4)
                    for (int b = 0; b < 12; b += 4) shared += v[a] == last[b] && v[a + 1] == last[b + 1] && v[a + 2] == last[b + 2];
                if (shared == 2) {
                    auto &p = glass_points[glass_points.size() - 2], &q = glass_points.back();
                    for (size_t c = 0; c < 3; ++c) p[c] = q[c] = (p[c] + q[c]) / 2;
                    v = nullptr;  // (a pair: the next begins a new one)
                }
            }
            last = v;
            glass_tris.push_back(int(number));
        };
        const size_t solid = mesh.tri_count();
        for (size_t t = 0; t < solid; ++t) {
            const float* v = mesh.tris.data() + t * step;
            const int mi = int(v[20]);
            if (mi >= 0 && size_t(mi) < entries.size() && entries[size_t(mi)].gloss_layer >= 0) add(v, t);
        }
        for (size_t t = 0; t < mesh.pane_count(); ++t) add(mesh.panes.data() + t * step, solid + t);
        glass_all = solid + mesh.pane_count();
    }
    uint64_t glass_mesh_serial = 0;
    // (for the program in use; cube: a face of the cubes, which keeps distances in alpha; on: the glass)
    void glass_uniforms(const SceneLoc& l, const SceneFrame& f, bool cube, bool on) {
        gl::Uniform1i(l.u_dist, cube ? 1 : 0);
        if (l.u_probe_n < 0) return;
        const int n = on && glass_on && probe_tex ? probe_n : 0;
        gl::Uniform1i(l.u_probe_n, n);
        if (!n) return;
        gl::Uniform3f(l.u_probe_cam, float(f.cam->x), float(f.cam->y), float(f.cam->z));
        gl::ActiveTexture(GLenum(GL_TEXTURE0 + kProbeDataUnit));
        glBindTexture(GL_TEXTURE_2D, probe_data_tex);
        gl::ActiveTexture(GLenum(GL_TEXTURE0 + kProbeOfUnit));
        glBindTexture(GL_TEXTURE_BUFFER, probe_of_tex);
        gl::ActiveTexture(GL_TEXTURE0);
    }
    // (ours) The lighting (set_lighting): the sun's shadow cascades of the track, and the lamps the
    // emission maps make.
    float lighting = 0;
    bool lamps_only = false;  // (to look at) only the lamps' light, on grey
    float ambient[3] = {1.0f, 1.0f, 1.0f};  // (ours, set_ambient) the track's light from all round, times this
    GLuint csm_prog = 0, csm_fbo = 0, csm_tex = 0;
    GLint csm_mat_loc = -1, csm_cam_loc = -1, csm_anim_loc = -1;
    bool csm_ready = false;
    float csm_mat[(kCascades + 1) * 16]{}, csm_texel[kCascades + 1]{};  // (and the picture from above)
    double csm_ref[3]{};  // the camera they were drawn from
    // (the last picture's: whose turn it was among those drawn in turn, -1 none yet, and what it saw)
    int csm_turn = -1;
    decltype(TrackMesh::serial) csm_serial{};
    float csm_sun[3]{}, csm_way[3]{};
    double csm_k = 0;
    // The lamps (the emission maps' glowing parts): rectangles on the track's faces, each lighting
    // what is in front of it; and a grid over the track (x, z) listing those that reach each cell.
    struct Lamp {
        double c[3], a1[3], a2[3];  // its middle, its half sides (a1 x a2: its front)
        float rgb[3];               // its light: as bright as the emission map, times kLampGain
        double reach;               // (from its middle) where it gives next to nothing
        double focus = 0;           // a beam (BakeLamp::focus; 0: none)
        int anim = -1;              // (ours) an animated lamp's number (anim_lamps), -1: always on
        double lift = 0;            // (ours) BakeLamp::lift
        int flood = -1;             // (ours) its shadow map's layer (floods), -1: none (baked, or live without shadows)
    };
    // (ours) The floodlights' shadow maps: the track's depths from each, drawn when the lamps are
    // found (the track or its textures changed).
    static constexpr double kFloodNear = 60.0;  // (as in the shader)
    struct Flood {
        double at[3], way[3], side[3];
        double reach, tan;  // (of half its map's view: to where it gives 1/500 of its middle)
        int row;            // its rig's bar (-1: none)
    };
    std::vector<Flood> floods;
    bool floods_ok = false;     // the shader has them
    bool floods_stale = false;  // (their maps: to draw)
    GLuint flood_tex = 0, flood_fbo = 0;
    int flood_size = 0, flood_layers = 0;
    int floods_at = 0;          // (u_floods.x)
    // (ours) the cars in their light: a square each in their maps' last layer (draw_flood_cars)
    static constexpr int kFloodTiles = 32;          // (as in the shader: at most 8 across, 4 down)
    static constexpr float kFloodCarsReach = 9000.0f;  // (the cars this near the camera)
    int ft_lights = 3;  // (set_flood_car_shadows) of how many lights a car casts a shadow at most (0: none)
    int ft_n = 0;
    float ft_data[kFloodTiles * 12]{};
    GLint ft_of[kMaxFloods]{};  // (each floodlight's squares, a bit each)
    // (ours) the animated emission maps' lamps: on in the frames of their material showing the
    // picture they were found in (as the texture's frame is picked: material_frame)
    struct AnimLamp {
        size_t lamp;               // in lamps
        int32_t word;              // the placement's animation word
        std::vector<uint8_t> on;   // per frame of the material
        float rgb[3];
    };
    std::vector<AnimLamp> anim_lamps;
    std::vector<uint8_t> anim_lamps_on;  // (as uploaded: 2 unknown)
    static constexpr double kLampGain = 13.0;  // (the emission maps hold lamps far brighter than white)
    // (ours) the street lamps in place of their light cones: half its width (across the cone's
    // face) and length (along its top), how far under the cone's top; its colour (a warm white,
    // as the sodium lamps of a city at night), how bright
    static constexpr double kStreetLampSize[3] = {60.0, 110.0, 20.0};
    static constexpr float kStreetLampRgb[3] = {1.0f, 0.82f, 0.59f};
    static constexpr float kStreetLampGain = 4000.0f;
    static constexpr double kStreetLampFocus = 6.0;  // (a beam down: half as bright 28 degrees off)
    static constexpr float kFloodGain = 4000.0f;      // (ours) a floodlight of strength 1: about as bright as a street lamp
    std::vector<Lamp> lamps;
    bool lamps_ok = false;  // (the shader has them)
    bool lamps_stale = true;
    const TrackMesh* lamps_mesh = nullptr;
    uint64_t lamps_serial = 0;
    GLuint lamp_tex[3]{};
    int lamp_grid[2]{};       // cells across, down (0: no lamps)
    float lamp_grid_at[3]{};  // its corner (x, z), 1 / a cell's side
    void bind_lamps() {
        for (int k = 0; k < 3 && lamp_tex[0]; ++k) {
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kLampUnit + k));
            glBindTexture(GL_TEXTURE_2D, lamp_tex[k]);
        }
        for (int k = 0; k < 2 && bake_tex[0]; ++k) {
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kBakeUnit + k));
            glBindTexture(GL_TEXTURE_2D, bake_tex[k]);
        }
        for (int k = 0; k < 2 && patch_tex[0]; ++k) {
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kPatchUnit + k));
            glBindTexture(GL_TEXTURE_2D, patch_tex[k]);
        }
        if (flood_tex) {
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kFloodUnit));
            glBindTexture(GL_TEXTURE_2D_ARRAY, flood_tex);
        }
        gl::ActiveTexture(GL_TEXTURE0);
    }
    void draw_floods(const TrackMesh& mesh) {
        if (!floods_stale) return;
        floods_stale = false;
        ft_n = 0;  // (the cars' layer: drawn again)
        if (floods.empty()) return;
        // (called in the middle of other drawing too: everything put back)
        GLint fbo_was = 0, vp[4]{}, prog = 0, vao_was = 0, func = 0;
        GLboolean mask = GL_TRUE;
        glGetIntegerv(0x8CA6 /* GL_DRAW_FRAMEBUFFER_BINDING */, &fbo_was);
        glGetIntegerv(GL_VIEWPORT, vp);
        glGetIntegerv(0x8B8D /* GL_CURRENT_PROGRAM */, &prog);
        glGetIntegerv(0x85B5 /* GL_VERTEX_ARRAY_BINDING */, &vao_was);
        glGetIntegerv(GL_DEPTH_FUNC, &func);
        glGetBooleanv(GL_DEPTH_WRITEMASK, &mask);
        const GLenum caps[] = {GL_SCISSOR_TEST, GL_CULL_FACE, GL_BLEND, GL_STENCIL_TEST, GL_SAMPLE_ALPHA_TO_COVERAGE, GL_DEPTH_TEST, GL_POLYGON_OFFSET_FILL};
        bool was[std::size(caps)];
        for (size_t i = 0; i < std::size(caps); ++i) was[i] = glIsEnabled(caps[i]) == GL_TRUE, glDisable(caps[i]);
        // (and one more: the cars', draw_flood_cars)
        const int layers = int(floods.size()), size = layers <= 8 ? 2048 : layers <= 16 ? 1536 : 1024;
        if (!flood_tex || layers + 1 != flood_layers || size != flood_size) {
            if (flood_tex) glDeleteTextures(1, &flood_tex);
            glGenTextures(1, &flood_tex);
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kFloodUnit));
            glBindTexture(GL_TEXTURE_2D_ARRAY, flood_tex);
            gl::TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_DEPTH_COMPONENT32F, size, size, layers + 1, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, 0x884C /* GL_TEXTURE_COMPARE_MODE */, 0x884E /* GL_COMPARE_REF_TO_TEXTURE */);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, 0x884D /* GL_TEXTURE_COMPARE_FUNC */, GL_LEQUAL);
            flood_layers = layers + 1;
            flood_size = size;
        }
        if (!flood_fbo) gl::GenFramebuffers(1, &flood_fbo);
        gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, flood_fbo);
        glDrawBuffer(GL_NONE);
        glViewport(0, 0, size, size);
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(0.0f, 2.0f);
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LESS);
        glClearDepth(1.0);
        ensure_mesh(mesh);
        gl::UseProgram(csm_prog);
        bind_scene_textures();
        for (int i = 0; i < 3; ++i) {
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kMeshUnit + i));
            glBindTexture(GL_TEXTURE_BUFFER, mesh_tex[i]);
        }
        gl::ActiveTexture(GL_TEXTURE0);
        gl::Uniform1i(csm_anim_loc, 0);
        gl::BindVertexArray(sky_vao);
        bool whole = true;
        for (int i = 0; i < layers; ++i) {
            const Flood& l = floods[size_t(i)];
            const double* s = l.side;
            const double* way = l.way;
            const double high[3] = {way[1] * s[2] - way[2] * s[1], way[2] * s[0] - way[0] * s[2], way[0] * s[1] - way[1] * s[0]};
            float m[16]{};
            for (int c = 0; c < 3; ++c) {
                m[c] = float(s[c] / l.tan);
                m[4 + c] = float(high[c] / l.tan);
                m[8 + c] = float(way[c] * (l.reach + kFloodNear) / (l.reach - kFloodNear));
                m[12 + c] = float(way[c]);
            }
            m[11] = float(-2.0 * l.reach * kFloodNear / (l.reach - kFloodNear));
            gl::FramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, flood_tex, 0, i);
            whole = whole && gl::CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
            glClear(GL_DEPTH_BUFFER_BIT);
            gl::Uniform3f(csm_cam_loc, float(l.at[0]), float(l.at[1]), float(l.at[2]));
            gl::UniformMatrix4fv(csm_mat_loc, 1, GL_TRUE, m);
            glDrawArrays(GL_TRIANGLES, 0, GLsizei(mesh.tri_count() * 3));
        }
        if (!whole) SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OpenGL: the floodlights' shadow maps cannot be drawn into");
        else SDL_Log("hardware renderer: %d shadow maps of the floodlights (%dx%d)", layers, size, size);
        for (size_t i = 0; i < std::size(caps); ++i) was[i] ? glEnable(caps[i]) : glDisable(caps[i]);
        glDepthFunc(GLenum(func));
        glDepthMask(mask);
        gl::BindVertexArray(GLuint(vao_was));
        gl::UseProgram(GLuint(prog));
        gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(fbo_was));
        glViewport(vp[0], vp[1], vp[2], vp[3]);
        bind_lamps();
    }
    // those whose light may get into the picture seen from cam: not those whose cone is all behind it
    // (way: the way it looks; null: every one)
    int flood_mask(const Camera& cam, const float* way) const {
        uint32_t mask = 0;
        for (size_t i = 0; i < floods.size(); ++i) {
            const Flood& l = floods[i];
            bool in = !way;
            if (way) {
                // (the cone's foremost point along the view: its tip, or on the rim of its end)
                double tip = 0, along = 0;
                for (int c = 0; c < 3; ++c) tip += (l.at[c] - double(c == 0 ? cam.x : c == 1 ? cam.y : cam.z)) * double(way[c]), along += l.way[c] * double(way[c]);
                const double cs = 1.0 / std::sqrt(1.0 + l.tan * l.tan), sn = l.tan * cs;
                const double most = along > cs ? 1.0 : along * cs + std::sqrt(std::max(0.0, 1.0 - along * along)) * sn;
                in = tip + std::max(0.0, most * l.reach) > -256.0;
            }
            if (in) mask |= 1u << i;
        }
        return int(mask);
    }
    // (ours) The floodlights whose cone reaches a cell of the lamps' grid (its middle x, z), at any
    // height: a bit each.
    int flood_cell(double x, double z, double cell) const {
        uint32_t mask = 0;
        const double round = cell * 0.8661;  // (a cube of it, in a sphere)
        for (size_t i = 0; i < floods.size(); ++i) {
            const Flood& l = floods[i];
            const double dx = x - l.at[0], dz = z - l.at[2], half = std::atan(l.tan);
            const int up = int(std::ceil(l.reach / cell));
            if (dx * dx + dz * dz > (l.reach + round) * (l.reach + round)) continue;
            for (int k = -up; k <= up; ++k) {
                const double dy = k * cell, d = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (d > l.reach + round) continue;
                if (d > round && std::acos(std::clamp((dx * l.way[0] + dy * l.way[1] + dz * l.way[2]) / d, -1.0, 1.0)) > half + std::asin(round / d)) continue;
                mask |= 1u << i;
                break;
            }
        }
        return int(mask);
    }
    // (ours) The baked light (core/light_bake.h): the lamps' light on the track (their shadows, a
    // bounce) and the sky each face sees, made on a thread of its own (the live lamps and the
    // picture from above until it is done) and kept on disk; made again when the track changes.
    bool baked_ok = false;    // (the shader has it)
    std::string bake_dir;     // where the bakes are kept ("": not kept)
    bool bake_wait = false;   // made at once (headless: the same picture every time)
    std::thread bake_thread;
    std::atomic<bool> bake_cancel{false}, bake_finished{false};
    std::atomic<int> bake_progress{-1};  // (ours) how far the bake under way is (0..1000; -1: none)
    std::atomic<int> bake_busy{std::max(1, int(std::thread::hardware_concurrency()) - 2)};  // (ours) the bake's threads at work at most (0: all)
    std::unique_ptr<LightBake> bake_result;
    uint64_t bake_key = 0;    // of the bake under way or shown
    bool baked = false;       // the lightmap is up
    GLuint bake_tex[2]{};
    bool patches_ok = false;  // (ours) the shader has the animated lamps' patches
    GLuint patch_tex[2]{};
    int pdata_at[2]{};        // (u_pdata_at; 0: no patches)
    void stop_bake() {
        if (bake_thread.joinable()) {
            bake_cancel = true;
            bake_thread.join();
        }
        bake_cancel = false;
        bake_finished = false;
        bake_result.reset();
        bake_progress = -1;
    }
    void upload_bake(const LightBake& b) {
        if (!bake_tex[0]) glGenTextures(2, bake_tex);
        gl::ActiveTexture(GLenum(GL_TEXTURE0 + kBakeUnit));
        glBindTexture(GL_TEXTURE_2D, bake_tex[0]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, 0x881A /* GL_RGBA16F */, b.width, b.height, 0, GL_RGBA, 0x140B /* GL_HALF_FLOAT */, b.texels.data());
        constexpr int kRow = 1024;  // (as in the shader)
        const size_t n = b.charts.size() / 4;
        std::vector<float> charts(((n + kRow - 1) / kRow) * kRow * 4 + (n ? 0 : kRow * 4), 0.0f);
        std::copy(b.charts.begin(), b.charts.end(), charts.begin());
        gl::ActiveTexture(GLenum(GL_TEXTURE0 + kBakeUnit + 1));
        glBindTexture(GL_TEXTURE_2D, bake_tex[1]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, kRow, GLsizei(charts.size() / 4 / kRow), 0, GL_RGBA, GL_FLOAT, charts.data());
        // (ours) the animated lamps' patches: the atlas; the lamps' colours (set each picture:
        // anim_frame), the triangles' first entries and counts, the entries
        pdata_at[0] = pdata_at[1] = 0;
        if (patches_ok && !b.patch_list.empty()) {
            if (!patch_tex[0]) glGenTextures(2, patch_tex);
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kPatchUnit));
            glBindTexture(GL_TEXTURE_2D, patch_tex[0]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, 0x822D /* GL_R16F */, b.patch_width, b.patch_height, 0, GL_RED, 0x140B /* GL_HALF_FLOAT */, b.patch_texels.data());
            const size_t lamps_n = ((anim_lamps.size() + kRow - 1) / kRow) * kRow + kRow;  // (at least a row: the triangles' start > 0)
            const size_t tris = b.patch_index.size() / 2, list = b.patch_list.size() / 4;
            std::vector<int32_t> data((lamps_n + tris + list + kRow - 1) / kRow * kRow * 4, 0);
            for (size_t t = 0; t < tris; ++t) data[(lamps_n + t) * 4] = b.patch_index[t * 2], data[(lamps_n + t) * 4 + 1] = b.patch_index[t * 2 + 1];
            std::copy(b.patch_list.begin(), b.patch_list.end(), data.begin() + std::ptrdiff_t((lamps_n + tris) * 4));
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kPatchUnit + 1));
            glBindTexture(GL_TEXTURE_2D, patch_tex[1]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32I, kRow, GLsizei(data.size() / 4 / kRow), 0, GL_RGBA_INTEGER, GL_INT, data.data());
            pdata_at[0] = int(lamps_n);
            pdata_at[1] = int(lamps_n + tris);
            anim_lamps_on.assign(anim_lamps.size(), 2);  // (the colours: set again)
            SDL_Log("hardware renderer: %zu patches of %zu animated lamps (%dx%d texels)", list, anim_lamps.size(), b.patch_width, b.patch_height);
        }
        gl::ActiveTexture(GL_TEXTURE0);
        baked = true;
    }
    void start_bake(const TrackMesh& mesh) {
        std::vector<BakeLamp> bl;
        for (const Lamp& l : lamps) {
            BakeLamp b{};
            for (int c = 0; c < 3; ++c) b.c[c] = l.c[c], b.a1[c] = l.a1[c], b.a2[c] = l.a2[c], b.rgb[c] = l.rgb[c];
            b.reach = l.reach;
            b.focus = l.focus;
            b.anim = patches_ok ? l.anim : -1;  // (no patches: in the lightmap, always on)
            b.lift = l.lift;
            b.live = l.flood >= 0;
            bl.push_back(b);
        }
        // (ours) the see-through materials' holes: trees and the like cast shadows where solid
        if (!lib) cutouts.reset();
        else if (!cutouts || cutouts_of != lib_serial) {
            cutouts = std::make_shared<const std::vector<BakeCutout>>(bake_cutouts(*lib));
            cutouts_of = lib_serial;
        }
        const uint64_t key = light_bake_key(mesh, bl, cutouts.get());
        if (key == bake_key && (baked || bake_thread.joinable())) return;
        stop_bake();
        baked = false;
        bake_key = key;
        char name[32];
        SDL_snprintf(name, sizeof name, "%016llx.bin", static_cast<unsigned long long>(key));
        const std::string path = bake_dir.empty() ? std::string() : bake_dir + name;
        auto result = std::make_unique<LightBake>();
        const uint64_t t_load = SDL_GetTicksNS();
        if (!path.empty() && load_light_bake(*result, path, key)) {
            upload_bake(*result);
            std::error_code ec;
            std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ec);  // (used: kept the longest)
            SDL_Log("hardware renderer: baked light from %s (%.0f ms)", path.c_str(), double(SDL_GetTicksNS() - t_load) / 1e6);
            return;
        }
        bake_progress = 0;
        if (bake_wait) {
            // (made at once, all threads but one; its progress in the log when it is kept: --bake-dir, --bake-all)
            const uint64_t t0 = SDL_GetTicks();
            bool ok = false;
            std::thread worker([&] { ok = bake_lights(mesh, bl, *result, 0, nullptr, &bake_progress, nullptr, cutouts.get()); });
            for (int told = 0; !path.empty() && told < 1000;) {
                SDL_Delay(100);
                const int p = bake_progress.load();
                if (p >= told + 100 || p >= 1000) {
                    told = p / 100 * 100;
                    SDL_Log("hardware renderer: lighting the track... %d%%", told / 10);
                }
                if (p >= 1000) break;
            }
            worker.join();
            bake_progress = -1;
            if (ok) {
                result->key = key;
                upload_bake(*result);
                SDL_Log("hardware renderer: light baked in %llu ms (%dx%d texels of %.0f; %.1f s %.1f s %.1f s)", static_cast<unsigned long long>(SDL_GetTicks() - t0), result->width,
                        result->height, double(result->texel), double(result->seconds[0]), double(result->seconds[1]), double(result->seconds[2]));
                if (!path.empty()) keep_bake(*result, path);
            }
            return;
        }
        bake_result = std::move(result);
        bake_thread = std::thread([this, m = mesh, bl, path, key, res = bake_result.get(), cut = cutouts]() {
            const uint64_t t0 = SDL_GetTicks();
            // (all threads but one; while the race is on, two left to the game: its input, sound and
            // drawing keep up; bake_give_way)
            if (!bake_lights(m, bl, *res, 0, &bake_cancel, &bake_progress, &bake_busy, cut.get())) return;
            res->key = key;
            SDL_Log("hardware renderer: light baked in %llu ms (%dx%d texels of %.0f)", static_cast<unsigned long long>(SDL_GetTicks() - t0), res->width,
                    res->height, double(res->texel));
            if (!path.empty()) keep_bake(*res, path);
            bake_finished = true;
        });
    }
    // (ours) a bake on disk; kept: the newest used, at most 64 of them and 3 GB in all
    static void keep_bake(const LightBake& b, const std::string& path) {
        std::error_code ec;
        const std::filesystem::path dir = std::filesystem::path(path).parent_path();
        std::filesystem::create_directories(dir, ec);
        if (!save_light_bake(b, path)) SDL_Log("hardware renderer: cannot keep the baked light in %s", path.c_str());
        std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> kept;
        for (const auto& e : std::filesystem::directory_iterator(dir, ec))
            if (e.path().extension() == ".bin") kept.push_back({e.last_write_time(ec), e.path()});
        std::sort(kept.begin(), kept.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
        uintmax_t bytes = 0;
        for (size_t i = 0; i < kept.size(); ++i) {
            bytes += std::filesystem::file_size(kept[i].second, ec);
            if (i > 0 && (i >= 64 || bytes > uintmax_t(3) << 30)) std::filesystem::remove(kept[i].second, ec);
        }
    }
    // (each frame) the bake, if it is done
    void poll_bake() {
        if (!bake_finished) return;
        bake_thread.join();
        bake_finished = false;
        bake_progress = -1;
        if (bake_result) upload_bake(*bake_result);
        bake_result.reset();
    }
    // The lamps: where the emission maps' texels glow on the track mesh's faces (sampled across each
    // face), how much light they give; those of one face and those beside them in its plane one
    // rectangle, as wide and long as the glow is (from how its light spreads).
    void find_lamps(const TrackMesh& mesh) {
        if (!lamps_ok) return;
        poll_bake();
        if (!lamps_stale && lamps_mesh == &mesh && lamps_serial == mesh.serial) return;
        lamps_stale = false;
        lamps_mesh = &mesh;
        lamps_serial = mesh.serial;
        lamps.clear();
        floods.clear();
        floods_stale = false;
        lamp_grid[0] = lamp_grid[1] = 0;
        if (!lib) return;
        // (each the sums of the glowing texels' places and their squares, weighted by how bright)
        struct Glow {
            double w = 0, s[3]{}, ss[6]{}, e[3]{}, n[3]{}, power = 0, spacing = 0, lo[3]{}, hi[3]{};
            double mean(int c) const { return s[c] / w; }
        };
        std::vector<Glow> raw;
        const size_t step = size_t(TrackMesh::kTriTexels) * 4;
        const auto& mats = lib->materials();
        constexpr int kN = 12;
        // the glow of a face (v: its texels) in the picture img (at scale s): false, none
        const auto glow_of = [&](const float* v, const RgbaImage& img, int s, Glow& g) -> bool {
            const float* o = mesh.parts.data() + size_t(v[19]) * size_t(TrackMesh::kPartTexels) * 4;
            const double A[3] = {o[0] + v[0], o[1] + v[1], o[2] + v[2]}, B[3] = {o[0] + v[4], o[1] + v[5], o[2] + v[6]}, C[3] = {o[0] + v[8], o[1] + v[9], o[2] + v[10]};
            const double ta[2] = {v[3], v[7]}, tb[2] = {v[11], v[12]}, tc[2] = {v[13], v[14]};
            const double ab[3] = {B[0] - A[0], B[1] - A[1], B[2] - A[2]}, ac[3] = {C[0] - A[0], C[1] - A[1], C[2] - A[2]};
            const double cr[3] = {ab[1] * ac[2] - ab[2] * ac[1], ab[2] * ac[0] - ab[0] * ac[2], ab[0] * ac[1] - ab[1] * ac[0]};
            const double area = 0.5 * std::sqrt(cr[0] * cr[0] + cr[1] * cr[1] + cr[2] * cr[2]);
            if (area <= 0) return false;
            g = Glow{};
            int n = 0;
            for (int i = 0; i < kN; ++i)
                for (int j = 0; j + i < kN; ++j) {
                    const double w1 = (i + 1.0 / 3.0) / kN, w2 = (j + 1.0 / 3.0) / kN, w0 = 1.0 - w1 - w2;
                    const double u = w0 * ta[0] + w1 * tb[0] + w2 * tc[0], vv = w0 * ta[1] + w1 * tb[1] + w2 * tc[1];
                    int x = int(std::floor(u * s)) % img.width, y = int(std::floor(vv * s)) % img.height;
                    if (x < 0) x += img.width;
                    if (y < 0) y += img.height;
                    const uint8_t* px = img.pixels.data() + (size_t(y) * size_t(img.width) + size_t(x)) * 4;
                    const double e[3] = {px[0] / 255.0, px[1] / 255.0, px[2] / 255.0};
                    const double lum = 0.3 * e[0] + 0.59 * e[1] + 0.11 * e[2];
                    ++n;
                    if (lum <= 0.02) continue;
                    double p[3];
                    for (int c = 0; c < 3; ++c) p[c] = w0 * A[c] + w1 * B[c] + w2 * C[c];
                    for (int c = 0; c < 3; ++c) {
                        g.e[c] += e[c];
                        g.s[c] += p[c] * lum;
                        g.lo[c] = g.w > 0 ? std::min(g.lo[c], p[c]) : p[c];
                        g.hi[c] = g.w > 0 ? std::max(g.hi[c], p[c]) : p[c];
                    }
                    g.ss[0] += p[0] * p[0] * lum, g.ss[1] += p[1] * p[1] * lum, g.ss[2] += p[2] * p[2] * lum;
                    g.ss[3] += p[0] * p[1] * lum, g.ss[4] += p[0] * p[2] * lum, g.ss[5] += p[1] * p[2] * lum;
                    g.w += lum;
                }
            if (g.w <= 0 || n == 0) return false;
            for (int c = 0; c < 3; ++c) {
                g.e[c] *= area / n;  // (the light of the whole face)
                g.n[c] = -v[16 + c];  // (its outside)
            }
            g.power = 0.3 * g.e[0] + 0.59 * g.e[1] + 0.11 * g.e[2];
            g.spacing = std::sqrt(area / n);
            return true;
        };
        // (ours) the animated emission maps' glow: apart, per material, picture and animation word
        struct AnimGroup {
            int mi, pic;
            int32_t word;
            std::vector<Glow> raw;
        };
        std::vector<AnimGroup> groups_anim;
        for (size_t t = 0; t + step <= mesh.tris.size(); t += step) {
            const float* v = mesh.tris.data() + t;
            const int mi = int(v[20]);
            if (mi < 0 || size_t(mi) >= emit_cpu.size() || emit_cpu[size_t(mi)].pixels.empty()) continue;
            if ((int(v[15]) & 7) >= 3) continue;
            const Material& m = mats[size_t(mi)];
            if (m.width <= 0 || m.height <= 0) continue;
            const int s = emit_scale[size_t(mi)];
            const auto& frames = emit_cpu_frames[size_t(mi)];
            const int fixed = int(v[27]);
            if (frames.empty() || fixed >= 0) {
                const RgbaImage& img = frames.empty() ? emit_cpu[size_t(mi)] : frames[size_t(fixed) % frames.size()];
                Glow g{};
                if (!img.pixels.empty() && glow_of(v, img, s, g)) raw.push_back(g);
                continue;
            }
            const auto& firsts = emit_pic_frame[size_t(mi)];
            const int32_t word = int32_t(v[22]);
            for (int pic = 0; pic < int(firsts.size()); ++pic) {
                const RgbaImage& img = frames[size_t(firsts[size_t(pic)])];
                Glow g{};
                if (img.pixels.empty() || !glow_of(v, img, s, g)) continue;
                AnimGroup* into = nullptr;
                for (AnimGroup& q : groups_anim)
                    if (q.mi == mi && q.pic == pic && q.word == word) into = &q;
                if (!into) {
                    groups_anim.push_back({mi, pic, word, {}});
                    into = &groups_anim.back();
                }
                into->raw.push_back(g);
            }
        }
        // the lamps of glows: one rectangle for those in one plane, facing one way, beside each other
        const auto make_lamps = [&](std::vector<Glow> raw_in) {
            // one rectangle: those in one plane, facing one way, beside each other
            std::sort(raw_in.begin(), raw_in.end(), [](const Glow& a, const Glow& b) { return a.power > b.power; });
            std::vector<Glow> merged;
            constexpr double kBeside = 300.0;
            for (const Glow& g : raw_in) {
                Glow* into = nullptr;
                for (Glow& q : merged) {
                    if (q.n[0] * g.n[0] + q.n[1] * g.n[1] + q.n[2] * g.n[2] < 0.95) continue;
                    double plane = 0;
                    bool beside = true;
                    for (int c = 0; c < 3; ++c) {
                        plane += q.n[c] * (g.mean(c) - q.mean(c));
                        beside = beside && g.lo[c] < q.hi[c] + kBeside && g.hi[c] > q.lo[c] - kBeside;
                    }
                    if (beside && std::abs(plane) < 40.0) {
                        into = &q;
                        break;
                    }
                }
                if (!into) {
                    merged.push_back(g);
                    continue;
                }
                into->w += g.w;
                into->power += g.power;
                into->spacing = std::max(into->spacing, g.spacing);
                for (int c = 0; c < 3; ++c) {
                    into->s[c] += g.s[c];
                    into->e[c] += g.e[c];
                    into->lo[c] = std::min(into->lo[c], g.lo[c]);
                    into->hi[c] = std::max(into->hi[c], g.hi[c]);
                }
                for (int c = 0; c < 6; ++c) into->ss[c] += g.ss[c];
            }
            for (const Glow& g : merged) {
                const double mu[3] = {g.mean(0), g.mean(1), g.mean(2)};
                const double cov[3][3] = {{g.ss[0] / g.w - mu[0] * mu[0], g.ss[3] / g.w - mu[0] * mu[1], g.ss[4] / g.w - mu[0] * mu[2]},
                                          {g.ss[3] / g.w - mu[0] * mu[1], g.ss[1] / g.w - mu[1] * mu[1], g.ss[5] / g.w - mu[1] * mu[2]},
                                          {g.ss[4] / g.w - mu[0] * mu[2], g.ss[5] / g.w - mu[1] * mu[2], g.ss[2] / g.w - mu[2] * mu[2]}};
                double nl[3] = {g.n[0], g.n[1], g.n[2]};
                const double len = std::sqrt(nl[0] * nl[0] + nl[1] * nl[1] + nl[2] * nl[2]);
                if (len < 1e-6) continue;
                for (double& c : nl) c /= len;
                // two ways along its plane, then those its glow spreads most and least along
                const double up[3] = {std::abs(nl[1]) < 0.9 ? 0.0 : 1.0, std::abs(nl[1]) < 0.9 ? 1.0 : 0.0, 0.0};
                double t1[3] = {nl[1] * up[2] - nl[2] * up[1], nl[2] * up[0] - nl[0] * up[2], nl[0] * up[1] - nl[1] * up[0]};
                const double l1 = std::sqrt(t1[0] * t1[0] + t1[1] * t1[1] + t1[2] * t1[2]);
                for (double& c : t1) c /= l1;
                const double t2[3] = {nl[1] * t1[2] - nl[2] * t1[1], nl[2] * t1[0] - nl[0] * t1[2], nl[0] * t1[1] - nl[1] * t1[0]};
                const auto quad = [&](const double* a, const double* b) {
                    double r = 0;
                    for (int i = 0; i < 3; ++i)
                        for (int j = 0; j < 3; ++j) r += a[i] * cov[i][j] * b[j];
                    return r;
                };
                const double c11 = quad(t1, t1), c22 = quad(t2, t2), c12 = quad(t1, t2);
                const double mid = 0.5 * (c11 + c22), dev = std::sqrt(0.25 * (c11 - c22) * (c11 - c22) + c12 * c12);
                const double th = 0.5 * std::atan2(2.0 * c12, c11 - c22), cs = std::cos(th), sn = std::sin(th);
                // (a texel sampled stands for a patch about as wide as the samples are apart)
                const double patch = g.spacing * g.spacing / 12.0;
                const double h1 = std::max(std::sqrt(3.0 * (std::max(mid + dev, 0.0) + patch)), 4.0);
                const double h2 = std::max(std::sqrt(3.0 * (std::max(mid - dev, 0.0) + patch)), 4.0);
                Lamp l{};
                for (int c = 0; c < 3; ++c) {
                    l.a1[c] = (cs * t1[c] + sn * t2[c]) * h1;
                    l.a2[c] = (-sn * t1[c] + cs * t2[c]) * h2;
                    l.c[c] = mu[c] + nl[c] * 2.0;  // (just off the face: the face itself behind it)
                }
                const double front[3] = {l.a1[1] * l.a2[2] - l.a1[2] * l.a2[1], l.a1[2] * l.a2[0] - l.a1[0] * l.a2[2], l.a1[0] * l.a2[1] - l.a1[1] * l.a2[0]};
                if (front[0] * nl[0] + front[1] * nl[1] + front[2] * nl[2] < 0)
                    for (double& c : l.a2) c = -c;
                const double rect = 4.0 * h1 * h2;
                for (int c = 0; c < 3; ++c) l.rgb[c] = float(g.e[c] / rect * kLampGain);
                // (its light far off: as a point's, its power over pi times the distance squared)
                const double dim = std::sqrt(g.power * kLampGain / (3.14159265 * 0.0016));
                l.reach = std::clamp(dim, 500.0, 6000.0) + h1 + h2;
                lamps.push_back(l);
            }
        };
        make_lamps(raw);
        // the street lamps (their light cones, which are not drawn): a lamp facing down at each
        // cone's top, as large as the lamp's head; not where an emission map has one already
        const size_t emit_lamps = lamps.size();
        size_t cone_lamps = 0;
        for (size_t ci = 0; ci + TrackMesh::kConeFloats <= mesh.cones.size(); ci += TrackMesh::kConeFloats) {
            const float* q = mesh.cones.data() + ci;
            bool taken = false;
            for (size_t i = 0; i < emit_lamps && !taken; ++i) {
                const double dx = lamps[i].c[0] - q[0], dy = lamps[i].c[1] - q[1], dz = lamps[i].c[2] - q[2];
                taken = dx * dx + dy * dy + dz * dz < 300.0 * 300.0;
            }
            if (taken) continue;
            Lamp l{};
            for (int c = 0; c < 3; ++c) {
                l.a1[c] = q[3 + c] * kStreetLampSize[0];
                l.a2[c] = q[6 + c] * kStreetLampSize[1];
                l.c[c] = q[c];
            }
            l.c[1] -= kStreetLampSize[2];  // (under the head)
            const double front = l.a1[2] * l.a2[0] - l.a1[0] * l.a2[2];  // (its y)
            if (front > 0)
                for (double& c : l.a2) c = -c;
            for (int c = 0; c < 3; ++c) l.rgb[c] = kStreetLampRgb[c] * kStreetLampGain;
            l.focus = kStreetLampFocus;
            const double power = 4.0 * kStreetLampSize[0] * kStreetLampSize[1] * kStreetLampGain * (0.3 * kStreetLampRgb[0] + 0.59 * kStreetLampRgb[1] + 0.11 * kStreetLampRgb[2]);
            l.reach = std::clamp(std::sqrt(power / (3.14159265 * 0.0016)), 500.0, 6000.0) + kStreetLampSize[0] + kStreetLampSize[1];
            lamps.push_back(l);
            ++cone_lamps;
        }
        if (cone_lamps) SDL_Log("hardware renderer: %zu street lamps in place of their light cones", cone_lamps);
        // (ours) the floodlights (core/flood_lights.h): a lamp just in front of each one's disc,
        // as large, shining where it is aimed, in a cone (focus: a tenth as bright at its edge)
        for (size_t fi = 0; fi + TrackMesh::kFloodFloats <= mesh.floods.size(); fi += TrackMesh::kFloodFloats) {
            const float* q = mesh.floods.data() + fi;
            const double aim[3] = {q[3], q[4], q[5]};
            const double up[3] = {0, 1, 0}, side[3] = {1, 0, 0};
            const double* other = std::fabs(aim[1]) < 0.9 ? up : side;
            double a1[3] = {aim[1] * other[2] - aim[2] * other[1], aim[2] * other[0] - aim[0] * other[2], aim[0] * other[1] - aim[1] * other[0]};
            const double l1 = std::sqrt(a1[0] * a1[0] + a1[1] * a1[1] + a1[2] * a1[2]);
            for (double& c : a1) c /= l1;
            const double a2[3] = {aim[1] * a1[2] - aim[2] * a1[1], aim[2] * a1[0] - aim[0] * a1[2], aim[0] * a1[1] - aim[1] * a1[0]};
            Lamp l{};
            // (a square inside the disc, as bright whatever the size)
            const double half = q[12] * 0.35, per_area = double(kFloodDisc) * kFloodDisc / (4.0 * half * half);
            for (int c = 0; c < 3; ++c) {
                l.c[c] = q[c] + aim[c] * 30.0;
                l.a1[c] = a1[c] * half;
                l.a2[c] = a2[c] * half;
            }
            // (a1 x a2: the way it shines)
            const double front[3] = {l.a1[1] * l.a2[2] - l.a1[2] * l.a2[1], l.a1[2] * l.a2[0] - l.a1[0] * l.a2[2], l.a1[0] * l.a2[1] - l.a1[1] * l.a2[0]};
            if (front[0] * aim[0] + front[1] * aim[1] + front[2] * aim[2] < 0)
                for (double& c : l.a2) c = -c;
            for (int c = 0; c < 3; ++c) l.rgb[c] = float(q[6 + c] / 255.0 * q[9] * kFloodGain * per_area);
            const double edge = std::cos(double(q[10]) * 0.5 * 3.14159265 / 180.0);
            l.focus = std::clamp(std::log(0.1) / std::log(std::clamp(edge, 0.01, 0.9999)), 0.5, 2000.0);
            const double power = double(kFloodDisc) * kFloodDisc * kFloodGain * double(q[9]) * (0.3 * q[6] + 0.59 * q[7] + 0.11 * q[8]) / 255.0;
            l.reach = std::clamp(std::sqrt(power / (3.14159265 * 0.0016)), 500.0, 24000.0) + half;
            l.lift = 12.0;  // (low over the road: its bumps do not shadow it)
            if (floods_ok && csm_prog && mesh_ok && int(floods.size()) < kMaxFloods) {
                l.flood = int(floods.size());
                Flood s{};
                for (int c = 0; c < 3; ++c) s.at[c] = l.c[c], s.way[c] = aim[c], s.side[c] = a1[c];
                s.reach = l.reach;
                s.row = int(q[11]);
                const double cs = std::pow(0.002, 1.0 / l.focus);
                s.tan = std::clamp(std::sqrt(1.0 - cs * cs) / cs, 0.05, 2.5);  // (at most 136 degrees across)
                floods.push_back(s);
                floods_stale = true;
            }
            lamps.push_back(l);
        }
        if (!mesh.floods.empty()) SDL_Log("hardware renderer: %zu floodlights", mesh.floods.size() / TrackMesh::kFloodFloats);
        // (ours) the animated emission maps' lamps, after the others
        anim_lamps.clear();
        anim_lamps_on.clear();
        for (const AnimGroup& q : groups_anim) {
            const size_t from = lamps.size();
            make_lamps(q.raw);
            const auto& pic = emit_pic[size_t(q.mi)];
            for (size_t i = from; i < lamps.size(); ++i) {
                // (a lamp the same in another picture of the material: one lamp, on in both)
                AnimLamp* same = nullptr;
                for (AnimLamp& b : anim_lamps) {
                    const Lamp& o = lamps[b.lamp];
                    if (b.word == q.word && b.on.size() == pic.size() && std::memcmp(o.c, lamps[i].c, sizeof o.c) == 0 && std::memcmp(o.a1, lamps[i].a1, sizeof o.a1) == 0 &&
                        std::memcmp(o.a2, lamps[i].a2, sizeof o.a2) == 0 && std::memcmp(o.rgb, lamps[i].rgb, sizeof o.rgb) == 0)
                        same = &b;
                }
                if (same) {
                    for (size_t f = 0; f < pic.size(); ++f) same->on[f] = same->on[f] || pic[f] == q.pic;
                    lamps.erase(lamps.begin() + std::ptrdiff_t(i));
                    --i;
                    continue;
                }
                AnimLamp a{};
                a.lamp = i;
                a.word = q.word;
                a.on.resize(pic.size());
                for (size_t f = 0; f < pic.size(); ++f) a.on[f] = pic[f] == q.pic ? 1 : 0;
                for (int c = 0; c < 3; ++c) a.rgb[c] = lamps[i].rgb[c];
                lamps[i].anim = int(anim_lamps.size());
                anim_lamps.push_back(std::move(a));
            }
        }
        if (!anim_lamps.empty()) SDL_Log("hardware renderer: %zu lamps of animated emission maps", anim_lamps.size());
        anim_lamps_on.assign(anim_lamps.size(), 2);
        if (baked_ok) start_bake(mesh);
        if (lamps.empty()) return;
        // the grid
        double lo[2] = {1e30, 1e30}, hi[2] = {-1e30, -1e30};
        for (const Lamp& l : lamps) {
            if (l.flood >= 0) continue;  // (floods_at)
            lo[0] = std::min(lo[0], l.c[0] - l.reach), hi[0] = std::max(hi[0], l.c[0] + l.reach);
            lo[1] = std::min(lo[1], l.c[2] - l.reach), hi[1] = std::max(hi[1], l.c[2] + l.reach);
        }
        if (lo[0] > hi[0]) lo[0] = lo[1] = 0.0, hi[0] = hi[1] = 1.0;  // (floodlights alone)
        const double cell = std::max({1024.0, (hi[0] - lo[0]) / 512.0, (hi[1] - lo[1]) / 512.0});
        const int gw = int(std::ceil((hi[0] - lo[0]) / cell)), gh = int(std::ceil((hi[1] - lo[1]) / cell));
        std::vector<std::vector<int32_t>> cells(size_t(gw) * size_t(gh));
        for (size_t i = 0; i < lamps.size(); ++i) {
            const Lamp& l = lamps[i];
            if (l.flood >= 0) continue;
            const int x0 = std::max(0, int((l.c[0] - l.reach - lo[0]) / cell)), x1 = std::min(gw - 1, int((l.c[0] + l.reach - lo[0]) / cell));
            const int z0 = std::max(0, int((l.c[2] - l.reach - lo[1]) / cell)), z1 = std::min(gh - 1, int((l.c[2] + l.reach - lo[1]) / cell));
            for (int z = z0; z <= z1; ++z)
                for (int x = x0; x <= x1; ++x) {
                    // (the nearest of the cell to it)
                    const double nx = std::clamp(l.c[0], lo[0] + x * cell, lo[0] + (x + 1) * cell);
                    const double nz = std::clamp(l.c[2], lo[1] + z * cell, lo[1] + (z + 1) * cell);
                    if ((nx - l.c[0]) * (nx - l.c[0]) + (nz - l.c[2]) * (nz - l.c[2]) < l.reach * l.reach) cells[size_t(z) * size_t(gw) + size_t(x)].push_back(int32_t(i));
                }
        }
        std::vector<int32_t> ranges(cells.size() * 4), list;
        size_t most = 0;
        for (size_t k = 0; k < cells.size(); ++k) {
            ranges[k * 4] = int32_t(list.size());
            ranges[k * 4 + 1] = int32_t(cells[k].size());
            ranges[k * 4 + 2] = flood_cell(lo[0] + (double(k % size_t(gw)) + 0.5) * cell, lo[1] + (double(k / size_t(gw)) + 0.5) * cell, cell);
            list.insert(list.end(), cells[k].begin(), cells[k].end());
            most = std::max(most, cells[k].size());
        }
        constexpr int kRow = 1024;  // (as in the shader)
        std::vector<float> data((((lamps.size() + floods.size()) * 4 + kRow - 1) / kRow) * kRow * 4, 0.0f);
        for (size_t i = 0; i < lamps.size(); ++i) {
            const Lamp& l = lamps[i];
            float* q = data.data() + i * 16;
            for (int c = 0; c < 3; ++c) {
                q[c] = float(l.c[c]);
                q[4 + c] = float(l.a1[c]);
                q[8 + c] = float(l.a2[c]);
                q[12 + c] = l.rgb[c];
            }
            q[3] = float(l.reach);
            q[15] = float(l.focus);
        }
        // (ours) the floodlights, after them (floods_at in the shader)
        floods_at = int(lamps.size()) * 4;
        for (const Lamp& l : lamps) {
            if (l.flood < 0) continue;
            const Flood& s = floods[size_t(l.flood)];
            float* q = data.data() + (lamps.size() + size_t(l.flood)) * 16;
            const double area = 4.0 * std::sqrt(l.a1[0] * l.a1[0] + l.a1[1] * l.a1[1] + l.a1[2] * l.a1[2]) * std::sqrt(l.a2[0] * l.a2[0] + l.a2[1] * l.a2[1] + l.a2[2] * l.a2[2]);
            for (int c = 0; c < 3; ++c) {
                q[c] = float(s.at[c]);
                q[4 + c] = float(s.way[c]);
                q[8 + c] = float(s.side[c]);
                q[12 + c] = float(l.rgb[c] * area);
            }
            q[3] = float(s.reach);
            q[7] = float(l.focus);
            q[11] = float(s.tan);
            q[15] = float(area);
        }
        list.resize(((list.size() + kRow - 1) / kRow) * kRow + (list.empty() ? kRow : 0), 0);
        if (!lamp_tex[0]) glGenTextures(3, lamp_tex);
        const auto upload = [&](int k, GLint format, int w, int h, GLenum layout, GLenum type, const void* pixels) {
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kLampUnit + k));
            glBindTexture(GL_TEXTURE_2D, lamp_tex[k]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            glTexImage2D(GL_TEXTURE_2D, 0, format, w, h, 0, layout, type, pixels);
        };
        upload(0, GL_RGBA32F, kRow, int(data.size() / 4 / kRow), GL_RGBA, GL_FLOAT, data.data());
        upload(1, GL_RGBA32I, gw, gh, GL_RGBA_INTEGER, GL_INT, ranges.data());
        upload(2, GL_R32I, kRow, int(list.size() / kRow), GL_RED_INTEGER, GL_INT, list.data());
        gl::ActiveTexture(GL_TEXTURE0);
        lamp_grid[0] = gw;
        lamp_grid[1] = gh;
        lamp_grid_at[0] = float(lo[0]);
        lamp_grid_at[1] = float(lo[1]);
        lamp_grid_at[2] = float(1.0 / cell);
        SDL_Log("hardware renderer: %zu lamps from %zu glowing faces; a grid of %dx%d cells of %.0f, up to %zu lamps in one", lamps.size(), raw.size(), gw, gh, cell, most);
    }
    // (ours) the animated lamps this picture: on or off as their material's frame (the live lamps'
    // colours, and the patches' when the light is baked)
    void anim_frame(int32_t anim_counter) {
        for (size_t i = 0; i < anim_lamps.size() && i < anim_lamps_on.size(); ++i) {
            const AnimLamp& a = anim_lamps[i];
            if (a.on.empty()) continue;
            const int f = std::clamp(material_frame(int(a.on.size()), a.word, anim_counter), 0, int(a.on.size()) - 1);
            const uint8_t on = a.on[size_t(f)];
            if (anim_lamps_on[i] == on) continue;
            anim_lamps_on[i] = on;
            const float rgb[4] = {on ? a.rgb[0] : 0.0f, on ? a.rgb[1] : 0.0f, on ? a.rgb[2] : 0.0f, float(lamps[a.lamp].focus)};
            constexpr int kRow = 1024;  // (as in the shader)
            if (lamp_tex[0]) {
                const int at = int(a.lamp) * 4 + 3;
                gl::ActiveTexture(GLenum(GL_TEXTURE0 + kLampUnit));
                glBindTexture(GL_TEXTURE_2D, lamp_tex[0]);
                glTexSubImage2D(GL_TEXTURE_2D, 0, at % kRow, at / kRow, 1, 1, GL_RGBA, GL_FLOAT, rgb);
            }
            if (pdata_at[0] > 0 && patch_tex[1]) {
                int32_t bits[4]{};
                std::memcpy(bits, rgb, sizeof bits);
                bits[3] = 0;
                gl::ActiveTexture(GLenum(GL_TEXTURE0 + kPatchUnit + 1));
                glBindTexture(GL_TEXTURE_2D, patch_tex[1]);
                glTexSubImage2D(GL_TEXTURE_2D, 0, int(i) % kRow, int(i) / kRow, 1, 1, GL_RGBA_INTEGER, GL_INT, bits);
            }
        }
        gl::ActiveTexture(GL_TEXTURE0);
    }
    // (ours) the cars' headlights this picture (SceneFrame::headlights; none in the cube's faces)
    static constexpr int kMaxHeadlights = 16;
    static constexpr float kHeadlightPower = 1.2e7f;
    static constexpr float kHeadlightOut = 12.0f;  // (how far in front of its lamp a headlight shines from)
    float hl_reach = 18000.0f;  // (--headlight-reach)
    int hl_now = 0;
    int hl_cast = 1;       // (set_headlight_shadows) whose cast shadows: none's, the player's car's, and
                           // of so many of the others, the nearest (kHeadCars)
    int hl_quality = 1;    // (the same) 0 .. 2: the maps' size and the filter
    int hl_own = 0;        // the player's car's, the first of them
    int hl_casting = 0;    // this picture's with shadows: the first so many
    int hl_object[kMaxHeadlights]{};   // the car each is on (SceneFrame::objects)
    float hl_count[kMaxHeadlights]{};  // how much its shadows count
    int csm_layers = 0;
    float hl_map[kHeadShadows * 4]{};
    int hl_shadows = 0;    // those with a shadow map this picture
    float hl_side[kHeadShadows * 4]{};
    GLuint hl_prog = 0;
    GLint hl_mat_loc = -1, hl_first_loc = -1, hl_anim_loc = -1, hl_skip_loc = -1;
    float hl_data[kMaxHeadlights * 8]{};
    // (ours) The lamps' light round the moving objects (kLatticeFs), worked out once a picture.
    GLuint lattice_prog = 0, lattice_tex = 0, lattice_fbo[kLatticeUp]{};
    GLint lattice_grid = -1, lattice_grid_n = -1, lattice_box = -1, lattice_up = -1;
    // (worth it on a track full of lamps, MAP4's 1357; on MAP1's 176 the pass costs more than it saves:
    // there the pixels go through the few that reach them)
    static constexpr size_t kLatticeLamps = 500;
    int boxes = 0;
    float box[kLatticeObjects * 4]{};
    void draw_lattice() {
        if (!lattice_prog || lighting <= 0 || boxes == 0 || lamp_grid[0] <= 0) return;
        const gl::GpuZone zone("lamps on objects");
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        glDisable(GL_SCISSOR_TEST);
        if (!lattice_tex) {
            glGenTextures(1, &lattice_tex);
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kLatticeUnit));
            glBindTexture(GL_TEXTURE_3D, lattice_tex);
            gl::TexImage3D(GL_TEXTURE_3D, 0, GL_RGBA16F, kLattice, kLattice * kLatticeObjects, kLatticeUp * 7, 0, GL_RGBA, GL_FLOAT, nullptr);
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_3D, 0x8072 /* GL_TEXTURE_WRAP_R */, GL_CLAMP_TO_EDGE);
            gl::GenFramebuffers(kLatticeUp, lattice_fbo);
            GLenum to[7];
            for (int k = 0; k < 7; ++k) to[k] = GLenum(GL_COLOR_ATTACHMENT0 + k);
            for (int y = 0; y < kLatticeUp; ++y) {
                gl::BindFramebuffer(GL_FRAMEBUFFER, lattice_fbo[y]);
                for (int k = 0; k < 7; ++k) gl::FramebufferTextureLayer(GL_FRAMEBUFFER, to[k], lattice_tex, 0, k * kLatticeUp + y);
                gl::DrawBuffers(7, to);
            }
        }
        gl::UseProgram(lattice_prog);
        gl::Uniform4f(lattice_grid, lamp_grid_at[0], lamp_grid_at[1], lamp_grid_at[2], 0.0f);
        gl::Uniform2i(lattice_grid_n, lamp_grid[0], lamp_grid[1]);
        gl::Uniform4fv(lattice_box, boxes, box);
        bind_lamps();
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glViewport(0, 0, kLattice, kLattice * boxes);
        gl::BindVertexArray(sky_vao);
        for (int y = 0; y < kLatticeUp; ++y) {
            gl::BindFramebuffer(GL_FRAMEBUFFER, lattice_fbo[y]);
            gl::Uniform1i(lattice_up, y);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        gl::ActiveTexture(GLenum(GL_TEXTURE0 + kLatticeUnit));
        glBindTexture(GL_TEXTURE_3D, lattice_tex);
        gl::ActiveTexture(GL_TEXTURE0);
    }
    // the lighting's uniforms for the program in use, seen from cam (csm: the cascades too)
    // (way: the way it looks, if it is one view: flood_mask)
    void light_uniforms(const SceneLoc& l, const Camera& cam, bool csm, const float* way = nullptr) {
        if (l.u_lighting < 0) return;
        gl::Uniform1f(l.u_lighting, lighting);
        gl::Uniform1f(l.u_lamps_only, lighting > 0 && lamps_only ? 1.0f : 0.0f);
        gl::Uniform3f(l.u_sun_shift, sun_rgb[0] - 1.0f, sun_rgb[1] - 1.0f, sun_rgb[2] - 1.0f);
        if (lighting <= 0) return;
        const float strength = std::clamp(sun_now(), 0.0f, 1.0f);
        // (a weak sun: more of the light from all round)
        const float amb = 0.62f + 0.12f * (1.0f - strength);
        const float direct = (1.08f - amb) / std::max(sun[1], 0.35f) * strength;
        gl::Uniform3f(l.u_sun, sun[0], sun[1], sun[2]);
        gl::Uniform3f(l.u_light_sun, 1.0f * direct * sun_rgb[0], 0.96f * direct * sun_rgb[1], 0.88f * direct * sun_rgb[2]);
        gl::Uniform3f(l.u_light_sky, 0.92f * amb * ambient[0], 0.98f * amb * ambient[1], 1.1f * amb * ambient[2]);
        gl::Uniform3f(l.u_light_ground, 0.82f * amb * ambient[0], 0.78f * amb * ambient[1], 0.72f * amb * ambient[2]);
        // (a darker sky outshines the lamps less)
        gl::Uniform1f(l.u_lamp_dim, 0.75f * std::clamp((ambient[0] + ambient[1] + ambient[2]) / 3.0f, 0.0f, 1.0f));
        // the lamps (their grid)
        gl::Uniform3f(l.u_cam_world, float(cam.x), float(cam.y), float(cam.z));
        gl::Uniform4f(l.u_lgrid, lamp_grid_at[0], lamp_grid_at[1], lamp_grid_at[2], 0.0f);
        gl::Uniform2i(l.u_lgrid_n, lamp_grid[0], lamp_grid[1]);
        gl::Uniform1i(l.u_baked, baked ? 1 : 0);
        if (l.u_pdata_at >= 0) gl::Uniform2i(l.u_pdata_at, baked ? pdata_at[0] : 0, baked ? pdata_at[1] : 0);
        if (l.u_floods >= 0) {
            gl::Uniform2i(l.u_floods, floods_at, int(floods.size()));
            gl::Uniform1i(l.u_flood_mask, flood_mask(cam, way));
        }
        if (l.u_ft_n >= 0) {
            gl::Uniform1i(l.u_ft_n, ft_n);
            if (ft_n > 0) gl::Uniform4fv(l.u_ft, ft_n * 3, ft_data), gl::Uniform4iv(l.u_ft_of, kMaxFloods / 4, ft_of);
        }
        if (l.u_box >= 0 && boxes > 0) gl::Uniform4fv(l.u_box, boxes, box);
        if (l.u_hl_n >= 0) {
            gl::Uniform1i(l.u_hl_n, hl_now);
            if (hl_now > 0) gl::Uniform4fv(l.u_hl, hl_now * 2, hl_data);
            if (l.u_hl_shadows >= 0) gl::Uniform1i(l.u_hl_shadows, std::min(hl_shadows, hl_now));
            if (l.u_hl_side >= 0 && hl_shadows > 0) {
                gl::Uniform4fv(l.u_hl_side, hl_shadows, hl_side);
                gl::Uniform4fv(l.u_hl_map, hl_shadows, hl_map);
                gl::Uniform1i(l.u_hl_wide, hl_quality > 0 ? 1 : 0);
            }
        }
        if (l.u_csm_end < 0) return;
        const bool on = csm && csm_ready;
        gl::Uniform4f(l.u_csm_end, kCsmEnd[0], kCsmEnd[1], kCsmEnd[2], kCsmEnd[3]);
        gl::Uniform1f(l.u_csm_on, on ? 1.0f : 0.0f);
        if (!on) return;
        gl::UniformMatrix4fv(l.u_csm_mat, kCascades, GL_TRUE, csm_mat);
        gl::Uniform3f(l.u_csm_shift, float(cam.x - csm_ref[0]), float(cam.y - csm_ref[1]), float(cam.z - csm_ref[2]));
        gl::Uniform4f(l.u_csm_texel, csm_texel[0], csm_texel[1], csm_texel[2], csm_texel[3]);
        gl::UniformMatrix4fv(l.u_above_mat, 1, GL_TRUE, csm_mat + kCascades * 16);
        gl::Uniform1f(l.u_above_texel, csm_texel[kCascades]);
    }
    // The cascades: about the camera, each a slice of what it sees (a sphere round it, so that turning
    // does not change its size), squared to the sun and moved by whole texels (no crawling edges).
    void draw_csm(const SceneFrame& f) {
        csm_ready = false;
        if (!csm_prog || lighting <= 0 || !f.mesh || !mesh_ok || f.backdrop) return;
        const gl::GpuZone z("sun shadows");
        // (as many layers as the headlights' shadows need; more of them at once, not one by one as cars come near)
        static constexpr int kHeadLayers[5][3] = {{0, 0, 0}, {1, 1, 2}, {1, 2, 3}, {1, 3, 4}, {1, 4, 6}};
        const int layers = kCascades + 1 + (f.headlights && hl_prog ? kHeadLayers[hl_cast][hl_quality] : 0);
        if (csm_fbo && layers != csm_layers && layers > kCascades + 1) {
            glDeleteTextures(1, &csm_tex);
            gl::DeleteFramebuffers(1, &csm_fbo);
            csm_tex = csm_fbo = 0;
        }
        if (!csm_fbo) {
            csm_layers = layers;
            csm_turn = -1;
            glGenTextures(1, &csm_tex);
            glBindTexture(GL_TEXTURE_2D_ARRAY, csm_tex);
            gl::TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_DEPTH_COMPONENT32F, kCsmSize, kCsmSize, layers, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, 0x884C /* GL_TEXTURE_COMPARE_MODE */, 0x884E /* GL_COMPARE_REF_TO_TEXTURE */);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, 0x884D /* GL_TEXTURE_COMPARE_FUNC */, GL_LEQUAL);
            gl::GenFramebuffers(1, &csm_fbo);
            gl::BindFramebuffer(GL_FRAMEBUFFER, csm_fbo);
            gl::FramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, csm_tex, 0, 0);
            glDrawBuffer(GL_NONE);
            glReadBuffer(GL_NONE);
            if (gl::CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OpenGL: no sun shadows (their picture cannot be drawn into)");
                gl::DeleteProgram(csm_prog);
                csm_prog = 0;
                return;
            }
        }
        ensure_mesh(*f.mesh);
        const Camera& cam = *f.cam;
        const Mat3 view = view_matrix(cam);
        const float scale = float(f.height) / 200.0f;
        const double tx = (double(f.width) * 0.5 + std::fabs(double(cam.shift_x * f.unit_x))) / std::max(1e-3f, cam.focal * f.unit_x);
        const double cy = double(cam.center_y * scale);
        const double ty = std::max(cy, double(f.height) - cy) / std::max(1e-3f, cam.focal * scale);
        const double k = tx * tx + ty * ty;
        // the sun's axes
        double L[3] = {sun[0], std::max(double(sun[1]), 0.05), sun[2]};
        {
            const double len = std::sqrt(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
            for (double& c : L) c /= len;
        }
        double X[3] = {L[2], 0.0, -L[0]};
        {
            const double len = std::sqrt(X[0] * X[0] + X[2] * X[2]);
            if (len > 1e-6) X[0] /= len, X[2] /= len;
            else X[0] = 1.0, X[2] = 0.0;
        }
        double Y[3] = {L[1] * X[2] - L[2] * X[1], L[2] * X[0] - L[0] * X[2], L[0] * X[1] - L[1] * X[0]};
        const float moved[3] = {float(cam.x - csm_ref[0]), float(cam.y - csm_ref[1]), float(cam.z - csm_ref[2])};
        // The two far cascades and the picture from above in turn, one a picture: they hardly change from
        // one to the next. All of them after a cut, on another track or under another sun.
        const float way[3] = {float(-view.m[2][0]), float(-view.m[2][1]), float(-view.m[2][2])};
        const bool turn = csm_turn >= 0 && csm_serial == f.mesh->serial && std::memcmp(csm_sun, sun, sizeof csm_sun) == 0 &&
                          std::fabs(csm_k - k) < 0.05 * k && moved[0] * moved[0] + moved[1] * moved[1] + moved[2] * moved[2] < 1000.0f * 1000.0f &&
                          way[0] * csm_way[0] + way[1] * csm_way[1] + way[2] * csm_way[2] > 0.95f;
        csm_turn = turn ? (csm_turn + 1) % 3 : 0;
        csm_serial = f.mesh->serial;
        csm_k = k;
        std::memcpy(csm_sun, sun, sizeof csm_sun);
        std::memcpy(csm_way, way, sizeof csm_way);
        csm_ref[0] = cam.x;
        csm_ref[1] = cam.y;
        csm_ref[2] = cam.z;
        gl::BindFramebuffer(GL_FRAMEBUFFER, csm_fbo);
        glViewport(0, 0, kCsmSize, kCsmSize);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_BLEND);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        glEnable(GL_DEPTH_TEST);
        glEnable(0x864F /* GL_DEPTH_CLAMP */);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(0.0f, 2.0f);
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LESS);
        glClearDepth(1.0);
        gl::UseProgram(csm_prog);
        bind_scene_textures();
        for (int i = 0; i < 3; ++i) {
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kMeshUnit + i));
            glBindTexture(GL_TEXTURE_BUFFER, mesh_tex[i]);
        }
        gl::ActiveTexture(GL_TEXTURE0);
        gl::Uniform3f(csm_cam_loc, cam.x, cam.y, cam.z);
        gl::Uniform1i(csm_anim_loc, f.anim_counter);
        gl::BindVertexArray(sky_vao);
        double near_d = 0;
        for (int i = 0; i <= kCascades; ++i) {
            const bool above = i == kCascades;
            if (turn && i >= 2 && csm_turn != i - 2) {
                // (as it was, from where the camera is now)
                float* was = csm_mat + i * 16;
                for (int r = 0; r < 3; ++r) was[r * 4 + 3] += was[r * 4] * moved[0] + was[r * 4 + 1] * moved[1] + was[r * 4 + 2] * moved[2];
                if (!above) near_d = kCsmEnd[i];
                continue;
            }
            double radius, mid[3];
            if (above) {
                // (straight down, round the camera)
                L[0] = L[2] = 0.0, L[1] = 1.0;
                X[0] = 1.0, X[1] = X[2] = 0.0;
                Y[0] = Y[1] = 0.0, Y[2] = -1.0;
                radius = kAboveReach;
                mid[0] = mid[1] = mid[2] = 0.0;
            } else {
                const double fd = kCsmEnd[i], n1 = near_d + 128.0, f1 = fd + 128.0;
                // (the middle along the view that is as far from the slice's near corners as from its far ones)
                const double c = std::min(fd, ((f1 * f1 - n1 * n1) * k + fd * fd - near_d * near_d) / (2.0 * (fd - near_d)));
                radius = std::ceil(std::sqrt(f1 * f1 * k + (fd - c) * (fd - c)) / 64.0) * 64.0;
                near_d = fd;
                // the middle (world, from the camera): straight ahead, camera -> world is the view's transpose
                for (int j = 0; j < 3; ++j) mid[j] = -c * view.m[2][j];
            }
            const double texel = 2.0 * radius / kCsmSize;
            // (by whole texels across the sun's view, in the track's own coordinates)
            const double at[3] = {mid[0] + cam.x, mid[1] + cam.y, mid[2] + cam.z};
            const double ax = at[0] * X[0] + at[1] * X[1] + at[2] * X[2], ay = at[0] * Y[0] + at[1] * Y[1] + at[2] * Y[2];
            const double sx = std::floor(ax / texel) * texel - ax, sy = std::floor(ay / texel) * texel - ay;
            for (int j = 0; j < 3; ++j) mid[j] += X[j] * sx + Y[j] * sy;
            const double reach = above ? 20000.0 : std::max(radius * 1.5, 3000.0);
            float* m = csm_mat + i * 16;
            const double rows[3][3] = {{X[0] / radius, X[1] / radius, X[2] / radius}, {Y[0] / radius, Y[1] / radius, Y[2] / radius}, {-L[0] / reach, -L[1] / reach, -L[2] / reach}};
            for (int r = 0; r < 3; ++r) {
                for (int j = 0; j < 3; ++j) m[r * 4 + j] = float(rows[r][j]);
                m[r * 4 + 3] = float(-(rows[r][0] * mid[0] + rows[r][1] * mid[1] + rows[r][2] * mid[2]));
            }
            m[12] = m[13] = m[14] = 0.0f;
            m[15] = 1.0f;
            csm_texel[i] = float(texel);
            gl::FramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, csm_tex, 0, i);
            glClear(GL_DEPTH_BUFFER_BIT);
            gl::UniformMatrix4fv(csm_mat_loc, 1, GL_TRUE, m);
            prof::count("draw calls", 1);
            glDrawArrays(GL_TRIANGLES, 0, GLsizei(f.mesh->tri_count() * 3));
        }
        glDisable(GL_POLYGON_OFFSET_FILL);
        glDisable(0x864F /* GL_DEPTH_CLAMP */);
        glDisable(GL_DEPTH_TEST);
        gl::BindVertexArray(0);
        csm_ready = true;
    }
    // Where each one's map goes: the player's car's two, then the others, in as few layers as will do.
    // Returns how many found room.
    int place_head_shadows(int casting) {
        static constexpr int kOwnSize[3] = {512, 1024, 2048}, kSize[3] = {512, 1024, 1024};
        int layer = kCascades + 1, x = 0, y = 0, size = 0;
        for (int i = 0; i < casting; ++i) {
            const int s = i < hl_own ? kOwnSize[hl_quality] : kSize[hl_quality];
            if (size && (s != size || y >= kCsmSize)) ++layer, x = y = 0;
            if (layer >= csm_layers) return i;
            size = s;
            hl_map[i * 4] = float(x), hl_map[i * 4 + 1] = float(y), hl_map[i * 4 + 2] = float(s), hl_map[i * 4 + 3] = float(layer);
            x += s;
            if (x >= kCsmSize) x = 0, y += s;
        }
        return casting;
    }
    // (ours) What the headlights with shadows see: the track and the moving objects, but for the car each
    // is on (after draw_csm, whose texture's last layers these are).
    void draw_head_shadows(const SceneFrame& f) {
        hl_shadows = 0;
        const int casting = csm_ready ? place_head_shadows(hl_casting) : 0;
        if (casting <= 0) return;
        const gl::GpuZone zone("headlight shadows");
        gl::BindFramebuffer(GL_FRAMEBUFFER, csm_fbo);
        glEnable(GL_SCISSOR_TEST);  // (only its square cleared)
        glDisable(GL_CULL_FACE);
        glDisable(GL_BLEND);
        glDisable(GL_STENCIL_TEST);
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(0.0f, 2.0f);
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LESS);
        glClearDepth(1.0);
        bind_scene_textures();
        for (int i = 0; i < 3; ++i) {
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kMeshUnit + i));
            glBindTexture(GL_TEXTURE_BUFFER, mesh_tex[i]);
        }
        gl::ActiveTexture(GL_TEXTURE0);
        const bool objects = hl_prog && objects_there && shadow_count > 0 && list_shadow.count > 0;
        if (objects) bind_objects();
        gl::BindVertexArray(sky_vao);
        for (int i = 0; i < casting; ++i) {
            const float *at = hl_data + i * 8, *way = at + 4;
            const float reach = way[3], t = kHeadShadowTan;
            float s[3] = {way[2], 0.0f, -way[0]};
            const float len = std::sqrt(s[0] * s[0] + s[2] * s[2]);
            if (len > 1e-3f) s[0] /= len, s[2] /= len;
            else s[0] = 1.0f, s[2] = 0.0f;
            const float high[3] = {way[1] * s[2] - way[2] * s[1], way[2] * s[0] - way[0] * s[2], way[0] * s[1] - way[1] * s[0]};
            float m[16]{};
            for (int c = 0; c < 3; ++c) {
                m[c] = s[c] / t;
                m[4 + c] = high[c] / t;
                m[8 + c] = way[c] * (reach + kHeadShadowNear) / (reach - kHeadShadowNear);
                m[12 + c] = way[c];
            }
            for (int r = 0; r < 4; ++r) m[r * 4 + 3] = -(m[r * 4] * at[0] + m[r * 4 + 1] * at[1] + m[r * 4 + 2] * at[2]);
            m[11] -= 2.0f * reach * kHeadShadowNear / (reach - kHeadShadowNear);
            std::memcpy(hl_side + i * 4, s, sizeof s);
            hl_side[i * 4 + 3] = hl_count[i];
            const GLint mx = GLint(hl_map[i * 4]), my = GLint(hl_map[i * 4 + 1]), ms = GLint(hl_map[i * 4 + 2]);
            glViewport(mx, my, ms, ms);
            glScissor(mx, my, ms, ms);
            gl::FramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, csm_tex, 0, GLint(hl_map[i * 4 + 3]));
            glClear(GL_DEPTH_BUFFER_BIT);
            gl::UseProgram(csm_prog);
            gl::Uniform3f(csm_cam_loc, f.cam->x, f.cam->y, f.cam->z);
            gl::Uniform1i(csm_anim_loc, f.anim_counter);
            gl::UniformMatrix4fv(csm_mat_loc, 1, GL_TRUE, m);
            prof::count("draw calls", objects ? 2 : 1);
            glDrawArrays(GL_TRIANGLES, 0, GLsizei(f.mesh->tri_count() * 3));
            if (objects) {
                GLuint skip[2]{};
                if (const int o = hl_object[i]; o >= 0 && size_t(o) < object_shadow.size() && object_shadow[size_t(o)] >= 0)
                    skip[object_shadow[size_t(o)] / 32] |= 1u << (object_shadow[size_t(o)] % 32);
                gl::UseProgram(hl_prog);
                gl::Uniform1i(hl_first_loc, list_shadow.first);
                gl::Uniform1i(hl_anim_loc, f.anim_counter);
                gl::Uniform2ui(hl_skip_loc, skip[0], skip[1]);
                gl::UniformMatrix4fv(hl_mat_loc, 1, GL_TRUE, m);
                glDrawArrays(GL_TRIANGLES, 0, list_shadow.count * 3);
            }
            ++hl_shadows;
        }
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_POLYGON_OFFSET_FILL);
        glDisable(GL_DEPTH_TEST);
        gl::BindVertexArray(0);
    }
    // (ours) The cars' shadows from the floodlights: each car near the camera in a floodlight's cone,
    // seen from the middle of the floodlight's row (all of a row's lights cast the one shadow; one of
    // no row, its own) in a square of the floodlights' maps' last layer just wide enough for the car
    // (the moving objects that cast shadows drawn into it, so a car's shadow falls on another too).
    // The nearest cars first, as many as there are squares; of each, the brightest few rows on it.
    // (After draw_floods.)
    void draw_flood_cars(const SceneFrame& f) {
        ft_n = 0;
        std::fill(std::begin(ft_of), std::end(ft_of), 0);
        if (ft_lights <= 0 || lighting <= 0 || f.backdrop || !floods_ok || !flood_tex || floods.empty() || flood_layers != int(floods.size()) + 1 || !f.objects || !f.cam) return;
        if (!hl_prog || !objects_there || shadow_count <= 0 || list_shadow.count <= 0) return;
        const Camera& cam = *f.cam;
        // (the rows: where their middle is, their lights)
        struct Row {
            int row;
            double at[3];
            std::vector<int> k;
        };
        std::vector<Row> rows;
        for (size_t k = 0; k < floods.size(); ++k) {
            const int row = floods[k].row;
            auto it = row < 0 ? rows.end() : std::find_if(rows.begin(), rows.end(), [row](const Row& g) { return g.row == row; });
            if (it == rows.end()) rows.push_back({row, {0, 0, 0}, {}}), it = rows.end() - 1;
            it->k.push_back(int(k));
        }
        for (Row& g : rows) {
            for (int k : g.k)
                for (int c = 0; c < 3; ++c) g.at[c] += floods[size_t(k)].at[c];
            for (double& c : g.at) c /= double(g.k.size());
        }
        struct Pick {
            float dist;
            double score;  // (about how much of its lights' light gets to the car)
            int g;
            float at[3], r;  // (from the camera)
        };
        std::vector<Pick> picks;
        for (size_t i = 0; i < f.objects->size() && i < object_shadow.size(); ++i) {
            const SceneObject& o = (*f.objects)[i];
            if (!o.car || o.radius <= 0 || object_shadow[i] < 0) continue;
            const float dist = std::sqrt(o.at[0] * o.at[0] + o.at[1] * o.at[1] + o.at[2] * o.at[2]);
            if (dist > kFloodCarsReach) continue;
            const double r = o.radius * 1.1;
            for (size_t gi = 0; gi < rows.size(); ++gi) {
                const Row& g = rows[gi];
                const double mid[3] = {o.at[0] + cam.x - g.at[0], o.at[1] + cam.y - g.at[1], o.at[2] + cam.z - g.at[2]};
                if (std::sqrt(mid[0] * mid[0] + mid[1] * mid[1] + mid[2] * mid[2]) < 1.5 * r + kFloodNear) continue;
                double score = 0;
                for (int k : g.k) {
                    const Flood& l = floods[size_t(k)];
                    const double v[3] = {o.at[0] + cam.x - l.at[0], o.at[1] + cam.y - l.at[1], o.at[2] + cam.z - l.at[2]};
                    const double d = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                    if (d > l.reach + r || d < r) continue;
                    const double along = (v[0] * l.way[0] + v[1] * l.way[1] + v[2] * l.way[2]) / d;
                    if (std::acos(std::clamp(along, -1.0, 1.0)) - std::asin(r / d) > std::atan(l.tan)) continue;
                    const double x = d * d / (l.reach * l.reach), edge = 1.0 / std::sqrt(1.0 + l.tan * l.tan);
                    score += (1.0 - x * x) * (1.0 - x * x) * std::clamp((along - edge) / (0.15 * (1.0 - edge)) + 0.2, 0.0, 1.0) / (d * d);
                }
                if (score > 0) picks.push_back({dist, score, int(gi), {o.at[0], o.at[1], o.at[2]}, float(r)});
            }
        }
        // (by car, nearest first; of a car's, the brightest first, as many as ft_lights, leaving out
        // those that give it under a seventh of what its brightest one does)
        std::stable_sort(picks.begin(), picks.end(), [](const Pick& a, const Pick& b) { return a.dist != b.dist ? a.dist < b.dist : a.score > b.score; });
        {
            size_t kept = 0;
            double best = 0;
            int of_car = 0;
            for (size_t i = 0; i < picks.size(); ++i) {
                if (i == 0 || picks[i].dist != picks[i - 1].dist) best = picks[i].score, of_car = 0;
                if (picks[i].score >= best * 0.15 && of_car < ft_lights) picks[kept++] = picks[i], ++of_car;
            }
            picks.resize(kept);
        }
        if (picks.empty()) return;
        if (picks.size() > size_t(kFloodTiles)) picks.resize(size_t(kFloodTiles));
        const gl::GpuZone zone("floodlight car shadows");
        gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, flood_fbo);
        gl::FramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, flood_tex, 0, flood_layers - 1);
        glDrawBuffer(GL_NONE);
        glEnable(GL_SCISSOR_TEST);  // (only its square cleared)
        glDisable(GL_CULL_FACE);
        glDisable(GL_BLEND);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(0.0f, 2.0f);
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LESS);
        glClearDepth(1.0);
        bind_scene_textures();
        bind_objects();
        gl::BindVertexArray(sky_vao);
        gl::UseProgram(hl_prog);
        gl::Uniform1i(hl_first_loc, list_shadow.first);
        gl::Uniform1i(hl_anim_loc, f.anim_counter);
        gl::Uniform2ui(hl_skip_loc, 0u, 0u);
        // (the fewer, the larger: 1, 2, 4 or 8 across, as in the shader's flood_cars)
        const int n_tiles = int(picks.size()), across = n_tiles <= 1 ? 1 : n_tiles <= 4 ? 2 : n_tiles <= 16 ? 4 : 8;
        const int tile = flood_size / across;
        for (const Pick& p : picks) {
            const int j = ft_n;
            const Row& g = rows[size_t(p.g)];
            const double rel[3] = {g.at[0] - cam.x, g.at[1] - cam.y, g.at[2] - cam.z};  // (the row's middle, from the camera)
            double way[3] = {p.at[0] - rel[0], p.at[1] - rel[1], p.at[2] - rel[2]};
            const double d = std::sqrt(way[0] * way[0] + way[1] * way[1] + way[2] * way[2]);
            for (double& c : way) c /= d;
            double s[3] = {way[2], 0.0, -way[0]};
            const double len = std::sqrt(s[0] * s[0] + s[2] * s[2]);
            if (len > 1e-6) s[0] /= len, s[2] /= len;
            else s[0] = 1.0, s[2] = 0.0;
            const double high[3] = {way[1] * s[2] - way[2] * s[1], way[2] * s[0] - way[0] * s[2], way[0] * s[1] - way[1] * s[0]};
            const double t = p.r / std::sqrt(d * d - double(p.r) * p.r);
            // (as far as the shadow of a car about as high as it is round, under a light this high above it)
            const double up = std::max(-way[1], 0.1);
            const double n = std::max(d - p.r, kFloodNear), fr = d + p.r + std::min(p.r / up, 8.0 * p.r);
            float m[16]{};
            for (int c = 0; c < 3; ++c) {
                m[c] = float(s[c] / t);
                m[4 + c] = float(high[c] / t);
                m[8 + c] = float(way[c] * (fr + n) / (fr - n));
                m[12 + c] = float(way[c]);
            }
            for (int r = 0; r < 4; ++r) m[r * 4 + 3] = float(-(m[r * 4] * rel[0] + m[r * 4 + 1] * rel[1] + m[r * 4 + 2] * rel[2]));
            m[11] -= float(2.0 * fr * n / (fr - n));
            float* o = ft_data + j * 12;
            o[0] = float(way[0]), o[1] = float(way[1]), o[2] = float(way[2]), o[3] = float(t);
            o[4] = float(s[0]), o[5] = float(s[1]), o[6] = float(s[2]), o[7] = float(n);
            o[8] = float(g.at[0]), o[9] = float(g.at[1]), o[10] = float(g.at[2]), o[11] = float(fr);
            for (int k : g.k) ft_of[k] |= int(1u << j);
            const GLint x = (j % across) * tile, y = (j / across) * tile;
            glViewport(x, y, tile, tile);
            glScissor(x, y, tile, tile);
            glClear(GL_DEPTH_BUFFER_BIT);
            gl::UniformMatrix4fv(hl_mat_loc, 1, GL_TRUE, m);
            prof::count("draw calls", 1);
            glDrawArrays(GL_TRIANGLES, 0, list_shadow.count * 3);
            ++ft_n;
        }
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_POLYGON_OFFSET_FILL);
        glDisable(GL_DEPTH_TEST);
        gl::BindVertexArray(0);
        bind_lamps();
    }
    // the sun's shadows: what casts one this frame (SceneObject), seen from the sun
    GLuint shadow_prog = 0, shadow_fbo = 0, shadow_tex = 0, shadow_sampler = 0;
    GLuint cells_prog = 0, cells_fbo[2]{}, cells_tex[2]{};  // (ours) its cells (kShadowCellsFs)
    GLint cells_step = -1;
    bool cells_ok = false;  // (the scene's programs look at them)
    void draw_shadow_cells() {
        constexpr int kSize = kShadowGrid * kShadowTile / kShadowCell;
        if (!cells_tex[0]) {
            cells_step = gl::GetUniformLocation(cells_prog, "u_step");
            glGenTextures(2, cells_tex);
            gl::GenFramebuffers(2, cells_fbo);
            for (int i = 0; i < 2; ++i) {
                glBindTexture(GL_TEXTURE_2D, cells_tex[i]);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RG32F, kSize, kSize, 0, GL_RG, GL_FLOAT, nullptr);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                gl::BindFramebuffer(GL_FRAMEBUFFER, cells_fbo[i]);
                gl::FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, cells_tex[i], 0);
            }
        }
        gl::UseProgram(cells_prog);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        // (the rows of squares in use)
        glViewport(0, 0, kSize, (shadow_count + kShadowGrid - 1) / kShadowGrid * (kShadowTile / kShadowCell));
        gl::ActiveTexture(GL_TEXTURE0);
        for (int i = 0; i < 2; ++i) {
            gl::BindFramebuffer(GL_FRAMEBUFFER, cells_fbo[i]);
            glBindTexture(GL_TEXTURE_2D, i ? cells_tex[0] : shadow_tex);
            gl::Uniform1i(cells_step, i);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        gl::ActiveTexture(GLenum(GL_TEXTURE0 + kShadowCellUnit));
        glBindTexture(GL_TEXTURE_2D, cells_tex[1]);
        gl::ActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    GLint sh_first = -1, sh_anim = -1, sh_c = -1, sh_x = -1, sh_y = -1, sh_l = -1;
    int shadow_count = 0;
    float shadow_c[kMaxShadows * 4]{}, shadow_x[kMaxShadows * 4]{}, shadow_y[kMaxShadows * 4]{}, shadow_l[kMaxShadows * 4]{};
    std::vector<float> object_parts;
    std::vector<int> object_shadow;

    // Which objects cast a shadow (the nearest), and how the sun sees each.
    void find_shadows(const SceneFrame& f) {
        shadow_count = 0;
        object_shadow.assign(f.objects->size(), -1);
        if (!shadow_prog || !quality.shadows || f.backdrop) return;
        std::vector<std::pair<float, size_t>> order;
        for (size_t i = 0; i < f.objects->size(); ++i) {
            const SceneObject& o = (*f.objects)[i];
            if (o.radius <= 0) continue;
            const float dist = std::sqrt(o.at[0] * o.at[0] + o.at[1] * o.at[1] + o.at[2] * o.at[2]);
            const float limit = o.car || o.radius < 400.0f ? 20000.0f : 45000.0f;
            if (dist > limit) continue;
            // (big things first: their shadows are the ones that would be missed)
            order.push_back({o.shadow_only || o.own ? 0.0f : o.car ? dist * 0.5f : o.radius >= 400.0f ? dist * 0.3f : dist, i});
        }
        std::sort(order.begin(), order.end());
        for (const auto& [dist, i] : order) {
            if (shadow_count >= kMaxShadows) break;
            const SceneObject& o = (*f.objects)[i];
            const int k = shadow_count++;
            object_shadow[i] = k;
            // (in a tunnel: lamps overhead)
            float l[3] = {sun[0], std::max(sun[1], 0.12f), sun[2]};
            if (o.sheltered) l[0] = l[2] = 0.0f, l[1] = 1.0f;
            const float len = std::sqrt(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
            for (float& v : l) v /= len;
            float x[3] = {l[2], 0.0f, -l[0]};
            const float xl = std::sqrt(x[0] * x[0] + x[2] * x[2]);
            if (xl > 1e-3f) x[0] /= xl, x[2] /= xl;
            else x[0] = 1.0f, x[2] = 0.0f;
            const float y[3] = {l[1] * x[2] - l[2] * x[1], l[2] * x[0] - l[0] * x[2], l[0] * x[1] - l[1] * x[0]};
            const float r = o.radius * 1.03f;
            const bool low = o.car || o.radius < 400.0f;  // (on the ground: its shadow is near it)
            const float reach = low ? r + 500.0f / std::max(l[1], 0.2f) : 40000.0f;
            const float strength = std::clamp(sun_now(), 0.0f, 1.0f);
            // (lit: how much of the sun gets past it, the lighting does the rest)
            float dark = lighting > 0 && !o.sheltered ? 1.0f : o.sheltered ? 0.45f : 0.3f + 0.25f * strength;
            {  // (faded out towards how far they are drawn, not gone at once)
                const float od = std::sqrt(o.at[0] * o.at[0] + o.at[1] * o.at[1] + o.at[2] * o.at[2]);
                const float lim = o.car || o.radius < 400.0f ? 20000.0f : 45000.0f;
                if (!o.own && !o.shadow_only) dark *= std::clamp((lim - od) / (lim * 0.2f), 0.0f, 1.0f);
            }
            const float soft = o.sheltered ? 0.2f : 0.16f - 0.11f * strength;  // (a weak sun: a hazy one)
            const float values[4][4] = {{o.at[0], o.at[1], o.at[2], r}, {x[0], x[1], x[2], reach}, {y[0], y[1], y[2], soft}, {l[0], l[1], l[2], dark}};
            std::memcpy(shadow_c + k * 4, values[0], sizeof values[0]);
            std::memcpy(shadow_x + k * 4, values[1], sizeof values[1]);
            std::memcpy(shadow_y + k * 4, values[2], sizeof values[2]);
            std::memcpy(shadow_l + k * 4, values[3], sizeof values[3]);
        }
    }

    void draw_shadows(const SceneFrame& f) {
        if (!shadow_count || !list_shadow.count) return;
        const gl::GpuZone z("shadows");
        if (!shadow_fbo) {
            glGenTextures(1, &shadow_tex);
            glBindTexture(GL_TEXTURE_2D, shadow_tex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, kShadowGrid * kShadowTile, kShadowGrid * kShadowTile, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            gl::GenFramebuffers(1, &shadow_fbo);
            gl::BindFramebuffer(GL_FRAMEBUFFER, shadow_fbo);
            gl::FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, shadow_tex, 0);
            glDrawBuffer(GL_NONE);
            glReadBuffer(GL_NONE);
            if (gl::CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OpenGL: no shadows (their picture cannot be drawn into)");
                gl::DeleteProgram(shadow_prog);
                shadow_prog = 0;
                shadow_count = 0;
            }
        }
        if (!shadow_prog) return;
        bind_scene_textures();
        gl::BindFramebuffer(GL_FRAMEBUFFER, shadow_fbo);
        glViewport(0, 0, kShadowGrid * kShadowTile, kShadowGrid * kShadowTile);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_BLEND);
        glDisable(GL_STENCIL_TEST);
        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LESS);
        glClearDepth(1.0);
        glClear(GL_DEPTH_BUFFER_BIT);
        gl::UseProgram(shadow_prog);
        gl::Uniform1i(sh_first, list_shadow.first);
        gl::Uniform1i(sh_anim, f.anim_counter);
        gl::Uniform4fv(sh_c, shadow_count, shadow_c);
        gl::Uniform4fv(sh_x, shadow_count, shadow_x);
        gl::Uniform4fv(sh_y, shadow_count, shadow_y);
        gl::Uniform4fv(sh_l, shadow_count, shadow_l);
        bind_objects();
        gl::BindVertexArray(sky_vao);
        prof::count("draw calls", 1);
        prof::count("shadows", double(shadow_count));
        glDrawArrays(GL_TRIANGLES, 0, list_shadow.count * 3);
        glDisable(GL_DEPTH_TEST);
        if (cells_ok) draw_shadow_cells();
    }
    void shadow_uniforms(const SceneLoc& l, const SceneFrame& f, bool on) {
        if (l.u_shadows < 0) return;
        const int n = on ? shadow_count : 0;
        gl::Uniform1i(l.u_shadows, n);
        if (!n) return;
        gl::Uniform4fv(l.u_shadow_c, n, shadow_c);
        gl::Uniform4fv(l.u_shadow_x, n, shadow_x);
        gl::Uniform4fv(l.u_shadow_y, n, shadow_y);
        gl::Uniform4fv(l.u_shadow_l, n, shadow_l);
        gl::Uniform1f(l.u_shadow_pixel, 1.0f / std::max(1e-3f, f.cam->focal * float(f.height) / 200.0f));
        gl::Uniform1f(l.u_self_shadow, self_shadow);
    }
    Camera object_cam{};  // the camera the parts' origins are from
    bool objects_there = false;

    void fill_object_texture(int i, GLenum format, const void* data, size_t bytes, GLenum usage) {
        if (!object_buf[0]) {
            gl::GenBuffers(3, object_buf);
            glGenTextures(3, object_tex);
        }
        gl::BindBuffer(GL_TEXTURE_BUFFER, object_buf[i]);
        gl::BufferData(GL_TEXTURE_BUFFER, GLsizeiptr(std::max<size_t>(bytes, 16)), bytes ? data : nullptr, usage);
        glBindTexture(GL_TEXTURE_BUFFER, object_tex[i]);
        gl::TexBuffer(GL_TEXTURE_BUFFER, format, object_buf[i]);
    }

    // The frame's objects into the buffers; for the cube too (those that may be in it).
    void ensure_objects(const SceneFrame& f) {
        objects_there = object_prog && f.objects && !f.objects->empty();
        shadow_count = 0;
        if (!objects_there) return;
        find_shadows(f);
        ensure_mats();
        bool more = false;
        size_t live = 0;
        for (const SceneObject& o : *f.objects) live += object_first.count(o.mesh->serial);
        if (object_first.size() > 96 && live < f.objects->size()) {
            object_first.clear();
            object_tris.clear();
        }
        for (const SceneObject& o : *f.objects)
            if (!object_first.count(o.mesh->serial)) {
                object_first[o.mesh->serial] = uint32_t(object_tris.size() / (size_t(ObjectMesh::kTriTexels) * 4));
                const size_t at = object_tris.size();
                object_tris.insert(object_tris.end(), o.mesh->tris.begin(), o.mesh->tris.end());
                if (!mesh_cuts.empty()) {
                    std::vector<float> mine(object_tris.begin() + std::ptrdiff_t(at), object_tris.end());
                    cut_modes(mine, size_t(ObjectMesh::kTriTexels));
                    std::copy(mine.begin(), mine.end(), object_tris.begin() + std::ptrdiff_t(at));
                }
                more = true;
            }
        if (more) fill_object_texture(0, GL_RGBA32F, object_tris.data(), object_tris.size() * sizeof(float), GL_STATIC_DRAW);
        // (the parts' shadow numbers)
        object_parts = *f.object_parts;
        boxes = 0;
        for (size_t i = 0; i < f.objects->size(); ++i) {
            const SceneObject& o = (*f.objects)[i];
            int of = -1;  // (ours) its lattice
            if (lattice_prog && lamps.size() >= kLatticeLamps && o.radius > 0 && boxes < kLatticeObjects) {
                of = boxes++;
                float* b = box + of * 4;
                b[0] = o.at[0] + f.cam->x, b[1] = o.at[1] + f.cam->y, b[2] = o.at[2] + f.cam->z, b[3] = o.radius;
            }
            for (size_t pi = 0; pi < o.mesh->parts.size(); ++pi) {
                float* p5 = object_parts.data() + ((o.first_part + pi) * size_t(SceneFrame::kObjectTexels) + 5) * 4;
                p5[2] = float(object_shadow[i]);
                p5[3] = float(of);
            }
        }
        fill_object_texture(1, GL_RGBA32F, object_parts.data(), object_parts.size() * sizeof(float), GL_STREAM_DRAW);
        object_list.clear();
        const auto add = [&](const SceneObject& o, bool under, bool body) {
            const int32_t base = int32_t(object_first[o.mesh->serial]);
            for (size_t pi = 0; pi < o.mesh->parts.size(); ++pi) {
                const ObjectMesh::Range& g = o.mesh->parts[pi];
                const uint32_t from = under ? 0 : g.under, to = body ? g.count : g.under;
                for (uint32_t k = from; k < to; ++k) object_list.push_back({base + int32_t(g.first + k), int32_t(o.first_part + pi)});
            }
        };
        const auto range = [&](ListRange& l, auto&& fill) {
            l.first = GLint(object_list.size());
            fill();
            l.count = GLsizei(object_list.size()) - l.first;
        };
        range(list_plain, [&]() { for (const SceneObject& o : *f.objects) if (o.in_view && !o.car) add(o, true, true); });
        list_cars.clear();
        std::vector<std::pair<float, const SceneObject*>> cars;
        for (const SceneObject& o : *f.objects)
            if (o.in_view && o.car) cars.push_back({o.at[0] * o.at[0] + o.at[1] * o.at[1] + o.at[2] * o.at[2], &o});
        std::stable_sort(cars.begin(), cars.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        size_t car_tris = 0;
        for (const auto& [d2, o] : cars) {
            CarRange c;
            c.dist = std::sqrt(d2);
            range(c.under, [&]() { add(*o, true, false); });
            range(c.body, [&]() { add(*o, false, true); });
            car_tris += size_t(c.under.count + c.body.count);
            list_cars.push_back(c);
        }
        range(list_cube, [&]() { for (const SceneObject& o : *f.objects) if (!o.own && !o.shadow_only) add(o, true, true); });
        range(list_shadow, [&]() {
            for (size_t i = 0; i < f.objects->size(); ++i)
                if (object_shadow[i] >= 0) add((*f.objects)[i], true, true);
        });
        fill_object_texture(2, GL_RG32I, object_list.data(), object_list.size() * sizeof(object_list[0]), GL_STREAM_DRAW);
        object_cam = *f.cam;
        prof::count("object triangles", double(size_t(list_plain.count) + car_tris));
    }
    void bind_objects() {
        for (int i = 0; i < 3; ++i) {
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kMeshUnit + 3 + i));
            glBindTexture(GL_TEXTURE_BUFFER, object_tex[i]);
        }
        gl::ActiveTexture(GLenum(GL_TEXTURE0 + kMeshUnit + 2));
        glBindTexture(GL_TEXTURE_BUFFER, mesh_tex[2]);
        gl::ActiveTexture(GL_TEXTURE0);
    }
    // A vertex shader for one face or for a layer per instance.
    static std::string vertex_source(const char* src, bool layered) {
        std::string s(src);
        const size_t nl = s.find('\n') + 1;
        return s.substr(0, nl) + (layered ? "#extension GL_ARB_shader_viewport_layer_array : require\n#define LAYERED\nuniform int u_face_from;\n#define FACE (gl_InstanceID + u_face_from)\n" : "#define FACE 0\n") +
               s.substr(nl);
    }
    GLuint mesh_buf[3]{}, mesh_tex[3]{};  // triangles, parts, materials
    uint64_t mesh_serial = 0;
    bool mesh_mats = false;  // the materials' are there (ensure_textures makes them anew)
    bool mesh_ok = false;
    std::vector<GLint> mesh_first, pane_first;
    std::vector<GLsizei> pane_count;
    std::vector<GLsizei> mesh_count;
    float sun[3] = {0.45f, 0.75f, 0.48f};  // towards the sun (world; set_sun)
    float sun_strength = 1.0f;
    float rain = 0;  // (set_rain) how hard it rains: 0 not, 1 the usual
    float sun_now() const { return sun_strength * (1.0f - 0.65f * std::min(rain, 1.0f)); }  // (behind the rain's clouds)
    float sun_rgb[3] = {1.0f, 1.0f, 1.0f};  // its colour against the usual warm white (set_sun)
    // the sky's uniforms in each program (sky pass, scene)
    struct SkyLoc {
        GLint has_pano = -1, sky = -1, fill = -1, wide = -1, a = -1, b = -1, rot = -1, has_rgb = -1, dir = -1, face = -1, proj = -1, cam = -1, sun = -1, sun_shift = -1, moon_on = -1, moon_size = -1, moon_show = -1, overcast = -1;
        void find(GLuint p) {
            has_pano = gl::GetUniformLocation(p, "u_has_pano");
            sky = gl::GetUniformLocation(p, "u_sky");
            fill = gl::GetUniformLocation(p, "u_fill");
            wide = gl::GetUniformLocation(p, "u_wide");
            a = gl::GetUniformLocation(p, "u_a6");
            b = gl::GetUniformLocation(p, "u_b6");
            rot = gl::GetUniformLocation(p, "u_rot6");
            has_rgb = gl::GetUniformLocation(p, "u_has_rgb");
            dir = gl::GetUniformLocation(p, "u_sky_dir");
            face = gl::GetUniformLocation(p, "u_sky_face");
            proj = gl::GetUniformLocation(p, "u_sky_proj");
            cam = gl::GetUniformLocation(p, "u_sky_cam");
            sun = gl::GetUniformLocation(p, "u_sun_disc");
            sun_shift = gl::GetUniformLocation(p, "u_sun_shift");
            moon_on = gl::GetUniformLocation(p, "u_moon_on");
            moon_size = gl::GetUniformLocation(p, "u_moon_size");
            moon_show = gl::GetUniformLocation(p, "u_moon_show");
            overcast = gl::GetUniformLocation(p, "u_overcast");
            if (const GLint moon_tex_loc = gl::GetUniformLocation(p, "u_moon"); moon_tex_loc >= 0) gl::Uniform1i(moon_tex_loc, kMoonUnit);
            gl::Uniform1i(gl::GetUniformLocation(p, "u_pano_rgb"), 2);
        }
    };
    SkyLoc sky_loc, scene_sky_loc, track_sky_loc, layer_track_sky_loc, layer_sky_loc, object_sky_loc, layer_object_sky_loc;
    SkyLoc track_again_sky_loc, track_baked_sky_loc;
    // the picture (multisampled: drawn in ms_fbo, then resolved into fbo's colour texture)
    GLuint fbo = 0, color = 0, depth = 0;
    GLuint ms_fbo = 0, ms_color = 0, ms_depth = 0;
    int w = 0, h = 0, samples = 0;
    bool drawn = false;
    // (ours) the live screen (set_live_screen): its material, and its picture, kept here while the
    // picture above is the view's (swapped with it while it is drawn)
    int screen_mat = -1;
    bool screen_into = false, screen_pass = false;
    struct ScreenTarget {
        GLuint fbo = 0, color = 0, depth = 0, ms_fbo = 0, ms_color = 0, ms_depth = 0;
        int w = 0, h = 0, samples = 0;
        bool drawn = false;
    } screen;
    void swap_screen() {
        std::swap(fbo, screen.fbo);
        std::swap(color, screen.color);
        std::swap(depth, screen.depth);
        std::swap(ms_fbo, screen.ms_fbo);
        std::swap(ms_color, screen.ms_color);
        std::swap(ms_depth, screen.ms_depth);
        std::swap(w, screen.w);
        std::swap(h, screen.h);
        std::swap(samples, screen.samples);
        std::swap(drawn, screen.drawn);
    }
    Quality quality;
    float max_aniso = 1.0f;
    int max_samples = 1;
    // the arrays' sampler state as last set: filter, anisotropy, mipmaps
    int set_filter = -1, set_aniso = -1;
    // the track's textures
    const MaterialLibrary* lib = nullptr;
    uint64_t lib_serial = 0;
    std::shared_ptr<const std::vector<BakeCutout>> cutouts;  // (bake_cutouts of lib)
    uint64_t cutouts_of = 0;  // (MaterialLibrary::serial: the same materials in another copy of the track, the replay's)
    const PcxImage* pano_of = nullptr;
    uint64_t pano_serial = 0;
    Palette palette{};
    std::vector<uint8_t> shade_of;
    GLuint palette_tex = 0, shade_tex = 0, pano_tex = 0, pano_rgb_tex = 0;
    // replacement textures (core/texture_pack.h); remade when they change
    std::shared_ptr<const TexturePack> pack;
    bool pack_changed = false;
    std::shared_ptr<const FloodFrame> flood_frame;  // (set_flood_frame; its entries: the two after the materials')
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
        int gloss_layer = -1;  // its frames' gloss maps (TexturePack::load_gloss), after those
        int emit_layer = -1;   // its frames' emission maps (TexturePack::load_emit), after those
        bool bloom = false;    // its frames' glow maps (TexturePack::load_bloom) after the emission maps
    };
    // (ours) each material's first emission map (premultiplied, at its scale), for the lamps
    std::vector<RgbaImage> emit_cpu;
    // (ours) those whose emission maps differ between frames: each frame's picture (empty: no glow),
    // the picture each frame shows (distinct ones numbered from 0) and a frame showing each
    std::vector<std::vector<RgbaImage>> emit_cpu_frames;
    std::vector<std::vector<int>> emit_pic, emit_pic_frame;
    std::vector<int> emit_scale;
    std::vector<Entry> entries;  // by material index
    // What a change of palette alone needs (repalette): per material, the palette indices its
    // texels use, its replacement (TexturePack::find, 0: none), the scale it is stored at, and
    // which of its frames are the original picture (not a replacement's file).
    struct Made {
        std::array<uint64_t, 4> uses{};
        uint64_t hash = 0;
        int scale = 1;
        std::vector<char> stock;
        std::vector<char> gloss;  // which of its frames have a gloss map
        bool matte = false;       // (a car's) its frames without one have no shine: the car has gloss maps elsewhere
        bool cut = false;         // (ours) a solid material whose replacement has transparent texels: holes there too
    };
    // (ours) Whether the material's texels can be holes: a see-through one's, or a solid one's cut by its replacement.
    bool holes_in(size_t mi) const {
        return (lib && mi < lib->materials().size() && texture_has_holes(lib->materials()[mi])) || (mi < mades.size() && mades[mi].cut);
    }
    // The triangles (TrackMesh or ObjectMesh layout: bits in texel 3's w, the material in texel 5's x) of
    // the materials cut by their replacements made see-through.
    void cut_modes(std::vector<float>& tris, size_t texels) const {
        const size_t step = texels * 4;
        for (size_t t = 0; t + step <= tris.size(); t += step) {
            float& bits = tris[t + 15];
            const int b = int(bits), mi = int(tris[t + 20]);
            if ((b & TrackMesh::kMode) == int(detail::FillMode::Textured) && mi >= 0 && size_t(mi) < mades.size() && mades[size_t(mi)].cut)
                bits = float((b & ~TrackMesh::kMode) | int(detail::FillMode::Transparent));
        }
    }
    std::vector<int> mesh_cuts;  // (the cut materials the mesh was sent with)
    std::vector<int> cut_list() const {
        std::vector<int> out;
        for (size_t i = 0; i < mades.size(); ++i)
            if (mades[i].cut) out.push_back(int(i));
        return out;
    }
    std::vector<Made> mades;
    bool tints_stale = false;  // the tinted frames' originals have changed (retint)
    // The tinted frames (TexturePack tint layers) of the cars' materials: made again when the
    // colours change, into their layers (Entry::tint_layer + frame).
    struct TintedFrame {
        size_t mi = 0;
        int frame = 0, car = 0, scheme = 0;
        RgbaImage stock;                                // the original at the layers' size
        bool own_picture = true;                        // the layers were made over this picture (not another copy's)
        std::vector<std::pair<int, RgbaImage>> layers;  // group (0: as it is), picture
    };
    std::vector<TintedFrame> tinted;
    // per car, scheme and group: the average grey of its tint layers and the original colour there
    struct TintStat {
        double grey = 0, r = 0, g = 0, b = 0, n = 0;
        // (the paint's own colour: its texels weighted by how coloured they are, so that white
        // stripes, dark lines and shading do not wash it out)
        double wr = 0, wg = 0, wb = 0, w = 0;
        // (a mostly grey area, a few coloured texels at its edges: grey, its plain mean; the more
        // of it coloured, the more the coloured texels' colour. How much of it is coloured: the
        // weights' mean against the weight of the coloured texels' own colour, so that a muted
        // colour over all of it counts as much as a vivid one)
        Rgb8 colour() const {
            double t = 0.0;
            if (w > 0 && n > 0) {
                const double cr = wr / w, cg = wg / w, cb = wb / w;
                const double hi = std::max({cr, cg, cb}), lo = std::min({cr, cg, cb});
                const double sat = hi > 8.0 ? (hi - lo) / hi : 0.0;
                const double share = sat > 0.02 ? w / n / (sat * sat) : 0.0;
                t = std::clamp((share - 0.35) / 0.2, 0.0, 1.0);
            }
            // (the grey end: the plain mean's grey, not its hint of the few coloured texels' colour)
            const double grey_mean = n > 0 ? (r + g + b) / (3.0 * n) : 0.0;
            const auto ch = [&](double, double wsum) {
                const double v = grey_mean * (1.0 - t) + (t > 0 ? wsum / w * t : 0.0);
                return uint8_t(std::clamp(std::lround(v), 0l, 255l));
            };
            return {ch(r, wr), ch(g, wg), ch(b, wb)};
        }
    };
    std::map<size_t, TintStat> tint_stats;  // by TintTable::at
    std::map<size_t, HueStat> hue_stats;    // (the hue layers' own colours) by TintTable::at
    TintTable tints, tints_made;            // the colours wanted, and those the layers hold
    bool mip_filter = false;     // what the arrays' filters are set to
    float darken_mul[3]{0.6f, 0.6f, 0.6f}, darken_add[3]{};
    std::vector<Vertex> verts;

    ~Impl() {
        stop_bake();
        if (bake_tex[0]) glDeleteTextures(2, bake_tex);
        free_textures();
        if (pano_tex) glDeleteTextures(1, &pano_tex);
        if (pano_rgb_tex) glDeleteTextures(1, &pano_rgb_tex);
        if (backdrop_tex) glDeleteTextures(1, &backdrop_tex);
        if (moon_tex) glDeleteTextures(1, &moon_tex);
        if (backdrop_prog) gl::DeleteProgram(backdrop_prog);
        free_target();
        swap_screen();
        free_target();
        swap_screen();
        free_cube();
        if (vbo) gl::DeleteBuffers(1, &vbo);
        if (vao) gl::DeleteVertexArrays(1, &vao);
        if (sky_vao) gl::DeleteVertexArrays(1, &sky_vao);
        if (scene_prog) gl::DeleteProgram(scene_prog);
        if (sky_prog) gl::DeleteProgram(sky_prog);
        if (track_prog) gl::DeleteProgram(track_prog);
        if (track_again_prog) gl::DeleteProgram(track_again_prog);
        if (track_baked_prog) gl::DeleteProgram(track_baked_prog);
        if (layer_track_prog) gl::DeleteProgram(layer_track_prog);
        if (layer_sky_prog) gl::DeleteProgram(layer_sky_prog);
        if (mesh_buf[0]) gl::DeleteBuffers(3, mesh_buf);
        if (mesh_tex[0]) glDeleteTextures(3, mesh_tex);
    }

    void fill_buffer_texture(int i, const void* data, size_t bytes) {
        if (!mesh_buf[0]) {
            gl::GenBuffers(3, mesh_buf);
            glGenTextures(3, mesh_tex);
        }
        gl::BindBuffer(GL_TEXTURE_BUFFER, mesh_buf[i]);
        gl::BufferData(GL_TEXTURE_BUFFER, GLsizeiptr(std::max<size_t>(bytes, 16)), bytes ? data : nullptr, GL_STATIC_DRAW);
        glBindTexture(GL_TEXTURE_BUFFER, mesh_tex[i]);
        gl::TexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, mesh_buf[i]);
    }
    // The mesh and where its materials' textures are.
    void ensure_mesh(const TrackMesh& mesh) {
        if (std::vector<int> cuts = cut_list(); mesh_serial != mesh.serial || cuts != mesh_cuts) {
            mesh_serial = mesh.serial;
            if (cuts.empty() && mesh.panes.empty()) {
                fill_buffer_texture(0, mesh.tris.data(), mesh.tris.size() * sizeof(float));
            } else {
                std::vector<float> tris = mesh.tris;
                if (!cuts.empty()) cut_modes(tris, size_t(TrackMesh::kTriTexels));
                tris.insert(tris.end(), mesh.panes.begin(), mesh.panes.end());  // (the panes of glass after them: draw_panes)
                fill_buffer_texture(0, tris.data(), tris.size() * sizeof(float));
            }
            mesh_cuts = std::move(cuts);
            fill_buffer_texture(1, mesh.parts.data(), mesh.parts.size() * sizeof(float));
            mesh_glow = !mesh.floods.empty();
        }
        ensure_mats();
    }
    void ensure_mats() {
        if (mesh_mats) return;
        mesh_mats = true;
        std::vector<float> m;
        for (size_t i = 0; i < entries.size(); ++i) {
            const Entry& e = entries[i];
            if (i >= lib->materials().size()) {  // (the floodlights' picture: a card with no gloss)
                const float pw = float(flood_frame->color.width), ph = float(flood_frame->color.height);
                m.insert(m.end(), {float(e.group), float(e.layer), 1.0f, float(e.bloom ? -(e.emit_layer + 1) : e.emit_layer + 1), e.lw, e.lh, pw, ph, -1.0f, -1.0f, 0.0f, 0.0f});
                continue;
            }
            const Material& mat = lib->materials()[i];
            // (which of its first frames have a gloss map: so many bits a float holds exactly)
            int gloss = 0;
            if (i < mades.size())
                for (size_t k = 0; k < mades[i].gloss.size() && k < 24; ++k) gloss |= mades[i].gloss[k] ? 1 << k : 0;
            // (ours) a texture with a few holes (a wall's battlements, a window): a solid surface, lit
            // on the side towards the sun only, not a card (a tree's) lit from either side (-1)
            const bool matte = i < mades.size() && mades[i].matte;
            float solid = 0.0f;
            if (!matte && i < mades.size() && mades[i].cut) solid = -1.0f;  // (a wall cut by its replacement)
            if (!matte && texture_has_holes(mat) && mat.width > 0 && mat.height > 0) {
                size_t holes = 0;
                for (int v = 0; v < mat.height; ++v)
                    for (int u = 0; u < mat.width; ++u) holes += lib->texel(mat, u, v, 0) == 0;
                if (float(holes) < kSolidHoles * float(mat.width) * float(mat.height)) solid = -1.0f;
            }
            m.insert(m.end(), {float(e.group), float(e.layer), float(e.frames), float(e.bloom ? -(e.emit_layer + 1) : e.emit_layer + 1), e.lw, e.lh, float(std::max(1, mat.width)), float(std::max(1, mat.height)), float(e.tint_layer),
                               float(e.gloss_layer), float(gloss), matte ? 1.0f : solid});
        }
        fill_buffer_texture(2, m.data(), m.size() * sizeof(float));
    }

    void free_textures() {
        for (Group& g : groups)
            if (g.tex) glDeleteTextures(1, &g.tex);
        groups.clear();
        entries.clear();
        mesh_mats = false;
        glass_stale = true;
        mades.clear();
        tinted.clear();
        tint_stats.clear();
        hue_stats.clear();
        // the brake lights' texel masks are by material number: the next track's library can
        // come at the same address, so they go with the textures (not only when lib changes)
        brake_masks.clear();
        brake_lights.clear();
        brake_masks_of = 0;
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
        free_blur();
        free_bloom();
        free_ao();
        free_rain();
        w = h = samples = 0;
        drawn = false;
    }

    // (ours) The bloom (_bloom glow maps, set_bloom): each pixel's glow drawn beside the picture
    // (the track's and the moving objects' faces that have a glow map, again, where they are what
    // shows), then made soft and wide (a chain of smaller pictures, down and up) and added on.
    float bloom_strength = 1.0f;
    bool bloom_any = false;  // some material has a glow map (else none of this is done)
    bool mesh_glow = false;  // (ours) the mesh has floodlights' discs, which glow
    bool bloom_ok = false;
    GLuint bloom_tex = 0, bloom_fbo = 0, bloom_ms = 0, bloom_down = 0, bloom_up = 0;
    GLint bloom_down_loc[2]{-1, -1}, bloom_up_loc[3]{-1, -1, -1};
    GLint bloom_track_loc = -1, bloom_object_loc = -1;
    static constexpr int kBloomLevels = 10;
    GLuint bloom_chain[kBloomLevels]{}, bloom_chain_fbo[kBloomLevels]{};
    int bloom_w[kBloomLevels]{}, bloom_h[kBloomLevels]{}, bloom_levels = 0;
    void free_bloom() {
        if (bloom_fbo) gl::DeleteFramebuffers(1, &bloom_fbo);
        if (bloom_tex) glDeleteTextures(1, &bloom_tex);
        if (bloom_ms) gl::DeleteRenderbuffers(1, &bloom_ms);
        for (int i = 0; i < kBloomLevels; ++i) {
            if (bloom_chain_fbo[i]) gl::DeleteFramebuffers(1, &bloom_chain_fbo[i]);
            if (bloom_chain[i]) glDeleteTextures(1, &bloom_chain[i]);
            bloom_chain_fbo[i] = bloom_chain[i] = 0;
        }
        bloom_fbo = bloom_tex = bloom_ms = 0;
        bloom_levels = 0;
        bloom_ok = false;
    }
    bool ensure_bloom() {
        if (bloom_ok) return true;
        if (!fbo) return false;
        const auto linear = [](GLuint t) {
            glBindTexture(GL_TEXTURE_2D, t);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        };
        bloom_tex = make_texture_2d(GL_RGBA16F, w, h, GL_RGBA, GL_FLOAT, nullptr);
        linear(bloom_tex);
        gl::GenFramebuffers(1, &bloom_fbo);
        gl::BindFramebuffer(GL_FRAMEBUFFER, bloom_fbo);
        gl::FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, bloom_tex, 0);
        bool ok = gl::CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        // (the glow beside the picture: drawn into with glDrawBuffers)
        if (samples) {
            gl::GenRenderbuffers(1, &bloom_ms);
            gl::BindRenderbuffer(GL_RENDERBUFFER, bloom_ms);
            gl::RenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_RGBA16F, w, h);
            gl::BindFramebuffer(GL_FRAMEBUFFER, ms_fbo);
            gl::FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_RENDERBUFFER, bloom_ms);
        } else {
            gl::BindFramebuffer(GL_FRAMEBUFFER, fbo);
            gl::FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, bloom_tex, 0);
        }
        ok = ok && gl::CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        // the chain: halves down to about an 11th of the picture's height (as wide a halo, in parts
        // of the picture, at any size)
        bloom_levels = std::clamp(int(std::log2(double(h) / 11.0)), 2, kBloomLevels);
        int cw = w, ch = h;
        for (int i = 0; i < bloom_levels && ok; ++i) {
            cw = std::max(1, (cw + 1) / 2);
            ch = std::max(1, (ch + 1) / 2);
            bloom_w[i] = cw;
            bloom_h[i] = ch;
            bloom_chain[i] = make_texture_2d(GL_RGBA16F, cw, ch, GL_RGBA, GL_FLOAT, nullptr);
            linear(bloom_chain[i]);
            gl::GenFramebuffers(1, &bloom_chain_fbo[i]);
            gl::BindFramebuffer(GL_FRAMEBUFFER, bloom_chain_fbo[i]);
            gl::FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, bloom_chain[i], 0);
            ok = gl::CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        }
        gl::BindFramebuffer(GL_FRAMEBUFFER, 0);
        if (ok && !bloom_down) {
            bloom_down = gl::make_program("bloom down", vertex_source(kSkyVs, false).c_str(), kBloomDownFs);
            bloom_up = gl::make_program("bloom up", vertex_source(kSkyVs, false).c_str(), kBloomUpFs);
            if (bloom_down && bloom_up) {
                gl::UseProgram(bloom_down);
                gl::Uniform1i(gl::GetUniformLocation(bloom_down, "u_src"), 0);
                bloom_down_loc[0] = gl::GetUniformLocation(bloom_down, "u_src_size");
                bloom_down_loc[1] = gl::GetUniformLocation(bloom_down, "u_dst_size");
                gl::UseProgram(bloom_up);
                gl::Uniform1i(gl::GetUniformLocation(bloom_up, "u_src"), 0);
                bloom_up_loc[0] = gl::GetUniformLocation(bloom_up, "u_src_size");
                bloom_up_loc[1] = gl::GetUniformLocation(bloom_up, "u_dst_size");
                bloom_up_loc[2] = gl::GetUniformLocation(bloom_up, "u_gain");
            }
        }
        if (!ok || !bloom_down || !bloom_up) {
            SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OpenGL: no bloom");
            free_bloom();
            bloom_strength = 0;
            return false;
        }
        bloom_ok = true;
        return true;
    }
    // The glow made soft and wide and added onto the picture (fbo's, resolved).
    void draw_bloom(const SceneFrame& f) {
        const gl::GpuZone z("bloom");
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        gl::BindVertexArray(sky_vao);
        gl::ActiveTexture(GL_TEXTURE0);
        // down
        glDisable(GL_BLEND);
        gl::UseProgram(bloom_down);
        for (int i = 0; i < bloom_levels; ++i) {
            const int sw = i ? bloom_w[i - 1] : f.width, sh = i ? bloom_h[i - 1] : f.height;
            gl::BindFramebuffer(GL_FRAMEBUFFER, bloom_chain_fbo[i]);
            glViewport(0, 0, bloom_w[i], bloom_h[i]);
            glBindTexture(GL_TEXTURE_2D, i ? bloom_chain[i - 1] : bloom_tex);
            gl::Uniform2f(bloom_down_loc[0], float(sw), float(sh));
            gl::Uniform2f(bloom_down_loc[1], float(bloom_w[i]), float(bloom_h[i]));
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        // up, each step added to the one above, and the largest onto the picture: as bright, all
        // told, as the strength (each step's glow about as bright as the one it came from)
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE);
        gl::UseProgram(bloom_up);
        for (int i = bloom_levels - 1; i >= 0; --i) {
            const bool last = i == 0;
            gl::BindFramebuffer(GL_FRAMEBUFFER, last ? fbo : bloom_chain_fbo[i - 1]);
            const int dw = last ? f.width : bloom_w[i - 1], dh = last ? f.height : bloom_h[i - 1];
            glViewport(0, 0, dw, dh);
            glBindTexture(GL_TEXTURE_2D, bloom_chain[i]);
            gl::Uniform2f(bloom_up_loc[0], float(bloom_w[i]), float(bloom_h[i]));
            gl::Uniform2f(bloom_up_loc[1], float(dw), float(dh));
            gl::Uniform1f(bloom_up_loc[2], last ? kBloomGain * bloom_strength / float(bloom_levels) : kBloomSpread);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        glDisable(GL_BLEND);
        gl::BindVertexArray(0);
        glViewport(0, 0, f.width, f.height);
    }
    static constexpr float kBloomGain = 1.6f;    // (the glow, all its steps told, against its maps)
    static constexpr float kBloomSpread = 1.3f;  // (each smaller step's part of it, against the one above: the wide halo)

    // The motion blur (ours): the road's 1 / z and how much of a pixel it covers (the mask, drawn
    // with the picture's samples, then resolved), and a copy of the picture to blur from.
    float blur_strength = 0;
    float sheen = 0;  // the road's sheen (set_road_sheen)
    float sun_disc = 0;  // the sun in the sky (set_sun_disc)
    // (ours) the sun as a moon (set_moon), and its picture (the texture folder's moon.png, else
    // assets/moon.png), made at its first frame after either changes
    bool moon = false, moon_made = false;
    GLuint moon_tex = 0;
    void ensure_moon() {
        if (!moon || moon_made) return;
        moon_made = true;
        if (moon_tex) glDeleteTextures(1, &moon_tex);
        moon_tex = 0;
        const std::string file = pack ? pack->moon() : std::string();
        SurfacePtr s = file.empty() ? nullptr : load_image_rgba(file);
        if (!file.empty() && !s) SDL_Log("textures: cannot read %s: %s", file.c_str(), SDL_GetError());
        if (!s) {
            SurfacePtr raw(SDL_LoadSurface_IO(SDL_IOFromConstMem(kMoonPng, sizeof kMoonPng), true));
            if (raw) s.reset(SDL_ConvertSurface(raw.get(), SDL_PIXELFORMAT_RGBA32));
        }
        if (!s) return;
        std::vector<uint8_t> px(size_t(s->w) * size_t(s->h) * 4);
        for (int y = 0; y < s->h; ++y)
            std::memcpy(px.data() + size_t(y) * size_t(s->w) * 4, static_cast<const uint8_t*>(s->pixels) + size_t(y) * size_t(s->pitch), size_t(s->w) * 4);
        moon_tex = make_texture_2d(GL_RGBA8, s->w, s->h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl::GenerateMipmap(GL_TEXTURE_2D);
        gl::ActiveTexture(GLenum(GL_TEXTURE0 + kMoonUnit));
        glBindTexture(GL_TEXTURE_2D, moon_tex);
        gl::ActiveTexture(GL_TEXTURE0);
    }
    // its flare: the last picture's query of how much of it shows
    // (ours) The lamps' glow (set_brake_glow): where each car's are, and the program that draws their
    // halos. Its brake lights are found in its textures (the texels that light up red when it
    // brakes), or marked in a _glow map in place of those, which may mark its headlights too: a
    // lamp on the car's front that is not red is a headlight, all others are brake lights.
    float brake_glow = 1.0f;
    float self_shadow = 0.0f;  // (set_self_shadow) the offset its own shadow is tested from; 0: none
    float fresnel[2] = {0.4f, 0.7f};  // (set_fresnel) the paint's reflection head on (times its amount), at a glancing angle
    struct CarLamp {
        int part;
        float p[3], n[3];  // the part's own axes; n: the face's normal (into the car)
        float w;           // how many texels lit
        int lamp;          // its patch of the texture (material * 256 + lamp_mask's number)
        std::array<float, 3> rgb;  // the halo's colour
        bool marked;               // in a _glow map (else found)
        bool headlight;            // (its n is then the car's: straight ahead)
    };
    struct LampMask {
        std::vector<uint8_t> texels;             // the number of the lamp each shows (0: none; empty: none at all)
        std::vector<std::array<float, 3>> rgb;   // the lamps' colours in the _glow map, 0 .. 1 (empty: found, not marked)
    };
    static constexpr std::array<float, 3> kBrakeRed{1.0f, 0.06f, 0.02f};
    std::map<const ObjectMesh*, std::pair<uint64_t, std::vector<CarLamp>>> brake_lights;
    std::map<int, LampMask> brake_masks;  // by material
    uint64_t brake_masks_of = 0;
    const TexturePack* brake_masks_pack = nullptr;
    GLuint glow_prog = 0;
    GLint glow_loc[4]{};
    bool glow_tried = false;
    const LampMask& lamp_mask(int mi) {
        auto it = brake_masks.find(mi);
        if (it != brake_masks.end()) return it->second;
        std::vector<uint8_t> mask;
        // a glow map in the texture pack (_glow): its opaque texels and their colours, in place of those found
        const uint64_t gh = pack && mi >= 0 && size_t(mi) < mades.size() ? mades[size_t(mi)].hash : 0;
        const std::vector<int> glow = gh ? pack->glow_frames(gh) : std::vector<int>{};
        if (!glow.empty() && lib && mi >= 0 && size_t(mi) < lib->materials().size()) {
            const Material& m = lib->materials()[size_t(mi)];
            std::vector<std::array<double, 4>> sums;  // by texel: the map's colours there, how many
            if (m.width > 0 && m.height > 0) {
                mask.assign(size_t(m.width) * size_t(m.height), 0);
                sums.assign(mask.size(), {});
                for (const int gf : glow) {
                    const auto img = pack->load_glow(gh, gf);
                    if (!img || img->width <= 0 || img->height <= 0) continue;
                    for (int y = 0; y < img->height; ++y)
                        for (int x = 0; x < img->width; ++x) {
                            const uint8_t* c = img->pixels.data() + (size_t(y) * size_t(img->width) + size_t(x)) * 4;
                            if (c[3] < 128) continue;
                            const size_t at = size_t(y * m.height / img->height) * size_t(m.width) + size_t(x * m.width / img->width);
                            mask[at] = 1;
                            for (size_t k = 0; k < 3; ++k) sums[at][k] += c[k];
                            sums[at][3] += 1;
                        }
                }
                if (std::find(mask.begin(), mask.end(), uint8_t(1)) == mask.end()) mask.clear();
            }
            label_lamps(mask, m.width, m.height);
            std::vector<std::array<double, 4>> means(256);
            for (size_t i = 0; i < mask.size(); ++i)
                if (mask[i])
                    for (size_t k = 0; k < 4; ++k) means[mask[i]][k] += sums[i][k];
            LampMask out{std::move(mask), std::vector<std::array<float, 3>>(256)};
            for (size_t i = 0; i < means.size(); ++i)
                for (size_t k = 0; k < 3; ++k) out.rgb[i][k] = means[i][3] > 0 ? float(means[i][k] / means[i][3] / 255.0) : 0.0f;
            return brake_masks.emplace(mi, std::move(out)).first->second;
        }
        if (lib && mi >= 0 && size_t(mi) < lib->materials().size()) {
            const Material& m = lib->materials()[size_t(mi)];
            const int frames = texture_frames(m);
            // (the frames of a car's materials: 4 a paint scheme, braking in the first two, 1 and 3 slow)
            if (frames >= 4 && frames % 4 == 0 && m.width > 0 && m.height > 0) {
                for (int f0 = 0; f0 < frames; f0 += 4) {
                    const RgbaImage lit = material_rgba(*lib, m, f0, palette), off = material_rgba(*lib, m, f0 + 2, palette);
                    if (lit.pixels.size() != off.pixels.size() || lit.pixels.empty()) continue;
                    if (mask.empty()) mask.assign(size_t(m.width) * size_t(m.height), 0);
                    for (size_t i = 0; i < mask.size() && i * 4 + 2 < lit.pixels.size(); ++i) {
                        const int r = lit.pixels[i * 4], g = lit.pixels[i * 4 + 1], b = lit.pixels[i * 4 + 2];
                        const int ro = off.pixels[i * 4], go = off.pixels[i * 4 + 1], bo = off.pixels[i * 4 + 2];
                        if (r - ro > 35 && r >= g + 20 && r >= b + 20 && r + g + b > ro + go + bo + 30) mask[i] = 1;
                    }
                }
                if (std::find(mask.begin(), mask.end(), uint8_t(1)) == mask.end()) mask.clear();
            }
        }
        if (!mask.empty()) label_lamps(mask, lib->materials()[size_t(mi)].width, lib->materials()[size_t(mi)].height);
        return brake_masks.emplace(mi, LampMask{std::move(mask), {}}).first->second;
    }
    // the mask's lamps: each patch of touching texels numbered (1..255), so that a lamp drawn over
    // several triangles gets one light in its middle
    static void label_lamps(std::vector<uint8_t>& mask, int w, int h) {
        std::vector<uint8_t> out(mask.size(), 0);
        int next = 0;
        std::vector<int> stack;
        for (size_t i = 0; i < mask.size(); ++i) {
            if (!mask[i] || out[i]) continue;
            next = std::min(next + 1, 255);
            out[i] = uint8_t(next);
            stack.assign(1, int(i));
            while (!stack.empty()) {
                const int k = stack.back();
                stack.pop_back();
                const int x = k % w, y = k / w;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = x + dx, ny = y + dy;
                        if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                        const size_t j = size_t(ny) * size_t(w) + size_t(nx);
                        if (mask[j] && !out[j]) {
                            out[j] = uint8_t(next);
                            stack.push_back(int(j));
                        }
                    }
            }
        }
        mask = std::move(out);
    }
    // What a lamp marked in a _glow map is, by where it faces (its n: into the car, whose front is
    // towards -z) and its colour there.
    static bool is_red(const std::array<float, 3>& c) {  // (or orange; yellow is not)
        return c[0] > 0 && c[0] >= c[1] && c[0] >= c[2] && c[1] < 0.65f * c[0] && c[2] < 0.65f * c[0];
    }
    static void sort_lamp(CarLamp& l) {
        const float hi = std::max({l.rgb[0], l.rgb[1], l.rgb[2]}), lo = std::min({l.rgb[0], l.rgb[1], l.rgb[2]});
        const bool pale = hi - lo <= 0.25f * hi;  // (white, grey, black: no colour to speak of)
        l.headlight = l.n[2] > 0 && !is_red(l.rgb);
        // (the colour's hue: how strong the lamp is does not depend on how light it was painted)
        if (hi > 0) for (float& c : l.rgb) c /= hi;
        if (l.headlight) {
            if (hi <= 0) l.rgb = {1, 1, 1};
            l.n[0] = l.n[1] = 0.0f, l.n[2] = 1.0f;  // (a lamp in a sloping hood shines ahead too)
        } else if (pale) {
            l.rgb = kBrakeRed;  // (just marked, as maps without colours do)
        }
    }
    const std::vector<CarLamp>& lights_of(const ObjectMesh& mesh) {
        auto& slot = brake_lights[&mesh];
        if (slot.first == mesh.serial && mesh.serial) return slot.second;
        slot.first = mesh.serial;
        std::vector<CarLamp> out;
        const size_t n = mesh.tris.size() / (size_t(ObjectMesh::kTriTexels) * 4);
        for (size_t t = 0; t < n; ++t) {
            const float* q = mesh.tris.data() + t * size_t(ObjectMesh::kTriTexels) * 4;
            const int mi = int(q[20]);
            if (mi < 0) continue;
            const LampMask& marks = lamp_mask(mi);
            const std::vector<uint8_t>& mask = marks.texels;
            if (mask.empty()) continue;
            const Material& m = lib->materials()[size_t(mi)];
            const float P[3][3] = {{q[0], q[1], q[2]}, {q[4], q[5], q[6]}, {q[8], q[9], q[10]}};
            const float U[3][2] = {{q[3], q[7]}, {q[11], q[12]}, {q[13], q[14]}};
            const float den = (U[1][1] - U[2][1]) * (U[0][0] - U[2][0]) + (U[2][0] - U[1][0]) * (U[0][1] - U[2][1]);
            if (std::fabs(den) < 1e-6f) continue;
            const float u0 = std::min({U[0][0], U[1][0], U[2][0]}), u1 = std::max({U[0][0], U[1][0], U[2][0]});
            const float v0 = std::min({U[0][1], U[1][1], U[2][1]}), v1 = std::max({U[0][1], U[1][1], U[2][1]});
            if ((u1 - u0) * (v1 - v0) > 1e6f) continue;
            std::map<int, std::array<double, 4>> accs;  // by lamp: position sum, texels
            for (int y = int(std::floor(v0)); y < int(std::ceil(v1)); ++y)
                for (int x = int(std::floor(u0)); x < int(std::ceil(u1)); ++x) {
                    const float px = float(x) + 0.5f, py = float(y) + 0.5f;
                    const float a = ((U[1][1] - U[2][1]) * (px - U[2][0]) + (U[2][0] - U[1][0]) * (py - U[2][1])) / den;
                    const float b = ((U[2][1] - U[0][1]) * (px - U[2][0]) + (U[0][0] - U[2][0]) * (py - U[2][1])) / den;
                    const float c = 1.0f - a - b;
                    if (a < 0 || b < 0 || c < 0) continue;
                    const int tx = ((x % m.width) + m.width) % m.width, ty = ((y % m.height) + m.height) % m.height;
                    const int lamp = mask[size_t(ty) * size_t(m.width) + size_t(tx)];
                    if (!lamp) continue;
                    auto& acc = accs[lamp];
                    for (int k = 0; k < 3; ++k) acc[size_t(k)] += a * P[0][k] + b * P[1][k] + c * P[2][k];
                    acc[3] += 1;
                }
            for (const auto& [lamp, acc] : accs) {
            const double lit = acc[3];
            CarLamp l{int(q[27]), {float(acc[0] / lit), float(acc[1] / lit), float(acc[2] / lit)}, {q[16], q[17], q[18]}, float(lit), lamp + mi * 256,
                         marks.rgb.empty() ? kBrakeRed : marks.rgb[size_t(lamp)], !marks.rgb.empty(), false};
            // (one light of the pieces of a lamp: the same patch of the texture nearby (the
            // triangles of one lamp; not the other side's, which may show the same texels), or
            // other patches very near)
            bool merged = false;
            for (CarLamp& o : out) {
                const float dx = o.p[0] - l.p[0], dy = o.p[1] - l.p[1], dz = o.p[2] - l.p[2];
                // (a marked headlight's pieces on one side of the car: however large it is, and where its
                // triangles show pieces of two patches (AUTO00's left one) both of them)
                const bool ahead = l.marked && !is_red(l.rgb) && l.n[2] > 0 && o.n[2] > 0 && (o.p[0] < 0) == (l.p[0] < 0);
                const float reach = ahead ? (o.lamp == l.lamp ? 300.0f : 80.0f) : o.lamp == l.lamp ? 100.0f : 30.0f;
                if (o.part != l.part || o.marked != l.marked || (o.lamp != l.lamp && is_red(o.rgb) != is_red(l.rgb)) || dx * dx + dy * dy + dz * dz > reach * reach) continue;
                const float sum = o.w + l.w;
                for (int k = 0; k < 3; ++k) {
                    o.p[k] = (o.p[k] * o.w + l.p[k] * l.w) / sum;
                    o.n[k] = o.n[k] * o.w + l.n[k] * l.w;
                    o.rgb[size_t(k)] = (o.rgb[size_t(k)] * o.w + l.rgb[size_t(k)] * l.w) / sum;
                }
                o.w = sum;
                merged = true;
                break;
            }
            if (!merged) out.push_back(l);
            }
        }
        for (CarLamp& l : out) {
            const float len = std::sqrt(l.n[0] * l.n[0] + l.n[1] * l.n[1] + l.n[2] * l.n[2]);
            if (len > 1e-6f) for (float& c : l.n) c /= len;
            if (l.marked) sort_lamp(l);
        }
        slot.second = std::move(out);
        return slot.second;
    }
    // (another track's materials, or other textures: their lamps are found again)
    void fresh_lamps() {
        if (brake_masks_of == lib_serial && brake_masks_pack == pack.get()) return;
        brake_masks.clear();
        brake_lights.clear();
        brake_masks_of = lib_serial;
        brake_masks_pack = pack.get();
    }
    // (in the picture's framebuffer, after the cars, before the samples are averaged)
    void draw_brake_glows(const SceneFrame& f) {
        if (brake_glow <= 0 || !f.objects || !f.object_parts || !lib || f.backdrop) return;
        if (!glow_tried) {
            glow_tried = true;
            glow_prog = gl::make_program("brake glow", kGlowVs, kGlowFs);
            if (glow_prog) {
                glow_loc[0] = gl::GetUniformLocation(glow_prog, "u_gl");
                glow_loc[1] = gl::GetUniformLocation(glow_prog, "u_gc");
                glow_loc[2] = gl::GetUniformLocation(glow_prog, "u_size");
                glow_loc[3] = gl::GetUniformLocation(glow_prog, "u_gk");
            }
        }
        if (!glow_prog) return;
        fresh_lamps();
        const Camera& cam = *f.cam;
        const Mat3 v = view_matrix(cam);
        const float scale = float(f.height) / 200.0f;
        const float fx = cam.focal * f.unit_x, fy = cam.focal * scale;
        // the eye (world axes, from the camera): the projection's, at 128 in front of the camera's middle
        const float eye[3] = {v.m[2][0] * 128.0f, v.m[2][1] * 128.0f, v.m[2][2] * 128.0f};
        std::vector<float> pos, col, core;
        const std::vector<float>& parts = *f.object_parts;
        // the cars whose headlights are on
        std::vector<uint8_t> lit_up(f.objects->size(), 0);
        if (f.headlights)
            for (size_t i = 0; i + size_t(SceneFrame::kHeadlightFloats) <= f.headlights->size(); i += size_t(SceneFrame::kHeadlightFloats))
                if (const size_t oi = size_t((*f.headlights)[i + 7]); oi < lit_up.size()) lit_up[oi] = 1;
        for (const SceneObject& o : *f.objects) {
            if (!o.car || !o.mesh || o.shadow_only) continue;
            const bool headlights_on = lit_up[size_t(&o - f.objects->data())] != 0;
            for (const CarLamp& l : lights_of(*o.mesh)) {
                if (pos.size() >= 64 * 4) break;
                const size_t base = (size_t(o.first_part) + size_t(l.part)) * size_t(SceneFrame::kObjectTexels) * 4;
                if (base + 16 > parts.size()) continue;
                const float* t = parts.data() + base;
                if (l.headlight ? !headlights_on : (int(t[13]) & 0x4000) != 0) continue;  // (off; not braking)
                float p[3], n[3];
                for (int k = 0; k < 3; ++k) {
                    p[k] = t[k] * l.p[0] + t[4 + k] * l.p[1] + t[8 + k] * l.p[2] + t[4 * k + 3];
                    n[k] = -(t[k] * l.n[0] + t[4 + k] * l.n[1] + t[8 + k] * l.n[2]);
                }
                float to[3] = {eye[0] - p[0], eye[1] - p[1], eye[2] - p[2]};
                const float dist = std::sqrt(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
                if (dist < 1.0f) continue;
                const float facing = (to[0] * n[0] + to[1] * n[1] + to[2] * n[2]) / dist;
                const float face = std::clamp((facing - 0.05f) / 0.45f, 0.0f, 1.0f);
                if (face <= 0) continue;
                float s[3];
                for (int r = 0; r < 3; ++r) s[r] = v.m[r][0] * p[0] + v.m[r][1] * p[1] + v.m[r][2] * p[2];
                const float d = 128.0f - s[2];
                if (d < 200.0f) continue;
                const float x = float(f.width) * 0.5f + cam.shift_x * f.unit_x - fx * s[0] / d, y = cam.center_y * scale - fy * s[1] / d;
                const float radius = std::max(2.0f, fy * 50.0f / d);
                if (x < -radius * 5 || y < -radius * 5 || x > float(f.width) + radius * 5 || y > float(f.height) + radius * 5) continue;
                const float amount = brake_glow * face * std::clamp(std::sqrt(l.w / 40.0f), 0.4f, 1.0f);
                // (as near as the lamp's part is drawn: the cars' parts are given depth biases (the
                // wheels', each part's nearer than those further from the eye), as the shader does:
                // without it the bodywork drawn nearer than it is hid the glow)
                // (a headlight's, lying in a hood, also over the nose ahead of it)
                const float iz = 1.0f / std::max(1.0f, d - (l.headlight ? 250.0f : 40.0f)), bias = t[12];
                const float tz = bias != 0.0f ? iz / std::max(1e-3f, 1.0f - bias * iz) : iz;
                pos.insert(pos.end(), {x, y, tz, radius});
                col.insert(col.end(), {l.rgb[0] * amount, l.rgb[1] * amount, l.rgb[2] * amount, 0.0f});
                // (a hot middle: a headlight's white; a brake light's orange-red, red rather than white)
                if (l.headlight) core.insert(core.end(), {amount, amount, amount, 0.0f});
                else if (l.rgb == kBrakeRed) core.insert(core.end(), {1.0f * amount, 0.3f * amount, 0.12f * amount, 0.0f});
                else core.insert(core.end(), {(l.rgb[0] * 0.8f + 0.2f) * amount, (l.rgb[1] * 0.8f + 0.2f) * amount, (l.rgb[2] * 0.8f + 0.1f) * amount, 0.0f});
            }
        }
        if (pos.empty()) return;
        const gl::GpuZone z("brake glow");
        gl::UseProgram(glow_prog);
        gl::Uniform4fv(glow_loc[0], GLsizei(pos.size() / 4), pos.data());
        gl::Uniform4fv(glow_loc[1], GLsizei(col.size() / 4), col.data());
        gl::Uniform4fv(glow_loc[3], GLsizei(core.size() / 4), core.data());
        gl::Uniform2f(glow_loc[2], float(f.width), float(f.height));
        glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        glDisable(GL_STENCIL_TEST);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_GEQUAL);
        glDepthMask(GL_FALSE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
        gl::BindVertexArray(sky_vao);
        glDrawArrays(GL_TRIANGLES, 0, GLsizei(pos.size() / 4 * 6));
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDisable(GL_BLEND);
        glDepthMask(GL_TRUE);
    }
    GLuint flare_prog = 0, sun_test_prog = 0, flare_query = 0;
    GLint flare_loc[4]{}, sun_test_rect = -1;
    bool flare_pending = false, flare_tried = false;
    double flare_area = 0;  // (the query's square: pixels times samples)
    float flare_shows = 0;
    // where the sun's middle is in the picture, and how big its disc is there (false: behind)
    bool sun_on_screen(const SceneFrame& f, float& x, float& y, float& radius) const {
        const Camera& cam = *f.cam;
        const Mat3 v = view_matrix(cam);
        float s[3];
        for (int r = 0; r < 3; ++r) s[r] = v.m[r][0] * sun[0] + v.m[r][1] * sun[1] + v.m[r][2] * sun[2];
        if (s[2] > -0.05f) return false;
        const float scale = float(f.height) / 200.0f;
        const float fx = cam.focal * f.unit_x, fy = cam.focal * scale;
        x = float(f.width) * 0.5f + cam.shift_x * f.unit_x - fx * s[0] / -s[2];
        y = cam.center_y * scale - fy * s[1] / -s[2];
        radius = std::max(2.0f, fy * 0.0105f);  // (the disc's 0.6 degrees)
        return true;
    }
    // (in the picture's framebuffer, after everything else and before the samples are averaged)
    void test_sun(const SceneFrame& f, int ns) {
        if (flare_pending) {
            GLint passed = 0;
            gl::GetQueryObjectiv(flare_query, GL_QUERY_RESULT, &passed);
            flare_shows = flare_area > 0 ? std::clamp(float(double(passed) / flare_area), 0.0f, 1.0f) : 0.0f;
            flare_pending = false;
        } else {
            flare_shows = 0;
        }
        if (!flare_tried) {
            flare_tried = true;
            sun_test_prog = gl::make_program("sun test", kSunTestVs, kSunTestFs);
            flare_prog = gl::make_program("flare", vertex_source(kSkyVs, false).c_str(), kFlareFs);
            if (sun_test_prog) sun_test_rect = gl::GetUniformLocation(sun_test_prog, "u_rect");
            if (flare_prog) {
                const char* names[] = {"u_sun", "u_size", "u_amount", "u_sun_shift"};
                for (int i = 0; i < 4; ++i) flare_loc[i] = gl::GetUniformLocation(flare_prog, names[i]);
            }
            if (sun_test_prog && flare_prog) gl::GenQueries(1, &flare_query);
        }
        float x, y, radius;
        if (!flare_query || !sun_on_screen(f, x, y, radius)) return;
        // a square of whole pixels about the disc; only what is on the screen can show
        const float x0 = std::floor(x - radius), y0 = std::floor(y - radius), x1 = std::floor(x + radius) + 1, y1 = std::floor(y + radius) + 1;
        flare_area = double(x1 - x0) * double(y1 - y0) * double(std::max(ns, 1));
        const float cx0 = std::max(x0, 0.0f), cy0 = std::max(y0, 0.0f), cx1 = std::min(x1, float(f.width)), cy1 = std::min(y1, float(f.height));
        if (cx0 >= cx1 || cy0 >= cy1) return;
        gl::UseProgram(sun_test_prog);
        gl::Uniform4f(sun_test_rect, cx0 / float(f.width) * 2 - 1, cy0 / float(f.height) * 2 - 1, cx1 / float(f.width) * 2 - 1, cy1 / float(f.height) * 2 - 1);
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        glDisable(GL_BLEND);
        glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        glDisable(GL_STENCIL_TEST);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_GEQUAL);
        glDepthMask(GL_FALSE);
        gl::BindVertexArray(sky_vao);
        gl::BeginQuery(GL_SAMPLES_PASSED, flare_query);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        gl::EndQuery(GL_SAMPLES_PASSED);
        flare_pending = true;
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_TRUE);
    }
    // over the picture (its colour texture's framebuffer)
    void draw_flare(const SceneFrame& f) {
        float x, y, radius;
        const float amount = moon ? 0.0f : flare_shows * sun_disc * std::clamp(sun_strength, 0.0f, 1.0f);
        if (!flare_prog || amount <= 0.002f || !sun_on_screen(f, x, y, radius)) return;
        const gl::GpuZone z("sun flare");
        gl::BindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, f.width, f.height);
        gl::UseProgram(flare_prog);
        gl::Uniform2f(flare_loc[0], x, y);
        gl::Uniform2f(flare_loc[1], float(f.width), float(f.height));
        gl::Uniform1f(flare_loc[2], amount);
        gl::Uniform3f(flare_loc[3], sun_rgb[0] - 1.0f, sun_rgb[1] - 1.0f, sun_rgb[2] - 1.0f);
        glDisable(GL_DEPTH_TEST);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
        gl::BindVertexArray(sky_vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        gl::BindVertexArray(0);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDisable(GL_BLEND);
    }
    // (ours) The headlights' lens flares (set_headlight_flares; 0: none): each lamp seen in the
    // last picture where it was on the screen, how much of it showed (its query's), and this
    // picture's (tested now, drawn over it from the last's showing of the one nearest it)
    float head_flare = 1.0f;
    static constexpr int kMaxFlares = 32;
    struct HeadFlare {
        float x, y, radius, amount;  // pixels; its strength before how much of it shows
        float shows;                 // how much of it shows (eased from picture to picture)
        double area;                 // its query's square: pixels times samples
        bool tested;
    };
    std::vector<HeadFlare> flares_now, flares_last;
    GLuint flare_test_prog = 0, head_flare_prog = 0, head_flare_query[kMaxFlares]{};
    GLint flare_test_loc[2]{}, head_flare_loc[2]{};
    bool head_flare_tried = false;
    // Where one of a car's headlights (SceneFrame::headlights) is marked in its _glow maps: the
    // largest lamp marked on its side, or the other side's mirrored; false: none is marked.
    bool marked_lamp(const SceneFrame& f, const SceneObject& o, const float* light, float out[3]) {
        const std::vector<float>& parts = *f.object_parts;
        const CarLamp* best = nullptr;
        const float* at = nullptr;
        float best_side = 0, best_w = 0;
        for (const CarLamp& l : lights_of(*o.mesh)) {
            const size_t base = (size_t(o.first_part) + size_t(l.part)) * size_t(SceneFrame::kObjectTexels) * 4;
            if (!l.headlight || base + 16 > parts.size()) continue;
            const float* t = parts.data() + base;
            // (the light in the part's axes: which side of the car it is on)
            const float lx = t[0] * (light[0] - t[3]) + t[1] * (light[1] - t[7]) + t[2] * (light[2] - t[11]);
            const float side = (lx < 0) == (l.p[0] < 0) ? 1.0f : -1.0f;
            if (best && (side < best_side || (side == best_side && l.w <= best_w))) continue;
            best = &l, at = t, best_side = side, best_w = l.w;
        }
        if (!best) return false;
        for (int k = 0; k < 3; ++k) out[k] = at[k] * best->p[0] * best_side + at[4 + k] * best->p[1] + at[8 + k] * best->p[2] + at[4 * k + 3];
        return true;
    }
    // (in the picture's framebuffer, after the cars, before the samples are averaged)
    void test_headlights(const SceneFrame& f, int ns) {
        flares_last.swap(flares_now);
        flares_now.clear();
        for (size_t i = 0; i < flares_last.size(); ++i) {
            HeadFlare& l = flares_last[i];
            if (!l.tested) continue;
            GLint passed = 0;
            gl::GetQueryObjectiv(head_flare_query[i], GL_QUERY_RESULT, &passed);
            const float seen = l.area > 0 ? std::clamp(float(double(passed) / l.area), 0.0f, 1.0f) : 0.0f;
            l.shows += (seen - l.shows) * 0.6f;
        }
        if (head_flare <= 0 || !f.headlights || !f.objects || !f.object_parts || f.backdrop) return;
        if (!head_flare_tried) {
            head_flare_tried = true;
            flare_test_prog = gl::make_program("headlight test", kHeadTestVs, kHeadTestFs);
            head_flare_prog = gl::make_program("headlight flare", kHeadFlareVs, kHeadFlareFs);
            if (flare_test_prog) {
                flare_test_loc[0] = gl::GetUniformLocation(flare_test_prog, "u_rect");
                flare_test_loc[1] = gl::GetUniformLocation(flare_test_prog, "u_tz");
            }
            if (head_flare_prog) {
                head_flare_loc[0] = gl::GetUniformLocation(head_flare_prog, "u_hf");
                head_flare_loc[1] = gl::GetUniformLocation(head_flare_prog, "u_size");
            }
            if (flare_test_prog && head_flare_prog) gl::GenQueries(kMaxFlares, head_flare_query);
        }
        if (!head_flare_query[0]) return;
        fresh_lamps();
        const Camera& cam = *f.cam;
        const Mat3 v = view_matrix(cam);
        const float scale = float(f.height) / 200.0f;
        const float fx = cam.focal * f.unit_x, fy = cam.focal * scale;
        // the eye (world axes, from the camera): the projection's, at 128 in front of the camera's middle
        const float eye[3] = {v.m[2][0] * 128.0f, v.m[2][1] * 128.0f, v.m[2][2] * 128.0f};
        const std::vector<float>& lights = *f.headlights;
        const std::vector<float>& parts = *f.object_parts;
        const size_t n = lights.size() / size_t(SceneFrame::kHeadlightFloats);
        bool drawing = false;
        for (size_t i = 0; i < n && flares_now.size() < size_t(kMaxFlares); ++i) {
            const float* q = lights.data() + i * size_t(SceneFrame::kHeadlightFloats);
            const size_t oi = size_t(q[7]);
            if (oi >= f.objects->size()) continue;
            const SceneObject& o = (*f.objects)[oi];
            if (!o.mesh || o.shadow_only || !o.in_view) continue;
            // (as marked in a _glow map, else as painted on the nose; the light is cast from ahead of it)
            float lamp[3] = {q[8], q[9], q[10]};
            if (lib) marked_lamp(f, o, q, lamp);
            const float to[3] = {eye[0] - lamp[0], eye[1] - lamp[1], eye[2] - lamp[2]};
            const float dist = std::sqrt(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
            if (dist < 1.0f) continue;
            // facing the camera: the way it shines (more level than its beam, which dips to the road)
            const float way[3] = {q[3], q[4] * 0.3f, q[5]};
            const float wl = std::sqrt(way[0] * way[0] + way[1] * way[1] + way[2] * way[2]);
            if (wl < 1e-4f) continue;
            const float facing = (to[0] * way[0] + to[1] * way[1] + to[2] * way[2]) / (dist * wl);
            float face = std::clamp((facing - 0.3f) / 0.6f, 0.0f, 1.0f);
            face = face * face * (3.0f - 2.0f * face);
            if (face <= 0) continue;
            float s[3];
            for (int r = 0; r < 3; ++r) s[r] = v.m[r][0] * lamp[0] + v.m[r][1] * lamp[1] + v.m[r][2] * lamp[2];
            const float d = 128.0f - s[2];
            if (d < 60.0f) continue;
            const float x = float(f.width) * 0.5f + cam.shift_x * f.unit_x - fx * s[0] / d, y = cam.center_y * scale - fy * s[1] / d;
            const float radius = std::clamp(fy * 26.0f / d, float(f.height) / 320.0f, float(f.height) * 0.03f);
            if (x < -radius * 18 || y < -radius * 8 || x > float(f.width) + radius * 18 || y > float(f.height) + radius * 8) continue;
            // (dimmer far off, but never gone: a lamp in the dark flares however far it is)
            const float amount = head_flare * face * std::clamp(std::sqrt(fy * 40.0f / d), 0.35f, 1.0f);
            // (as near as the car's nearest part is drawn: see draw_brake_glows)
            float bias = 0.0f;
            const size_t np = o.mesh ? o.mesh->parts.size() : 0;
            for (size_t pi = 0; pi < np; ++pi) {
                const size_t base = (size_t(o.first_part) + pi) * size_t(SceneFrame::kObjectTexels) * 4;
                if (base + 16 <= parts.size()) bias = std::max(bias, parts[base + 12]);
            }
            const float tz = 1.0f / std::max(1.0f, d - 40.0f - bias);
            // how much of it showed in the last picture: the one there nearest it, if any was near
            HeadFlare l{x, y, radius, amount, 0.0f, 0.0, false};
            float best = std::max(24.0f, radius * 4.0f);
            best *= best;
            for (const HeadFlare& p : flares_last) {
                const float dd = (p.x - x) * (p.x - x) + (p.y - y) * (p.y - y);
                if (dd < best) best = dd, l.shows = p.shows;
            }
            // a square of whole pixels about the lamp; only what is on the screen can show
            const float half = std::max(1.5f, radius * 0.4f);
            const float x0 = std::floor(x - half), y0 = std::floor(y - half), x1 = std::floor(x + half) + 1, y1 = std::floor(y + half) + 1;
            l.area = double(x1 - x0) * double(y1 - y0) * double(std::max(ns, 1));
            const float cx0 = std::max(x0, 0.0f), cy0 = std::max(y0, 0.0f), cx1 = std::min(x1, float(f.width)), cy1 = std::min(y1, float(f.height));
            if (cx0 < cx1 && cy0 < cy1) {
                if (!drawing) {
                    drawing = true;
                    gl::UseProgram(flare_test_prog);
                    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
                    glDisable(GL_BLEND);
                    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
                    glDisable(GL_STENCIL_TEST);
                    glEnable(GL_DEPTH_TEST);
                    glDepthFunc(GL_GEQUAL);
                    glDepthMask(GL_FALSE);
                    gl::BindVertexArray(sky_vao);
                }
                gl::Uniform4f(flare_test_loc[0], cx0 / float(f.width) * 2 - 1, cy0 / float(f.height) * 2 - 1, cx1 / float(f.width) * 2 - 1, cy1 / float(f.height) * 2 - 1);
                gl::Uniform1f(flare_test_loc[1], tz);
                gl::BeginQuery(GL_SAMPLES_PASSED, head_flare_query[flares_now.size()]);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
                gl::EndQuery(GL_SAMPLES_PASSED);
                l.tested = true;
            }
            flares_now.push_back(l);
        }
        if (drawing) {
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glDepthMask(GL_TRUE);
        }
    }
    // over the picture (its colour texture's framebuffer)
    void draw_headlight_flares(const SceneFrame& f) {
        if (!head_flare_prog || head_flare <= 0) return;
        std::vector<float> data;
        for (const HeadFlare& l : flares_now) {
            const float a = l.amount * l.shows;
            if (a > 0.003f) data.insert(data.end(), {l.x, l.y, a, l.radius});
        }
        if (data.empty()) return;
        const gl::GpuZone z("headlight flares");
        gl::BindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, f.width, f.height);
        gl::UseProgram(head_flare_prog);
        gl::Uniform4fv(head_flare_loc[0], GLsizei(data.size() / 4), data.data());
        gl::Uniform2f(head_flare_loc[1], float(f.width), float(f.height));
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
        gl::BindVertexArray(sky_vao);
        glDrawArrays(GL_TRIANGLES, 0, GLsizei(data.size() / 4 * 6));
        gl::BindVertexArray(0);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDisable(GL_BLEND);
    }
    double blur_time = 0;
    GLuint blur_mask = 0, blur_ms_mask = 0, blur_mask_fbo = 0, blur_copy = 0, blur_copy_fbo = 0, blur_prog = 0;
    // (ours) SSAO (set_ssao): the track's 1 / z beside the picture (attachment 3), resolved into
    // ao_mask; its occlusion into ao_tex; the picture copied into ao_copy to be darkened
    SsaoSettings ssao;
    GLuint ao_mask = 0, ao_ms_mask = 0, ao_mask_fbo = 0, ao_tex = 0, ao_fbo = 0, ao_copy = 0, ao_copy_fbo = 0, ao_prog = 0, ao_apply_prog = 0;
    GLint ao_loc[7]{}, ao_apply_loc[4]{};
    bool ao_ok = false;
    void free_ao() {
        for (GLuint* f : {&ao_mask_fbo, &ao_fbo, &ao_copy_fbo})
            if (*f) gl::DeleteFramebuffers(1, f), *f = 0;
        for (GLuint* x : {&ao_mask, &ao_tex, &ao_copy})
            if (*x) glDeleteTextures(1, x), *x = 0;
        if (ao_ms_mask) gl::DeleteRenderbuffers(1, &ao_ms_mask), ao_ms_mask = 0;
        ao_ok = false;
    }
    bool ensure_ao() {
        if (ao_ok) return true;
        if (!fbo) return false;
        ao_mask = make_texture_2d(GL_RGBA32F, w, h, GL_RGBA, GL_FLOAT, nullptr);
        ao_tex = make_texture_2d(GL_R8, w, h, GL_RED, GL_UNSIGNED_BYTE, nullptr);
        ao_copy = make_texture_2d(GL_RGBA8, w, h, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        bool ok = true;
        const std::pair<GLuint*, GLuint> targets[] = {{&ao_mask_fbo, ao_mask}, {&ao_fbo, ao_tex}, {&ao_copy_fbo, ao_copy}};
        for (const auto& [fb, tex] : targets) {
            gl::GenFramebuffers(1, fb);
            gl::BindFramebuffer(GL_FRAMEBUFFER, *fb);
            gl::FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
            ok = ok && gl::CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        }
        if (samples) {
            gl::GenRenderbuffers(1, &ao_ms_mask);
            gl::BindRenderbuffer(GL_RENDERBUFFER, ao_ms_mask);
            gl::RenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_RGBA32F, w, h);
            gl::BindFramebuffer(GL_FRAMEBUFFER, ms_fbo);
            gl::FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, GL_RENDERBUFFER, ao_ms_mask);
        } else {
            gl::BindFramebuffer(GL_FRAMEBUFFER, fbo);
            gl::FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, GL_TEXTURE_2D, ao_mask, 0);
        }
        ok = ok && gl::CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        gl::BindFramebuffer(GL_FRAMEBUFFER, 0);
        if (ok && !ao_prog) {
            ao_prog = gl::make_program("ssao", vertex_source(kSkyVs, false).c_str(), kAoFs);
            ao_apply_prog = gl::make_program("ssao apply", vertex_source(kSkyVs, false).c_str(), kAoApplyFs);
            if (ao_prog && ao_apply_prog) {
                gl::UseProgram(ao_prog);
                gl::Uniform1i(gl::GetUniformLocation(ao_prog, "u_mask"), 0);
                const char* names[] = {"u_proj", "u_size", "u_radius", "u_bias", "u_far", "u_power", "u_samples"};
                for (int i = 0; i < 7; ++i) ao_loc[i] = gl::GetUniformLocation(ao_prog, names[i]);
                gl::UseProgram(ao_apply_prog);
                gl::Uniform1i(gl::GetUniformLocation(ao_apply_prog, "u_color"), 0);
                gl::Uniform1i(gl::GetUniformLocation(ao_apply_prog, "u_mask"), 1);
                gl::Uniform1i(gl::GetUniformLocation(ao_apply_prog, "u_ao"), 2);
                const char* names2[] = {"u_size", "u_strength", "u_keep", "u_show"};
                for (int i = 0; i < 4; ++i) ao_apply_loc[i] = gl::GetUniformLocation(ao_apply_prog, names2[i]);
            }
        }
        if (!ok || !ao_prog || !ao_apply_prog) {
            SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OpenGL: no SSAO");
            free_ao();
            ssao.on = false;
            return false;
        }
        ao_ok = true;
        return true;
    }
    // The occlusion worked out from the track's depths (resolved into ao_mask), then put on the picture.
    void draw_ao(const SceneFrame& f) {
        const gl::GpuZone z("ssao");
        const Camera& cam = *f.cam;
        const float scale = float(f.height) / 200.0f;
        gl::BindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
        gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, ao_copy_fbo);
        gl::BlitFramebuffer(0, 0, f.width, f.height, 0, 0, f.width, f.height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        gl::BindVertexArray(sky_vao);
        glViewport(0, 0, f.width, f.height);
        gl::BindFramebuffer(GL_FRAMEBUFFER, ao_fbo);
        gl::UseProgram(ao_prog);
        gl::Uniform4f(ao_loc[0], float(f.width) * 0.5f + cam.shift_x * f.unit_x, cam.center_y * scale, cam.focal * f.unit_x, cam.focal * scale);
        gl::Uniform2f(ao_loc[1], float(f.width), float(f.height));
        gl::Uniform1f(ao_loc[2], ssao.radius);
        gl::Uniform1f(ao_loc[3], ssao.bias);
        gl::Uniform1f(ao_loc[4], ssao.reach);
        gl::Uniform1f(ao_loc[5], ssao.power);
        gl::Uniform1i(ao_loc[6], std::clamp(ssao.samples, 4, 64));
        gl::ActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, ao_mask);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        gl::BindFramebuffer(GL_FRAMEBUFFER, fbo);
        gl::UseProgram(ao_apply_prog);
        gl::Uniform2f(ao_apply_loc[0], float(f.width), float(f.height));
        gl::Uniform1f(ao_apply_loc[1], ssao.strength);
        gl::Uniform1f(ao_apply_loc[2], ssao.keep_bright);
        gl::Uniform1i(ao_apply_loc[3], ssao.show ? 1 : 0);
        gl::ActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, ao_tex);
        gl::ActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, ao_mask);
        gl::ActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, ao_copy);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        gl::BindVertexArray(0);
    }

    // (ours) The rain (set_rain; the shaders: rain_shaders.h), over the finished picture: a copy of it
    // with smaller versions, and its depths, to look things up in.
    bool rain_lens = false, rain_wipers = false, rain_sheltered = false, rain_ok = false, rain_tried = false;
    std::vector<std::array<float, 3>> rain_cars;  // where the cars are (world, on the ground)
    GLuint rain_copy = 0, rain_copy_fbo = 0, rain_depth = 0, rain_depth_fbo = 0, rain_sampler = 0;
    struct RainProg {
        GLuint id = 0;
        std::map<std::string, GLint> at;
        GLint operator[](const char* name) {
            const auto [it, first] = at.try_emplace(name, -1);
            if (first) it->second = gl::GetUniformLocation(id, name);
            return it->second;
        }
    };
    RainProg wet_prog, drops_prog, splash_prog, spray_prog, lens_prog;
    // how the camera and the cars have moved since the last picture
    bool rain_have_prev = false;
    double rain_prev_time = 0;
    float rain_prev[3]{}, rain_going[3]{};
    std::vector<std::array<float, 3>> rain_cars_prev, rain_cars_going;
    static constexpr double kWetDown = 8.0 * 64.0 * 168.0, kWetBack = 8.0 * 64.0 * 336.0;  // (kCarRainFunc: 64 of the running drops' lengths, eighths of the way)
    struct CarWet {
        double gone = 0;              // how far the drops on it have been blown back
        float back = 0, sit = 1;      // how much they are, how many sit (0..1)
    };
    std::vector<CarWet> rain_cars_wet;
    // the drops on the glass: how many, how far the running ones have gone (down, to the right), which way, how fast
    float glass_wet = 1.0f, glass_slide = 0.0f, glass_side = 0.0f, glass_way = 1.0f, glass_fast = 0.0f;
    float glass_ahead[2]{}, glass_turn = 0.0f, glass_lean = 0.0f;  // where it looked, how fast it turns (radians a second, to the left), how they lean for it
    float wipe_at = 0.0f, wipe_sweep = 1.1f, wipe_wait = 0.6f, wipe_before = 1e4f;  // the wipers' round so far, there and back, lying still; the round before
    void free_rain() {
        for (GLuint* b : {&rain_copy_fbo, &rain_depth_fbo})
            if (*b) gl::DeleteFramebuffers(1, b), *b = 0;
        for (GLuint* t : {&rain_copy, &rain_depth})
            if (*t) glDeleteTextures(1, t), *t = 0;
        rain_ok = rain_have_prev = false;
    }
    bool ensure_rain() {
        if (rain_ok) return true;
        if (!fbo || (rain_tried && !wet_prog.id)) return false;
        rain_copy = make_texture_2d(GL_RGBA8, w, h, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 5);
        // (the same format as the picture's own depths: they are copied as they are)
        rain_depth = make_texture_2d(GL_DEPTH32F_STENCIL8, w, h, GL_DEPTH_STENCIL, GL_FLOAT_32_UNSIGNED_INT_24_8_REV, nullptr);
        gl::GenFramebuffers(1, &rain_copy_fbo);
        gl::BindFramebuffer(GL_FRAMEBUFFER, rain_copy_fbo);
        gl::FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rain_copy, 0);
        bool ok = gl::CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        gl::GenFramebuffers(1, &rain_depth_fbo);
        gl::BindFramebuffer(GL_FRAMEBUFFER, rain_depth_fbo);
        gl::FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, rain_depth, 0);
        glDrawBuffer(GL_NONE);
        glReadBuffer(GL_NONE);
        ok = ok && gl::CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        gl::BindFramebuffer(GL_FRAMEBUFFER, 0);
        if (!rain_tried) {
            rain_tried = true;
            gl::GenSamplers(1, &rain_sampler);  // (the picture from above read as depths, not compared)
            for (const auto& [what, how] : {std::pair<GLenum, GLint>{GL_TEXTURE_MIN_FILTER, GL_NEAREST}, {GL_TEXTURE_MAG_FILTER, GL_NEAREST}, {GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE},
                                            {GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE}, {0x884C /* GL_TEXTURE_COMPARE_MODE */, 0 /* GL_NONE */}})
                gl::SamplerParameteri(rain_sampler, what, how);
            const std::string head = std::string("#version 330 core\n") + kRainHash + kRainFunc, whole = vertex_source(kSkyVs, false);
            wet_prog.id = gl::make_program("wet road", whole.c_str(), (std::string("#version 330 core\n") + kSkyFunc + kRainHash + kRainFunc + kWetFs).c_str());
            drops_prog.id = gl::make_program("raindrops", (head + kDropsVs).c_str(), (head + kDropsFs).c_str());
            splash_prog.id = gl::make_program("splashes", (head + kSplashVs).c_str(), (head + kSplashFs).c_str());
            spray_prog.id = gl::make_program("spray", (head + kSprayVs).c_str(), (head + kSprayFs).c_str());
            lens_prog.id = gl::make_program("drops on the glass", whole.c_str(), (head + kLensFs).c_str());
        }
        if (!ok || !wet_prog.id || !drops_prog.id || !splash_prog.id || !spray_prog.id || !lens_prog.id) {
            SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OpenGL: no rain");
            free_rain();
            if (wet_prog.id) gl::DeleteProgram(wet_prog.id), wet_prog.id = 0;  // (not tried again)
            return false;
        }
        rain_ok = true;
        return true;
    }
    // The picture so far into rain_copy, with its smaller versions.
    void copy_for_rain(const SceneFrame& f) {
        gl::BindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
        gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, rain_copy_fbo);
        gl::BlitFramebuffer(0, 0, f.width, f.height, 0, 0, f.width, f.height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        gl::ActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, rain_copy);
        gl::GenerateMipmap(GL_TEXTURE_2D);
    }
    // One of the rain's programs, ready to draw into the picture (units: 0 the copy, 1 the depths,
    // 2 the panorama, 3 the road's mask, 4 the picture from above).
    void rain_program(RainProg& p, const SceneFrame& f) {
        const Camera& cam = *f.cam;
        const float scale = float(f.height) / 200.0f;
        const Mat3 view = view_matrix(cam);
        gl::BindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, f.width, f.height);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_BLEND);
        gl::BindVertexArray(sky_vao);
        const std::pair<GLenum, GLuint> bound[] = {{GL_TEXTURE_2D, rain_copy}, {GL_TEXTURE_2D, rain_depth}, {GL_TEXTURE_2D, pano_rgb_tex}, {GL_TEXTURE_2D, blur_mask}, {GL_TEXTURE_2D_ARRAY, csm_tex}};
        for (int i = 4; i >= 0; --i) {
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + i));
            glBindTexture(bound[i].first, bound[i].second);
        }
        gl::BindSampler(4, rain_sampler);
        gl::UseProgram(p.id);
        gl::Uniform1i(p["u_color"], 0);
        gl::Uniform1i(p["u_depth"], 1);
        gl::Uniform1i(p["u_pano_rgb"], 2);
        gl::Uniform1i(p["u_mask"], 3);
        gl::Uniform1i(p["u_above"], 4);
        gl::Uniform4f(p["u_proj"], float(f.width) * 0.5f + cam.shift_x * f.unit_x, cam.center_y * scale, cam.focal * f.unit_x, cam.focal * scale);
        gl::Uniform2f(p["u_size"], float(f.width), float(f.height));
        gl::UniformMatrix3fv(p["u_c2w"], 1, GL_FALSE, &view.m[0][0]);
        gl::Uniform3f(p["u_eye"], view.m[2][0] * 128.0f, view.m[2][1] * 128.0f, view.m[2][2] * 128.0f);
        gl::Uniform1f(p["u_rain"], rain);
        gl::Uniform1i(p["u_above_on"], csm_ready ? 1 : 0);
        gl::UniformMatrix4fv(p["u_above_at"], 1, GL_TRUE, csm_mat + kCascades * 16);
        // (the drops' colour: the grey light they catch)
        const float light = std::clamp((ambient[0] + ambient[1] + ambient[2]) / 3.0f, 0.25f, 1.0f);
        gl::Uniform3f(p["u_light"], 0.8f * light, 0.86f * light, 0.92f * light);
    }
    void rain_done() {
        gl::BindSampler(4, 0);
        gl::BindVertexArray(0);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDisable(GL_BLEND);
        gl::ActiveTexture(GL_TEXTURE0);
    }
    // The eye's place (world).
    static std::array<double, 3> eye_of(const Camera& cam) {
        const Mat3 v = view_matrix(cam);
        return {double(cam.x) + double(v.m[2][0]) * 128.0, double(cam.y) + double(v.m[2][1]) * 128.0, double(cam.z) + double(v.m[2][2]) * 128.0};
    }
    static float wrapped(double v, double period) { return float(v - std::floor(v / period) * period); }
    // The road made wet and the distance hazy (after the samples are averaged, before the blur).
    void draw_wet(const SceneFrame& f) {
        const gl::GpuZone z("wet road");
        gl::BindFramebuffer(GL_READ_FRAMEBUFFER, samples ? ms_fbo : fbo);
        gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, rain_depth_fbo);
        gl::BlitFramebuffer(0, 0, f.width, f.height, 0, 0, f.width, f.height, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
        copy_for_rain(f);
        rain_program(wet_prog, f);
        const std::array<double, 3> eye = eye_of(*f.cam);
        gl::Uniform2f(wet_prog["u_ground"], wrapped(eye[0], 8192.0), wrapped(eye[2], 8192.0));
        gl::Uniform1f(wet_prog["u_time"], wrapped(blur_time, 640.0));
        gl::Uniform1i(wet_prog["u_has_pano"], pano_rgb_tex ? 1 : 0);
        gl::Uniform1f(wet_prog["u_overcast"], std::min(rain, 1.0f));
        glDrawArrays(GL_TRIANGLES, 0, 3);
        rain_done();
    }
    // How fast the camera and the cars go, from where they were in the last picture.
    void rain_motion(const SceneFrame& f) {
        const float now[3] = {f.cam->x, f.cam->y, f.cam->z};
        const double dt = blur_time - rain_prev_time;
        const auto far_apart = [](const float* a, const float* b) {
            const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
            return x * x + y * y + z * z > 3000.0f * 3000.0f;
        };
        if (rain_have_prev && dt == 0.0) return;  // (the same moment again)
        const bool go = rain_have_prev && dt > 0.0 && dt < 0.25;
        const float ease = go ? float(1.0 - std::exp(-dt * 12.0)) : 1.0f;
        const bool cut = !go || far_apart(now, rain_prev);
        for (int k = 0; k < 3; ++k) rain_going[k] = cut ? 0.0f : rain_going[k] + (float((now[k] - rain_prev[k]) / dt) - rain_going[k]) * ease;
        rain_cars_going.resize(rain_cars.size(), {0, 0, 0});
        for (size_t i = 0; i < rain_cars.size(); ++i) {
            const bool jump = !go || i >= rain_cars_prev.size() || far_apart(rain_cars[i].data(), rain_cars_prev[i].data());
            for (size_t k = 0; k < 3; ++k)
                rain_cars_going[i][k] = jump ? 0.0f : rain_cars_going[i][k] + (float((rain_cars[i][k] - rain_cars_prev[i][k]) / dt) - rain_cars_going[i][k]) * ease;
        }
        // the drops on each: the faster it goes the faster they are blown back, and the fewer sit
        rain_cars_wet.resize(rain_cars.size());
        for (size_t i = 0; i < rain_cars.size() && go; ++i) {
            CarWet& wet = rain_cars_wet[i];
            const auto& v = rain_cars_going[i];
            const float speed = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            const auto smooth = [](float a, float b, float x) {
                x = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
                return x * x * (3.0f - 2.0f * x);
            };
            // (km/h: units a second * 0.017)
            wet.gone += 2300.0 * std::pow(double(std::min(speed, 20000.0f)) / 18000.0, 1.3) * dt;
            wet.back += (smooth(1800.0f, 6500.0f, speed) - wet.back) * float(1.0 - std::exp(-dt * 2.0));
            const float sit = std::max(0.04f, 1.0f - smooth(0.0f, 6300.0f, speed));
            wet.sit += std::clamp(sit - wet.sit, -0.8f * float(dt), 0.12f * float(dt));  // (blown off in a second or so, back in some eight)
        }
        if (go) {
            const float speed = std::sqrt(rain_going[0] * rain_going[0] + rain_going[1] * rain_going[1] + rain_going[2] * rain_going[2]);
            const float run = 0.25f - std::min(speed, 18000.0f) * 0.00012f;  // (the wind pushes them up from about 35 km/h)
            glass_fast = std::fabs(run) * 1.45f;
            glass_slide += run * 1.45f * float(dt);
            glass_way = std::clamp(run * 6.0f, -1.0f, 1.0f);
            // in a bend they are left behind, to the outside of it
            const Mat3 view = view_matrix(*f.cam);
            const float ahead[2] = {-view.m[2][0], -view.m[2][2]};
            const float across = glass_ahead[0] * ahead[1] - glass_ahead[1] * ahead[0], along = glass_ahead[0] * ahead[0] + glass_ahead[1] * ahead[1];
            const float turn = along > 0.9f ? std::atan2(across, along) / float(dt) : 0.0f;  // (not across a cut)
            glass_turn += (std::clamp(turn, -3.0f, 3.0f) - glass_turn) * float(1.0 - std::exp(-dt * 6.0));
            glass_lean = 0.9f * std::tanh(glass_turn * 1.8f) * std::clamp((speed - 1200.0f) / 3000.0f, 0.0f, 1.0f);
            glass_side += glass_lean * glass_fast * float(dt);
            std::memcpy(glass_ahead, ahead, sizeof ahead);
            const float to = rain_sheltered ? 0.3f : 1.0f;
            glass_wet += std::clamp(to - glass_wet, -0.2f * float(dt), 0.35f * float(dt));
            if (rain_wipers) {
                // the harder it rains the faster they go, and the less they wait
                if (wipe_at == 0.0f || wipe_at + float(dt) >= wipe_sweep + wipe_wait) {
                    if (wipe_at > 0.0f) wipe_before = wipe_sweep + wipe_wait, wipe_at = std::max(0.0f, wipe_at - wipe_before);
                    const float hard = glass_wet * std::min(rain, 2.0f);
                    wipe_sweep = std::clamp(1.45f - 0.35f * hard, 0.85f, 1.4f);
                    wipe_wait = std::clamp(1.7f - 1.1f * hard, 0.0f, 2.0f);
                }
                wipe_at += float(dt);
            }
        }
        std::memcpy(rain_prev, now, sizeof now);
        rain_cars_prev = rain_cars;
        rain_prev_time = blur_time;
        rain_have_prev = true;
    }
    // The spray, the splashes and the falling drops.
    void draw_rain(const SceneFrame& f) {
        const gl::GpuZone z("rain");
        rain_motion(f);
        const std::array<double, 3> eye = eye_of(*f.cam);
        const Mat3 view = view_matrix(*f.cam);
        float ahead[2] = {-view.m[2][0], -view.m[2][2]};
        const auto blending = [] {
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
        };
        // the cars' spray, the furthest first
        std::vector<std::pair<float, size_t>> order;
        for (size_t i = 0; i < rain_cars.size(); ++i) {
            const auto& v = rain_cars_going[i];
            const double x = rain_cars[i][0] - eye[0], zz = rain_cars[i][2] - eye[2];
            const float speed = std::sqrt(v[0] * v[0] + v[2] * v[2]), dist = float(std::sqrt(x * x + zz * zz));
            if (speed > 600.0f && dist < 25000.0f) order.push_back({dist, i});
        }
        std::sort(order.begin(), order.end());
        if (order.size() > 16) order.resize(16);
        if (!order.empty()) {
            std::reverse(order.begin(), order.end());
            std::vector<float> at, going;
            for (const auto& [dist, i] : order) {
                const auto& v = rain_cars_going[i];
                const float speed = std::sqrt(v[0] * v[0] + v[2] * v[2]);
                at.insert(at.end(), {float(rain_cars[i][0] - eye[0]), float(rain_cars[i][1] - eye[1]), float(rain_cars[i][2] - eye[2]),
                                     std::min(rain, 1.5f) * std::clamp((speed - 600.0f) / 4000.0f, 0.0f, 1.0f)});
                going.insert(going.end(), v.begin(), v.end());
            }
            rain_program(spray_prog, f);
            gl::Uniform4fv(spray_prog["u_car"], GLsizei(order.size()), at.data());
            gl::Uniform3fv(spray_prog["u_going"], GLsizei(order.size()), going.data());
            gl::Uniform1f(spray_prog["u_time"], wrapped(blur_time / 0.9, 4096.0));
            blending();
            glDrawArrays(GL_TRIANGLES, 0, GLsizei(order.size()) * 48 * 6);
        }
        if (csm_ready) {
            constexpr double kBox = 4000.0;
            rain_program(splash_prog, f);
            gl::Uniform2f(splash_prog["u_box"], float(kBox), float(kBox));
            gl::Uniform2f(splash_prog["u_move"], wrapped(-eye[0], kBox), wrapped(-eye[2], kBox));
            gl::Uniform2f(splash_prog["u_mid"], ahead[0] * 1700.0f, ahead[1] * 1700.0f);
            // (at speed each is a blur too quick to see)
            const float past = std::sqrt(rain_going[0] * rain_going[0] + rain_going[2] * rain_going[2]);
            gl::Uniform1f(splash_prog["u_strong"], 0.5f * std::clamp(1.1f - past / 14000.0f, 0.2f, 1.0f));
            gl::Uniform1f(splash_prog["u_time"], wrapped(blur_time / 0.22, 4096.0));
            blending();
            glDrawArrays(GL_TRIANGLES, 0, int(2400.0f * rain) * 6);
        }
        // the drops: a near box of them and a wide one
        constexpr double kFall[3] = {200.0, -1700.0, 110.0};  // (units a second: 8 m/s, a little wind)
        constexpr double kBoxes[2][3] = {{3200.0, 2400.0, 3200.0}, {11000.0, 7000.0, 11000.0}};
        const int near_n = int(1500.0f * rain), far_n = int(5600.0f * rain);
        float sizes[6], move[6], mid[6];
        for (int b = 0; b < 2; ++b)
            for (int k = 0; k < 3; ++k) {
                sizes[b * 3 + k] = float(kBoxes[b][k]);
                move[b * 3 + k] = wrapped(kFall[k] * blur_time - eye[size_t(k)], kBoxes[b][k]);
                mid[b * 3 + k] = k == 1 ? 0.0f : ahead[k / 2] * float(kBoxes[b][k]) * 0.35f;
            }
        rain_program(drops_prog, f);
        gl::Uniform3fv(drops_prog["u_box"], 2, sizes);
        gl::Uniform3fv(drops_prog["u_move"], 2, move);
        gl::Uniform3fv(drops_prog["u_mid"], 2, mid);
        gl::Uniform1i(drops_prog["u_near"], near_n);
        constexpr float kShutter = 1.0f / 45.0f;
        gl::Uniform3f(drops_prog["u_streak"], (float(kFall[0]) - rain_going[0]) * kShutter, (float(kFall[1]) - rain_going[1]) * kShutter, (float(kFall[2]) - rain_going[2]) * kShutter);
        blending();
        glDrawArrays(GL_TRIANGLES, 0, (near_n + far_n) * 6);
        rain_done();
    }
    // The drops on the glass (the driver's view), over everything but the HUD.
    void draw_lens(const SceneFrame& f) {
        if (!rain_lens) return;
        const gl::GpuZone z("drops on the glass");
        copy_for_rain(f);
        rain_program(lens_prog, f);
        gl::Uniform1f(lens_prog["u_time"], wrapped(blur_time, 512.0 / 0.125));
        gl::Uniform4f(lens_prog["u_slide"], glass_slide, glass_side, glass_way, glass_fast);
        gl::Uniform1f(lens_prog["u_lean"], glass_lean);
        gl::Uniform3f(lens_prog["u_wipe"], wipe_at, rain_wipers ? wipe_sweep : 0.0f, wipe_before);
        gl::Uniform1f(lens_prog["u_amount"], glass_wet * std::min(rain, 1.5f));
        glDrawArrays(GL_TRIANGLES, 0, 3);
        rain_done();
    }

    GLint blur_loc[8]{};
    bool blur_ok = false, blur_have_prev = false;
    Camera blur_prev{};
    double blur_prev_time = 0;
    float blur_prev_proj[4]{};
    void free_blur() {
        if (blur_mask_fbo) gl::DeleteFramebuffers(1, &blur_mask_fbo);
        if (blur_copy_fbo) gl::DeleteFramebuffers(1, &blur_copy_fbo);
        if (blur_mask) glDeleteTextures(1, &blur_mask);
        if (blur_copy) glDeleteTextures(1, &blur_copy);
        if (blur_ms_mask) gl::DeleteRenderbuffers(1, &blur_ms_mask);
        blur_mask = blur_ms_mask = blur_mask_fbo = blur_copy = blur_copy_fbo = 0;
        blur_ok = blur_have_prev = false;
    }
    bool ensure_blur() {
        if (blur_ok) return true;
        if (!fbo) return false;
        blur_mask = make_texture_2d(GL_RG32F, w, h, GL_RG, GL_FLOAT, nullptr);
        blur_copy = make_texture_2d(GL_RGBA8, w, h, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindTexture(GL_TEXTURE_2D, blur_copy);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl::GenFramebuffers(1, &blur_mask_fbo);
        gl::BindFramebuffer(GL_FRAMEBUFFER, blur_mask_fbo);
        gl::FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, blur_mask, 0);
        bool ok = gl::CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        gl::GenFramebuffers(1, &blur_copy_fbo);
        gl::BindFramebuffer(GL_FRAMEBUFFER, blur_copy_fbo);
        gl::FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, blur_copy, 0);
        ok = ok && gl::CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        // (the mask beside the picture: drawn into with glDrawBuffers)
        if (samples) {
            gl::GenRenderbuffers(1, &blur_ms_mask);
            gl::BindRenderbuffer(GL_RENDERBUFFER, blur_ms_mask);
            gl::RenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_RG32F, w, h);
            gl::BindFramebuffer(GL_FRAMEBUFFER, ms_fbo);
            gl::FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_RENDERBUFFER, blur_ms_mask);
        } else {
            gl::BindFramebuffer(GL_FRAMEBUFFER, fbo);
            gl::FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, blur_mask, 0);
        }
        ok = ok && gl::CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        gl::BindFramebuffer(GL_FRAMEBUFFER, 0);
        if (ok && !blur_prog) {
            blur_prog = gl::make_program("motion blur", vertex_source(kSkyVs, false).c_str(), kBlurFs);
            if (blur_prog) {
                gl::UseProgram(blur_prog);
                gl::Uniform1i(gl::GetUniformLocation(blur_prog, "u_color"), 0);
                gl::Uniform1i(gl::GetUniformLocation(blur_prog, "u_mask"), 1);
                const char* names[] = {"u_rot", "u_shift", "u_proj", "u_proj_prev", "u_scale", "u_max", "u_taps", "u_size"};
                for (int i = 0; i < 8; ++i) blur_loc[i] = gl::GetUniformLocation(blur_prog, names[i]);
            }
        }
        if (!ok || !blur_prog) {
            SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OpenGL: no motion blur");
            free_blur();
            blur_strength = 0;
            return false;
        }
        blur_ok = true;
        return true;
    }

    // The picture blurred along the road's movement on the screen since the last picture (where
    // the camera was then), as far as it moves in a 60th of a second times the strength.
    void draw_blur(const SceneFrame& f) {
        const Camera& cam = *f.cam;
        const float scale = float(f.height) / 200.0f;
        const float proj[4] = {float(f.width) * 0.5f + cam.shift_x * f.unit_x, cam.center_y * scale, cam.focal * f.unit_x, cam.focal * scale};
        const double dt = blur_time - blur_prev_time;
        const float dx = cam.x - blur_prev.x, dy = cam.y - blur_prev.y, dz = cam.z - blur_prev.z;
        // (not across a cut: the first picture, a jump, a long wait)
        const bool go = blur_have_prev && dt > 1e-4 && dt < 0.25 && dx * dx + dy * dy + dz * dz < 6000.0f * 6000.0f;
        if (go) {
            const gl::GpuZone z("motion blur");
            gl::BindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
            gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, blur_copy_fbo);
            gl::BlitFramebuffer(0, 0, f.width, f.height, 0, 0, f.width, f.height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            gl::BindFramebuffer(GL_FRAMEBUFFER, fbo);
            glViewport(0, 0, f.width, f.height);
            gl::UseProgram(blur_prog);
            // the camera's space now -> then: then's view times now's turned back, and where it was
            const Mat3 now = view_matrix(cam), then = view_matrix(blur_prev);
            float rot[9], shift[3];
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) {
                    float s = 0;
                    for (int k = 0; k < 3; ++k) s += then.m[r][k] * now.m[c][k];
                    rot[r * 3 + c] = s;
                }
                shift[r] = then.m[r][0] * dx + then.m[r][1] * dy + then.m[r][2] * dz;
            }
            gl::UniformMatrix3fv(blur_loc[0], 1, GL_TRUE, rot);
            gl::Uniform3f(blur_loc[1], shift[0], shift[1], shift[2]);
            gl::Uniform4f(blur_loc[2], proj[0], proj[1], proj[2], proj[3]);
            gl::Uniform4f(blur_loc[3], blur_prev_proj[0], blur_prev_proj[1], blur_prev_proj[2], blur_prev_proj[3]);
            gl::Uniform1f(blur_loc[4], float(blur_strength / 60.0 / dt));
            gl::Uniform1f(blur_loc[5], 0.08f * float(f.height));
            gl::Uniform1i(blur_loc[6], 16);
            gl::Uniform2f(blur_loc[7], float(f.width), float(f.height));
            gl::ActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, blur_mask);
            gl::ActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, blur_copy);
            glDisable(GL_BLEND);
            glDisable(GL_DEPTH_TEST);
            gl::BindVertexArray(sky_vao);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            gl::BindVertexArray(0);
        }
        blur_prev = cam;
        std::memcpy(blur_prev_proj, proj, sizeof proj);
        blur_prev_time = blur_time;
        blur_have_prev = true;
    }

    // The reflections' cube (ours): six faces of the scene around the player's car, drawn a
    // face or two a frame (set_cube_face), layers of a texture array; the shader finds the face
    // and texel of a direction with the faces' view matrices (cube_view).
    GLuint cube_tex = 0, cube_fbo[6]{}, cube_depth = 0;  // (a framebuffer per face: changing what one draws into costs more)
    int cube_w = 0, cube_h = 0, cube_face = -1;
    bool cube_drawn[6]{};
    bool ensure_cube(int nw, int nh) {
        if (cube_fbo[0] && cube_w == nw && cube_h == nh) return true;
        free_cube();
        glGenTextures(1, &cube_tex);
        glBindTexture(GL_TEXTURE_2D_ARRAY, cube_tex);
        gl::TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, nw, nh, 6, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, 2);  // (as small as car_surface samples: paint and wheels softer than glass)
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl::GenerateMipmap(GL_TEXTURE_2D_ARRAY);
        gl::GenRenderbuffers(1, &cube_depth);
        gl::BindRenderbuffer(GL_RENDERBUFFER, cube_depth);
        gl::RenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH32F_STENCIL8, nw, nh);
        gl::GenFramebuffers(6, cube_fbo);
        bool ok = true;
        for (int face = 0; face < 6; ++face) {
            gl::BindFramebuffer(GL_FRAMEBUFFER, cube_fbo[face]);
            gl::FramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, cube_tex, 0, face);
            gl::FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, cube_depth);
            ok = ok && gl::CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        }
        gl::BindFramebuffer(GL_FRAMEBUFFER, 0);
        if (!ok) {
            free_cube();
            return false;
        }
        cube_w = nw;
        cube_h = nh;
        return true;
    }
    // The menus' cube (ours): no world to reflect, so a studio's, a picture all round (twice as wide
    // as high, straight up along its top edge): StOo's (assets/studio.png), or the texture folder's
    // studio.png.
    bool studio_made = false;
    static RgbaImage studio_picture(const std::string& file) {
        SurfacePtr s = file.empty() ? nullptr : load_image_rgba(file);
        if (!file.empty() && !s) SDL_Log("textures: cannot read %s: %s", file.c_str(), SDL_GetError());
        if (!s) {
            SurfacePtr raw(SDL_LoadSurface_IO(SDL_IOFromConstMem(kStudioPng, sizeof kStudioPng), true));
            if (raw) s.reset(SDL_ConvertSurface(raw.get(), SDL_PIXELFORMAT_RGBA32));
        }
        RgbaImage out;
        if (!s) return out;
        out.width = s->w;
        out.height = s->h;
        out.pixels.resize(size_t(s->w) * size_t(s->h) * 4);
        for (int y = 0; y < s->h; ++y)
            std::memcpy(out.pixels.data() + size_t(y) * size_t(s->w) * 4, static_cast<const uint8_t*>(s->pixels) + size_t(y) * size_t(s->pitch), size_t(s->w) * 4);
        return out;
    }
    void make_studio() {
        const int k = std::clamp(quality.reflections, 1, 2);  // (LOW / HIGH, as the races' cube)
        if (studio_made && cube_tex && cube_w == kCubeFaceW * k) return;
        if (!ensure_cube(kCubeFaceW * k, kCubeFaceH * k)) return;
        const RgbaImage own = studio_picture(pack ? pack->studio() : std::string());
        if (own.pixels.empty()) return;
        studio_made = true;
        Mat3 views[6];
        for (int face = 0; face < 6; ++face) views[face] = view_matrix(cube_face_camera(0, 0, 0, face, 1.0f));
        std::vector<uint8_t> px(size_t(cube_w) * size_t(cube_h) * 6 * 4);
        parallel(size_t(cube_h) * 6, [&](size_t row) {
            const int face = int(row) / cube_h, y = int(row) % cube_h;
            const Mat3& m = views[face];
            for (int x = 0; x < cube_w; ++x) {
                // the texel's direction: camera space, then the transpose to the world
                const float cx = (0.5f - (x + 0.5f) / float(cube_w)) * 2.0f, cy = (0.5f - (y + 0.5f) / float(cube_h)) * 2.0f, cz = -1.0f;
                const float wx = m.m[0][0] * cx + m.m[1][0] * cy + m.m[2][0] * cz;
                const float wy = m.m[0][1] * cx + m.m[1][1] * cy + m.m[2][1] * cz;
                const float wz = m.m[0][2] * cx + m.m[1][2] * cy + m.m[2][2] * cz;
                const float len = std::sqrt(wx * wx + wy * wy + wz * wz);
                float az = std::atan2(wx, -wz) / 6.28318530718f;
                az -= std::floor(az);
                const float fx = az * float(own.width) - 0.5f, fy = std::acos(std::clamp(wy / len, -1.0f, 1.0f)) / 3.14159265f * float(own.height) - 0.5f;
                const int x0 = int(std::floor(fx)), y0 = int(std::floor(fy));
                uint8_t* q = px.data() + (row * size_t(cube_w) + size_t(x)) * 4;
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
            }
        });
        glBindTexture(GL_TEXTURE_2D_ARRAY, cube_tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        gl::TexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, cube_w, cube_h, 6, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        gl::GenerateMipmap(GL_TEXTURE_2D_ARRAY);
        for (bool& b : cube_drawn) b = true;
    }
    void free_cube() {
        studio_made = false;
        if (cube_fbo[0]) gl::DeleteFramebuffers(6, cube_fbo);
        if (cube_tex) glDeleteTextures(1, &cube_tex);
        if (cube_depth) gl::DeleteRenderbuffers(1, &cube_depth);
        if (cube_all_fbo) gl::DeleteFramebuffers(1, &cube_all_fbo);
        if (cube_all_depth) glDeleteTextures(1, &cube_all_depth);
        cube_all_fbo = cube_all_depth = 0;
        cube_tex = cube_depth = 0;
        for (GLuint& b : cube_fbo) b = 0;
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
        const bool same = l ? lib && lib_serial == l->serial() : !lib;
        if (same) lib = l;
        if (same && pal_in == palette && t.shade_table == shade_of && palette_tex && !pack_changed) return;
        if (l && same && t.shade_table == shade_of && palette_tex && !pack_changed && repalette(t, pal_in)) return;
        pack_changed = false;
        free_textures();
        lib = l;
        lib_serial = l ? l->serial() : 0;
        palette = pal_in;
        shade_of = t.shade_table;
        make_tables(t);
        if (!lib) return;

        const uint64_t t0 = SDL_GetTicksNS();
        const auto& mats = lib->materials();
        entries.assign(mats.size(), Entry{});
        mades.assign(mats.size(), Made{});
        emit_cpu.assign(mats.size(), RgbaImage{});
        emit_cpu_frames.assign(mats.size(), {});
        emit_pic.assign(mats.size(), {});
        emit_pic_frame.assign(mats.size(), {});
        bloom_any = false;
        emit_scale.assign(mats.size(), 1);
        lamps_stale = true;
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
            if (pack->find(texture_hash(*lib, mats[mi], to), mi < t.object_textures.size() ? t.object_textures[mi].key : 0, t.map) != mades[mi].hash) same = false;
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
            if (holes_in(jobs[i].mi)) dilate(img.pixels.data(), img.width, img.height);
            made[i] = layer_image(e.group, e.layer + jobs[i].frame, img);
        });
        upload_layers(made);
        // the tinted frames over their originals (made again by retint())
        bool any = false;
        for (TintedFrame& tf : tinted) {
            if (!hit[tf.mi]) continue;
            // (a frame with its own replacement under its layers keeps it)
            if (size_t(tf.frame) < mades[tf.mi].stock.size() && !mades[tf.mi].stock[size_t(tf.frame)]) continue;
            tf.stock = stock_frame(mats[tf.mi], tf.frame, mades[tf.mi].scale);
            any = true;
        }
        if (any) {
            tint_stats.clear();
            hue_stats.clear();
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
            if (group > kHueLayer && group <= kHueLayer + kTintGroups) {
                HueStat& hs = hue_stats[TintTable::at(tf.car, tf.scheme, group - kHueLayer)];
                for (size_t i = 0; i + 3 < img.pixels.size(); i += 4)
                    if (img.pixels[i + 3] >= 128) hs.add({img.pixels[i], img.pixels[i + 1], img.pixels[i + 2]});
                continue;
            }
            if (group < 1 || group > kTintGroups) continue;
            TintStat& st = tint_stats[TintTable::at(tf.car, tf.scheme, group)];
            for (size_t i = 0; i + 3 < img.pixels.size() && i + 3 < tf.stock.pixels.size(); i += 4) {
                if (img.pixels[i + 3] < 128) continue;
                st.grey += (img.pixels[i] + img.pixels[i + 1] + img.pixels[i + 2]) / 3.0;
                const double r = tf.stock.pixels[i], g = tf.stock.pixels[i + 1], b = tf.stock.pixels[i + 2];
                st.r += r;
                st.g += g;
                st.b += b;
                st.n += 1;
                const double hi = std::max({r, g, b}), lo = std::min({r, g, b});
                const double sat = hi > 8.0 ? (hi - lo) / hi : 0.0, wt = sat * sat;
                st.wr += r * wt;
                st.wg += g * wt;
                st.wb += b * wt;
                st.w += wt;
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
        std::vector<std::vector<RgbaImage>> gloss(mats.size());  // (empty images: frames without one)
        std::vector<std::vector<RgbaImage>> emit(mats.size());   // (the same; their alpha: the full-brightness map)
        std::vector<char> emit_lights(mats.size(), 0);           // (an emission map of its own: it makes lamps)
        std::vector<std::vector<RgbaImage>> lamp_maps(mats.size());  // (with _light maps: what makes the lamps, emission and light maps added; else the emission maps)
        std::vector<std::vector<RgbaImage>> bloom(mats.size());  // (the glow maps, premultiplied; empty images: none)
        if (pack && !pack->empty()) {
            parallel(mats.size(), [&](size_t mi) {
                const Material& m = mats[mi];
                if (!texture_replaceable(m)) return;
                const uint64_t h = pack->find(texture_hash(*lib, m, palette), mi < t.object_textures.size() ? t.object_textures[mi].key : 0, t.map);
                mades[mi].hash = h;
                if (!h) return;
                const int frames = texture_frames(m);
                const bool car = car_of(mi) >= 0;
                std::vector<RgbaImage> imgs(static_cast<size_t>(frames));
                std::vector<std::vector<std::pair<int, RgbaImage>>> lay(static_cast<size_t>(frames));
                int s = 1;
                bool any = false, any_layers = false, any_gloss = false, any_emit = false, any_fb = false, any_bloom = false;
                std::vector<RgbaImage> gl_imgs(static_cast<size_t>(frames)), em_imgs(static_cast<size_t>(frames)), fb_imgs(static_cast<size_t>(frames));
                std::vector<RgbaImage> bl_imgs(static_cast<size_t>(frames)), li_imgs(static_cast<size_t>(frames));
                bool any_light = false;
                // (a frame without an _emit, _fullbright or _bloom map of its own takes that of another
                // frame showing the same picture before the one for all frames: the frame list often
                // repeats pictures, which texextract writes once)
                const auto same_picture = [&](int f, auto own) {
                    if (own(h, f)) return f;
                    for (int k = 0; k < frames; ++k)
                        if (k != f && m.frame_pixels[size_t(k)] == m.frame_pixels[size_t(f)] && own(h, k)) return k;
                    return f;
                };
                for (int f = 0; f < frames; ++f) {
                    const int fb_f = same_picture(f, [&](uint64_t hh, int k) { return pack->own_fullbright(hh, k); });
                    const int bl_f = same_picture(f, [&](uint64_t hh, int k) { return pack->own_bloom(hh, k); });
                    const int em_f = same_picture(f, [&](uint64_t hh, int k) { return pack->own_emit(hh, k); });
                    const int li_f = same_picture(f, [&](uint64_t hh, int k) { return pack->own_light(hh, k); });
                    if (pack->has_light(h, li_f)) {
                        if (auto img = pack->load_light(h, li_f); img && img->width > 0 && img->height > 0) {
                            li_imgs[size_t(f)] = std::move(*img);
                            any_light = true;
                        }
                    }
                    if (pack->has_bloom(h, bl_f)) {
                        if (auto img = pack->load_bloom(h, bl_f); img && img->width > 0 && img->height > 0) {
                            s = std::max(s, std::clamp(int(std::lround(double(img->width) / m.width)), 1, 16));
                            bl_imgs[size_t(f)] = std::move(*img);
                            any_bloom = true;
                        }
                    }
                    if (pack->has_fullbright(h, fb_f)) {
                        if (auto img = pack->load_fullbright(h, fb_f); img && img->width > 0 && img->height > 0) {
                            s = std::max(s, std::clamp(int(std::lround(double(img->width) / m.width)), 1, 16));
                            fb_imgs[size_t(f)] = std::move(*img);
                            any_fb = true;
                        }
                    }
                    if (pack->has_emit(h, em_f)) {
                        if (auto img = pack->load_emit(h, em_f); img && img->width > 0 && img->height > 0) {
                            s = std::max(s, std::clamp(int(std::lround(double(img->width) / m.width)), 1, 16));
                            em_imgs[size_t(f)] = std::move(*img);
                            any_emit = true;
                        }
                    }
                    // its gloss map: its own, one of another frame showing the same picture, or (a
                    // car) its paint scheme's first frame's
                    if (car) {
                        int q = f;
                        for (int k = 0; k < frames && !pack->has_gloss(h, q); ++k)
                            if (m.frame_pixels[size_t(k)] == m.frame_pixels[size_t(f)] && pack->has_gloss(h, k)) q = k;
                        if (!pack->has_gloss(h, q)) q = frames == 8 && f >= 4 ? 4 : 0;
                        if (auto img = pack->load_gloss(h, q); img && img->width > 0 && img->height > 0) {
                            s = std::max(s, std::clamp(int(std::lround(double(img->width) / m.width)), 1, 16));
                            gl_imgs[size_t(f)] = std::move(*img);
                            any_gloss = true;
                        }
                    } else if (pack->has_gloss(h, f)) {
                        // (the scenery: its own, or the one for all its frames)
                        if (auto img = pack->load_gloss(h, f); img && img->width > 0 && img->height > 0) {
                            s = std::max(s, std::clamp(int(std::lround(double(img->width) / m.width)), 1, 16));
                            gl_imgs[size_t(f)] = std::move(*img);
                            any_gloss = true;
                        }
                    }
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
                        // (the wheels: the second scheme's frames take the first's wheel layers. The
                        // menus' copy of the wheels has 8 frames where the tracks' has 2)
                        else if (first == 4) {
                            const auto lg = pack->layer_groups(h);
                            for (const int q : {f - 4, 0}) {
                                bool wheels = false, other = false;
                                for (const auto& [lf, grp] : lg)
                                    if (lf == q || lf < 0) (grp == kTintWheels ? wheels : other) = true;
                                if (wheels && !other && pack->has_frame(h, q)) {
                                    g = q;
                                    break;
                                }
                            }
                        }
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
                if (!any && !any_layers && !any_gloss && !any_emit && !any_fb && !any_bloom && !any_light) return;
                // (ours) a solid material's replacement with transparent texels cuts holes in it too
                bool cut = false;
                if (!texture_has_holes(m))
                    for (const RgbaImage& img : imgs)
                        for (size_t i = 3; i < img.pixels.size() && !cut; i += 4) cut = img.pixels[i] < 128;
                mades[mi].cut = cut;
                const bool holes = texture_has_holes(m) || cut;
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
                if (any_gloss) {
                    for (RgbaImage& img : gl_imgs)
                        if (!img.pixels.empty()) img = resample(img, m.width * s, m.height * s);
                    gloss[mi] = std::move(gl_imgs);
                }
                if (any_emit) {
                    for (RgbaImage& img : em_imgs) {
                        if (img.pixels.empty()) continue;
                        img = resample(img, m.width * s, m.height * s);
                        for (size_t i = 0; i + 3 < img.pixels.size(); i += 4)  // (premultiplied: black or clear gives no light)
                            for (int c = 0; c < 3; ++c) img.pixels[i + size_t(c)] = uint8_t((img.pixels[i + size_t(c)] * img.pixels[i + 3] + 127) / 255);
                    }
                }
                if (any_light) {
                    // (ours) the light maps: lamps alone, the emission maps' light added to theirs
                    std::vector<RgbaImage> lm(static_cast<size_t>(frames));
                    for (int f = 0; f < frames; ++f) {
                        RgbaImage li = li_imgs[size_t(f)];
                        const RgbaImage& em = em_imgs[size_t(f)];
                        if (!li.pixels.empty()) {
                            li = resample(li, m.width * s, m.height * s);
                            for (size_t i = 0; i + 3 < li.pixels.size(); i += 4)  // (premultiplied, as the emission maps)
                                for (int c = 0; c < 3; ++c) li.pixels[i + size_t(c)] = uint8_t((li.pixels[i + size_t(c)] * li.pixels[i + 3] + 127) / 255);
                        }
                        if (li.pixels.empty()) lm[size_t(f)] = em;
                        else {
                            if (!em.pixels.empty())
                                for (size_t i = 0; i + 3 < li.pixels.size() && i + 3 < em.pixels.size(); i += 4)
                                    for (int c = 0; c < 3; ++c) li.pixels[i + size_t(c)] = uint8_t(std::min(255, li.pixels[i + size_t(c)] + em.pixels[i + size_t(c)]));
                            lm[size_t(f)] = std::move(li);
                        }
                    }
                    lamp_maps[mi] = std::move(lm);
                    emit_lights[mi] = 1;
                }
                if (any_emit || any_fb) {
                    // (the emission map's alpha: the full-brightness map, nothing where there is none)
                    for (int f = 0; f < frames; ++f) {
                        RgbaImage& img = em_imgs[size_t(f)];
                        const RgbaImage& fb = fb_imgs[size_t(f)];
                        if (img.pixels.empty() && fb.pixels.empty()) continue;
                        if (img.pixels.empty()) {
                            img.width = m.width * s;
                            img.height = m.height * s;
                            img.pixels.assign(size_t(img.width) * size_t(img.height) * 4, 0);
                        }
                        if (fb.pixels.empty()) {
                            for (size_t i = 3; i < img.pixels.size(); i += 4) img.pixels[i] = 0;
                            continue;
                        }
                        const RgbaImage mask = resample(fb, img.width, img.height);
                        for (size_t i = 3; i < img.pixels.size(); i += 4) img.pixels[i] = mask.pixels[i];
                    }
                    emit[mi] = std::move(em_imgs);
                    emit_lights[mi] = any_emit || any_light;
                }
                if (any_bloom) {
                    // (the glow maps' layers follow the emission maps', which they need: none, if there are none)
                    for (RgbaImage& img : bl_imgs)
                        if (!img.pixels.empty()) img = resample(img, m.width * s, m.height * s);
                    bloom[mi] = std::move(bl_imgs);
                    if (emit[mi].empty()) emit[mi].assign(size_t(frames), RgbaImage{});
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
                // (the car's animation word picks the frame: its paint scheme is the top bit, so the
                // second half of the frames is the second car's, the wheels' 2 frames one each)
                tf.scheme = frames >= 2 && f >= frames / 2 ? 1 : 0;
                // (under the layers: the frame's own replacement where it has one and no layers of
                // its own, else the original)
                tf.stock = lay.empty() && size_t(f) < repl[mi].size() && !repl[mi][size_t(f)].pixels.empty() ? repl[mi][size_t(f)] : stock_frame(m, f, s);
                tf.layers = std::move(lay);
                // (the menus' copy of a car, found by its name, can show another picture than the
                // tracks' copy the layers were made over)
                tf.own_picture = texture_hash(*lib, m, palette) == (mades[mi].hash & TexturePack::kHashBits);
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
        // (the floodlights' picture: front, brightness, bloom, back)
        const std::pair<int, int> flood_want = flood_frame ? std::pair{pot(flood_frame->color.width), pot(flood_frame->color.height)} : std::pair{0, 0};
        if (flood_frame) count[flood_want] += 4;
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
            if (!gloss[mi].empty()) {
                entries[mi].gloss_layer = g.layers;
                g.layers += frames;
            }
            if (!emit[mi].empty()) {
                entries[mi].emit_layer = g.layers;
                g.layers += frames;
            }
            if (!bloom[mi].empty()) {
                entries[mi].bloom = true;
                g.layers += frames;
                bloom_any = true;
            }
        }
        if (flood_frame) {
            const std::pair<int, int> size = into[flood_want];
            auto it = group_of.find(size);
            if (it == group_of.end()) {
                it = group_of.emplace(size, int(groups.size())).first;
                groups.push_back({0, size.first, size.second, 0});
            }
            Group& g = groups[size_t(it->second)];
            Entry front{it->second, g.layers, 1, float(g.w), float(g.h)}, back = front;
            front.emit_layer = g.layers + 1;
            front.bloom = !flood_frame->bloom.pixels.empty();
            bloom_any = bloom_any || front.bloom;
            back.layer = g.layers + 3;
            g.layers += 4;
            entries.push_back(front);
            entries.push_back(back);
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
        if (flood_frame) {
            const Entry& e = entries[mats.size()];
            const Group& g = groups[size_t(e.group)];
            const RgbaImage* layer[4] = {&flood_frame->color, &flood_frame->bright, &flood_frame->bloom, &flood_frame->back};
            for (size_t k = 0; k < 4; ++k) {
                if (layer[k]->pixels.empty()) continue;
                std::vector<uint8_t> px = layer[k]->pixels;
                if (k == 0 || k == 3) dilate(px.data(), layer[k]->width, layer[k]->height);
                tile(pixels[size_t(e.group)].data() + (size_t(e.layer) + k) * size_t(g.w) * size_t(g.h) * 4, g, px.data(), layer[k]->width, layer[k]->height);
            }
        }
        parallel(mats.size(), [&](size_t mi) {
            if (gloss[mi].empty()) return;
            const Entry& e = entries[mi];
            const Group& g = groups[size_t(e.group)];
            mades[mi].gloss.assign(gloss[mi].size(), 0);
            for (size_t f = 0; f < gloss[mi].size(); ++f) {
                RgbaImage& img = gloss[mi][f];
                if (img.pixels.empty()) continue;
                mades[mi].gloss[f] = 1;
                dilate(img.pixels.data(), img.width, img.height);  // (over the parts that are not there)
                tile(pixels[size_t(e.group)].data() + size_t(e.gloss_layer + int(f)) * size_t(g.w) * size_t(g.h) * 4, g, img.pixels.data(), img.width, img.height);
            }
        });
        // a car with gloss maps: its frames without one are matte (a skin whose maps are not
        // all made yet looks flat there, not in the default shine)
        {
            std::array<bool, kTintCars> glossy{};
            for (size_t mi = 0; mi < mats.size(); ++mi)
                if (const int c = car_of(mi); c >= 0 && !gloss[mi].empty()) glossy[size_t(c)] = true;
            for (size_t mi = 0; mi < mats.size(); ++mi)
                if (const int c = car_of(mi); c >= 0) mades[mi].matte = glossy[size_t(c)];
        }
        // the emission maps (frames without one: nothing)
        parallel(mats.size(), [&](size_t mi) {
            if (emit[mi].empty() && lamp_maps[mi].empty()) return;
            const Entry& e = entries[mi];
            const Group& g = groups[size_t(e.group)];
            for (size_t f = 0; f < emit[mi].size(); ++f) {
                const RgbaImage& img = emit[mi][f];
                if (img.pixels.empty()) continue;
                tile(pixels[size_t(e.group)].data() + size_t(e.emit_layer + int(f)) * size_t(g.w) * size_t(g.h) * 4, g, img.pixels.data(), img.width, img.height);
            }
            // what makes its lamps: the emission maps, or with light maps those added to them
            const std::vector<RgbaImage>& lit = lamp_maps[mi].empty() ? emit[mi] : lamp_maps[mi];
            for (const RgbaImage& img : lit)
                if (!img.pixels.empty() && emit_cpu[mi].pixels.empty() && emit_lights[mi]) {
                    emit_cpu[mi] = img;
                    emit_scale[mi] = scale[mi];
                }
            // (ours) a glow that changes from frame to frame: each picture's lamps of their own
            if (emit_lights[mi] && lit.size() > 1) {
                const auto none = [](const RgbaImage& i) {
                    for (size_t k = 0; k + 3 < i.pixels.size(); k += 4)
                        if (i.pixels[k] | i.pixels[k + 1] | i.pixels[k + 2]) return false;
                    return true;
                };
                // (the same glow: none in either, or the same colours)
                const auto glow = [&](const RgbaImage& a, const RgbaImage& b) {
                    const bool na = none(a), nb = none(b);
                    if (na || nb) return na == nb;
                    if (a.width != b.width || a.height != b.height) return false;
                    for (size_t k = 0; k + 3 < a.pixels.size(); k += 4)
                        if (a.pixels[k] != b.pixels[k] || a.pixels[k + 1] != b.pixels[k + 1] || a.pixels[k + 2] != b.pixels[k + 2]) return false;
                    return true;
                };
                std::vector<int> pic(lit.size(), -1), first;
                for (size_t f = 0; f < lit.size(); ++f) {
                    for (size_t q = 0; q < first.size() && pic[f] < 0; ++q)
                        if (glow(lit[size_t(first[q])], lit[f])) pic[f] = int(q);
                    if (pic[f] < 0) {
                        pic[f] = int(first.size());
                        first.push_back(int(f));
                    }
                }
                if (first.size() > 1) {
                    emit_cpu_frames[mi] = lit;
                    emit_pic[mi] = std::move(pic);
                    emit_pic_frame[mi] = std::move(first);
                    emit_scale[mi] = scale[mi];
                }
            }
            for (size_t f = 0; f < bloom[mi].size() && int(f) < e.frames; ++f) {
                const RgbaImage& img = bloom[mi][f];
                if (img.pixels.empty()) continue;
                tile(pixels[size_t(e.group)].data() + size_t(e.emit_layer + e.frames + int(f)) * size_t(g.w) * size_t(g.h) * 4, g, img.pixels.data(), img.width, img.height);
            }
        });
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
    // (tint layers in their group's colour; where none is set, the picture under them as it is: the
    // stock paint untouched, not made again in a colour measured off it)
    RgbaImage compose(const TintedFrame& tf) const {
        RgbaImage out = tf.stock;
        const bool holes = holes_in(tf.mi);
        for (const auto& [group, img] : tf.layers) {
            if (group > kHueLayer && group <= kHueLayer + kTintGroups) {
                // a hue layer: its own colours, turned round to the colour picked (STOCK: as they are)
                const auto want = tints.get(tf.car, tf.scheme, group - kHueLayer);
                const auto st = hue_stats.find(TintTable::at(tf.car, tf.scheme, group - kHueLayer));
                for (size_t i = 0; i + 3 < img.pixels.size() && i + 3 < out.pixels.size(); i += 4) {
                    const uint8_t a = img.pixels[i + 3];
                    if (a < 128) continue;
                    Rgb8 t{img.pixels[i], img.pixels[i + 1], img.pixels[i + 2]};
                    if (want && st != hue_stats.end()) t = hue_texel(t, st->second, *want);
                    out.pixels[i] = t.r;
                    out.pixels[i + 1] = t.g;
                    out.pixels[i + 2] = t.b;
                    out.pixels[i + 3] = holes ? a : 255;
                }
                continue;
            }
            Rgb8 c{};
            double mean = 128;
            if (group >= 1) {
                const auto want = tints.get(tf.car, tf.scheme, group);
                const auto st = tint_stats.find(TintTable::at(tf.car, tf.scheme, group));
                // STOCK: the picture under the layer as it is; over another picture than the layers
                // were made for (the menus' copy), the layer in that picture's colour there
                if (!want && (tf.own_picture || st == tint_stats.end())) continue;
                c = want ? *want : st->second.colour();
                if (st != tint_stats.end() && st->second.n > 0) mean = st->second.grey / st->second.n;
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
        // (the same track's in another copy, the replay's: the same picture)
        const uint64_t of_serial = t.materials ? t.materials->serial() : 0;
        if (bck && pano_of && of_serial && of_serial == pano_serial && pano_tex && !pano_pack_changed) pano_of = bck;
        if (bck == pano_of && (pano_tex || !bck) && !pano_pack_changed) return;
        pano_serial = of_serial;
        pano_pack_changed = false;
        if (pano_tex) glDeleteTextures(1, &pano_tex);
        if (pano_rgb_tex) glDeleteTextures(1, &pano_rgb_tex);
        pano_tex = pano_rgb_tex = 0;
        pano_of = bck;
        if (!bck || bck->width <= 0 || bck->height <= 0) return;
        pano_tex = make_texture_2d(GL_R8, bck->width, bck->height, GL_RED, GL_UNSIGNED_BYTE, bck->pixels.data());
        std::optional<RgbaImage> img;
        if (pack && !pack->empty())
            if (const uint64_t hash = pack->find(texture_hash(*bck, t.palette), 0, t.map); hash) img = pack->load(hash);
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
    void sky_uniforms(const SceneFrame& f, const SkyLoc& s_) { sky_uniforms(f, s_, f.cam, 1); }
    void sky_uniforms(const SceneFrame& f, const SkyLoc& s_, const Camera* cams, int count) {
        const GLint s_sky = s_.sky, s_has_pano = s_.has_pano, s_fill = s_.fill, s_wide = s_.wide, s_a = s_.a, s_b = s_.b, s_rot = s_.rot;
        gl::Uniform1i(s_sky, f.sky);
        gl::Uniform1i(s_.dir, count == 6 ? 1 : 0);
        {
            // (the sun: a fainter disc in the reflections; none in a menu's scene)
            const float grey = f.backdrop ? 0.0f : std::min(rain, 1.0f);  // (the rain's clouds: the same soft patch however strong the sun)
            const float shows = std::clamp(sun_strength, 0.0f, 1.0f);
            const float strength = f.backdrop ? 0.0f : sun_disc * (shows + (0.8f - shows) * grey);
            gl::Uniform1f(s_.overcast, grey);
            gl::Uniform4f(s_.sun, sun[0], sun[1], sun[2], strength);
            gl::Uniform3f(s_.sun_shift, sun_rgb[0] - 1.0f, sun_rgb[1] - 1.0f, sun_rgb[2] - 1.0f);
            gl::Uniform1i(s_.moon_on, moon ? (moon_tex ? 1 : 2) : 0);
            gl::Uniform1f(s_.moon_size, count == 6 ? kMoonRadius : kMoonPictureRadius);
            gl::Uniform1f(s_.moon_show, f.backdrop ? 0.0f : sun_disc);
            if (count == 1) {
                const Mat3 v = view_matrix(cams[0]);
                gl::UniformMatrix3fv(s_.cam, 1, GL_FALSE, &v.m[0][0]);
                const float scale = float(f.height) / 200.0f;
                gl::Uniform4f(s_.proj, float(f.width) * 0.5f + cams[0].shift_x * f.unit_x, cams[0].center_y * scale, cams[0].focal * f.unit_x, cams[0].focal * scale);
            }
        }
        if (count == 6) {
            float faces[6 * 9];
            for (int i = 0; i < 6; ++i) {
                const Mat3 v = view_matrix(cams[i]);  // (its rows are the camera's axes: read as columns)
                std::memcpy(faces + i * 9, &v.m[0][0], sizeof(float) * 9);
            }
            gl::UniformMatrix3fv(s_.face, 6, GL_FALSE, faces);
            const float scale = float(f.height) / 200.0f;
            gl::Uniform4f(s_.proj, float(f.width) * 0.5f + cams[0].shift_x * f.unit_x, cams[0].center_y * scale, cams[0].focal * f.unit_x, cams[0].focal * scale);
        }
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
            float a6[6 * 4], b6[6 * 4], rot6[6 * 2];
            for (int i = 0; i < count; ++i) {
            const Camera& cam = cams[i];
            const float scale = float(f.height) / 200.0f;
            const float horizon = (cam.center_y + cam.focal * std::sin(cam.pitch * kAngle)) * scale;
            const float top = horizon - 234.0f * scale;
            float s2 = std::sin(cam.roll * kAngle), c2 = std::cos(cam.roll * kAngle);
            if (!f.sky_tilt || s2 == 0.0f) {
                s2 = 0.0f;
                c2 = 1.0f;
            }
            const float cx = float(f.width) * 0.5f + cam.shift_x * f.unit_x, cy = cam.center_y * scale;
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
            const float a[4] = {x_offset, mid, cx, cy}, b[4] = {across, down, scale, top};
            std::memcpy(a6 + i * 4, a, sizeof a);
            std::memcpy(b6 + i * 4, b, sizeof b);
            rot6[i * 2] = s2;
            rot6[i * 2 + 1] = c2;
            }
            gl::Uniform1i(s_fill, bck->pixels[size_t(bck->height - 1) * size_t(bck->width)]);
            gl::Uniform1i(s_wide, f.wide ? 1 : 0);
            gl::Uniform4fv(s_a, count, a6);
            gl::Uniform4fv(s_b, count, b6);
            gl::Uniform2fv(s_rot, count, rot6);
        }
    }

    // What both scene programs sample, and the mesh's buffers.
    void bind_scene_textures() {
        gl::ActiveTexture(GL_TEXTURE3);
        glBindTexture(GL_TEXTURE_2D, pano_tex);
        gl::ActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, pano_rgb_tex);
        gl::ActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, palette_tex);
        gl::ActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, shade_tex);
        for (int g = 0; g < kMaxGroups; ++g) {
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kFirstGroupUnit + g));
            glBindTexture(GL_TEXTURE_2D_ARRAY, size_t(g) < groups.size() ? groups[size_t(g)].tex : 0);
        }
        gl::ActiveTexture(GL_TEXTURE0);
        if (mesh_ok && mesh_tex[0])
            for (int i = 0; i < 3; ++i) {
                gl::ActiveTexture(GLenum(GL_TEXTURE0 + kMeshUnit + i));
                glBindTexture(GL_TEXTURE_BUFFER, mesh_tex[i]);
            }
        gl::ActiveTexture(GL_TEXTURE0);
    }

    void draw_sky(const SceneFrame& f) {
        if (f.backdrop && backdrop_prog) {
            // a menu's backdrop instead of the sky
            const bool sized = backdrop_pack && (backdrop_w != f.width || backdrop_h != f.height);
            if (f.backdrop != backdrop_of || backdrop_pack != pack || sized) {
                if (backdrop_tex) glDeleteTextures(1, &backdrop_tex);
                backdrop_tex = 0;
                backdrop_of = f.backdrop;
                backdrop_pack = pack;
                backdrop_w = f.width;
                backdrop_h = f.height;
                if (pack && f.backdrop->ui_key && pack->has(f.backdrop->ui_key)) {
                    if (const auto own = pack->load(f.backdrop->ui_key); own && own->width > 0 && own->height > 0)
                        backdrop_tex = make_texture_2d(GL_RGBA8, f.width, f.height, GL_RGBA, GL_UNSIGNED_BYTE, ui_backdrop(*own, *f.backdrop, f.width, f.height).data());
                }
                if (!backdrop_tex) {
                    const RgbaImage img = panorama_rgba(*f.backdrop, f.backdrop->palette());
                    backdrop_tex = make_texture_2d(GL_RGBA8, img.width, img.height, GL_RGBA, GL_UNSIGNED_BYTE, img.pixels.data());
                }
            }
            gl::UseProgram(backdrop_prog);
            gl::Uniform2f(u_backdrop_size, float(f.width), float(f.height));
            gl::ActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, backdrop_tex);
            gl::BindVertexArray(sky_vao);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            return;
        }
        ensure_moon();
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
        if (mode == int(detail::FillMode::Textured) && mi >= 0 && size_t(mi) < mades.size() && mades[size_t(mi)].cut) mode = int(detail::FillMode::Transparent);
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
        if (fl.reflect && (flags & kTexels) && mode != int(detail::FillMode::Flat) && entries[size_t(mi)].gloss_layer >= 0) {
            const Entry& e = entries[size_t(mi)];
            const int f = ((fl.frame % e.frames) + e.frames) % e.frames;
            if (size_t(f) < mades[size_t(mi)].gloss.size() && mades[size_t(mi)].gloss[size_t(f)]) {
                base.flags = int16_t(base.flags | kGloss);
                base.flat = float(e.gloss_layer + f);
            }
        }
        base.lw = group >= 0 ? entries[size_t(mi)].lw : 1.0f;
        base.lh = group >= 0 ? entries[size_t(mi)].lh : 1.0f;
        if (fl.cap_iz) {
            base.iza = t.a.iz;
            base.izb = t.b.iz;
            base.izc = t.c.iz;
        }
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
            v.ground = fl.ground[0] * v.x + fl.ground[1] * v.y + fl.ground[2];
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
    GLint fs_units = 0;
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &fs_units);
    GLint all_units = 0;
    glGetIntegerv(0x8B4D /* GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS */, &all_units);
    const bool csm = fs_units >= 20 && all_units > kCsmUnit;
    d.lamps_ok = csm && fs_units >= 23 && all_units > kLampUnit + 2;
    d.baked_ok = d.lamps_ok && fs_units >= 25 && all_units > kBakeUnit + 1;
    d.floods_ok = d.baked_ok && fs_units >= 32 && all_units > kFloodUnit;
    d.patches_ok = d.baked_ok && fs_units >= 27 && all_units > kPatchUnit + 1;
    if (fs_units >= 32 && all_units > kShadowCellUnit) d.cells_prog = gl::make_program("shadow cells", Impl::vertex_source(kSkyVs, false).c_str(), kShadowCellsFs);
    d.cells_ok = d.cells_prog != 0;
    const std::string version = std::string("#version 330 core\n") + (fs_units >= 17 ? "#define SHADOWS\n" : "") + (fs_units >= 19 ? "#define GLASS\n" : "") +
                                (csm ? "#define LIGHTING\n" : "") + (d.lamps_ok ? "#define LAMPS\n" : "") + (d.baked_ok ? "#define BAKED\n" : "") +
                                (d.patches_ok ? "#define PATCHES\n" : "") + (d.floods_ok ? "#define FLOODS\n" : "") + (d.cells_ok ? "#define SHADOW_CELLS\n" : "") +
                                (fs_units >= 32 && all_units > kShadowTestUnit ? "#define SHADOW_TEST\n" : "");
    if (d.floods_ok && all_units > kLatticeUnit) d.lattice_prog = gl::make_program("lamps on objects", Impl::vertex_source(kSkyVs, false).c_str(), kLatticeFs);
    if (d.lattice_prog) {
        const GLuint lp = d.lattice_prog;
        gl::UseProgram(lp);
        for (int k = 0; k < 3; ++k) gl::Uniform1i(gl::GetUniformLocation(lp, k == 0 ? "u_ldata" : k == 1 ? "u_lcell" : "u_llist"), kLampUnit + k);
        d.lattice_grid = gl::GetUniformLocation(lp, "u_lgrid");
        d.lattice_grid_n = gl::GetUniformLocation(lp, "u_lgrid_n");
        d.lattice_box = gl::GetUniformLocation(lp, "u_box");
        d.lattice_up = gl::GetUniformLocation(lp, "u_up");
    }
    // (the moving objects' programs: no lightmap, which takes the units the lattice needs)
    std::string object_version = version;
    for (const char* word : {"#define BAKED\n", "#define PATCHES\n"})
        if (const size_t at = object_version.find(word); d.lattice_prog && at != std::string::npos) object_version.erase(at, std::strlen(word));
    if (d.lattice_prog) object_version += "#define LATTICE\n";
    d.glass_ok = fs_units >= 19;
    d.scene_prog = gl::make_program("scene", kSceneVs, (version + kSkyFunc + kSceneFs).c_str());
    // (the sky's programs draw the moon's picture; the others, whose fog is the sky, its glow only)
    const std::string sky_version = version + (all_units > kMoonUnit ? "#define MOON_SKY\n" : "");
    d.sky_prog = gl::make_program("sky", Impl::vertex_source(kSkyVs, false).c_str(), (sky_version + kSkyFunc + kSkyFs).c_str());
    d.backdrop_prog = gl::make_program("backdrop", Impl::vertex_source(kSkyVs, false).c_str(), kBackdropFs);
    if (d.backdrop_prog) {
        gl::UseProgram(d.backdrop_prog);
        gl::Uniform1i(gl::GetUniformLocation(d.backdrop_prog, "u_backdrop"), 0);
        d.u_backdrop_size = gl::GetUniformLocation(d.backdrop_prog, "u_size");
    }
    if (!d.scene_prog || !d.sky_prog) return false;
    gl::UseProgram(d.scene_prog);
    d.loc.find(d.scene_prog);
    d.scene_sky_loc.find(d.scene_prog);
    {
        // the track mesh: a program, and buffer textures large enough (else triangles from the CPU)
        GLint texels = 0, units = 0;
        glGetIntegerv(0x8C2B /* GL_MAX_TEXTURE_BUFFER_SIZE */, &texels);
        glGetIntegerv(0x8B4D /* GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS */, &units);
        if (texels >= 4 << 20 && units >= kMeshUnit + 3) d.track_prog = gl::make_program("track", Impl::vertex_source(kTrackVs, false).c_str(), (version + kSkyFunc + kSceneFs).c_str());
        if (d.track_prog) {
            gl::UseProgram(d.track_prog);
            d.track_loc.find(d.track_prog);
            d.track_sky_loc.find(d.track_prog);
            d.track_mesh_loc.find(d.track_prog);
            d.bloom_track_loc = gl::GetUniformLocation(d.track_prog, "u_bloom");
            d.mesh_ok = true;
            d.track_again_prog = gl::make_program("track again", Impl::vertex_source(kTrackVs, false).c_str(), (version + "#define AGAIN\n" + kSkyFunc + kSceneFs).c_str());
            if (d.track_again_prog) {
                gl::UseProgram(d.track_again_prog);
                d.track_again_loc.find(d.track_again_prog);
                d.track_again_sky_loc.find(d.track_again_prog);
                d.track_again_mesh_loc.find(d.track_again_prog);
                d.track_again_bloom = gl::GetUniformLocation(d.track_again_prog, "u_bloom");
            }
            if (d.baked_ok && d.track_again_prog) d.track_baked_prog = gl::make_program("track baked", Impl::vertex_source(kTrackVs, false).c_str(), (version + "#define ALL_BAKED\n" + kSkyFunc + kSceneFs).c_str());
            if (d.track_baked_prog) {
                gl::UseProgram(d.track_baked_prog);
                d.track_baked_loc.find(d.track_baked_prog);
                d.track_baked_sky_loc.find(d.track_baked_prog);
                d.track_baked_mesh_loc.find(d.track_baked_prog);
            }
            if (units >= kMeshUnit + 6) d.object_prog = gl::make_program("objects", Impl::vertex_source(kObjectVs, false).c_str(), (object_version + kRainHash + kCarRainFunc + kSkyFunc + kSceneFs).c_str());
            if (d.object_prog) {
                gl::UseProgram(d.object_prog);
                d.object_loc.find(d.object_prog);
                d.object_sky_loc.find(d.object_prog);
                d.object_obj_loc.find(d.object_prog);
                d.bloom_object_loc = gl::GetUniformLocation(d.object_prog, "u_bloom");
                if (fs_units >= 17 && units > kShadowUnit) d.shadow_prog = gl::make_program("shadows", kShadowVs, kShadowFs);
                if (d.shadow_prog) {
                    const GLuint sp = d.shadow_prog;
                    gl::UseProgram(sp);
                    gl::Uniform1i(gl::GetUniformLocation(sp, "u_mats"), kMeshUnit + 2);
                    gl::Uniform1i(gl::GetUniformLocation(sp, "u_tris"), kMeshUnit + 3);
                    gl::Uniform1i(gl::GetUniformLocation(sp, "u_parts"), kMeshUnit + 4);
                    gl::Uniform1i(gl::GetUniformLocation(sp, "u_list"), kMeshUnit + 5);
                    for (int g = 0; g < kMaxGroups; ++g) gl::Uniform1i(gl::GetUniformLocation(sp, ("u_tex" + std::to_string(g)).c_str()), kFirstGroupUnit + g);
                    d.sh_first = gl::GetUniformLocation(sp, "u_first");
                    d.sh_anim = gl::GetUniformLocation(sp, "u_anim");
                    d.sh_c = gl::GetUniformLocation(sp, "u_shadow_c");
                    d.sh_x = gl::GetUniformLocation(sp, "u_shadow_x");
                    d.sh_y = gl::GetUniformLocation(sp, "u_shadow_y");
                    d.sh_l = gl::GetUniformLocation(sp, "u_shadow_l");
                }
                if (d.shadow_prog && csm) d.hl_prog = gl::make_program("headlight shadows", kHeadShadowVs, kShadowFs);
                if (d.hl_prog) {
                    const GLuint hp = d.hl_prog;
                    gl::UseProgram(hp);
                    gl::Uniform1i(gl::GetUniformLocation(hp, "u_mats"), kMeshUnit + 2);
                    gl::Uniform1i(gl::GetUniformLocation(hp, "u_tris"), kMeshUnit + 3);
                    gl::Uniform1i(gl::GetUniformLocation(hp, "u_parts"), kMeshUnit + 4);
                    gl::Uniform1i(gl::GetUniformLocation(hp, "u_list"), kMeshUnit + 5);
                    for (int g = 0; g < kMaxGroups; ++g) gl::Uniform1i(gl::GetUniformLocation(hp, ("u_tex" + std::to_string(g)).c_str()), kFirstGroupUnit + g);
                    d.hl_mat_loc = gl::GetUniformLocation(hp, "u_mat");
                    d.hl_first_loc = gl::GetUniformLocation(hp, "u_first");
                    d.hl_anim_loc = gl::GetUniformLocation(hp, "u_anim");
                    d.hl_skip_loc = gl::GetUniformLocation(hp, "u_skip");
                }
            }
            if (csm) d.csm_prog = gl::make_program("sun shadows", kCsmVs, kShadowFs);
            if (d.csm_prog) {
                const GLuint cp = d.csm_prog;
                gl::UseProgram(cp);
                gl::Uniform1i(gl::GetUniformLocation(cp, "u_tris"), kMeshUnit);
                gl::Uniform1i(gl::GetUniformLocation(cp, "u_parts"), kMeshUnit + 1);
                gl::Uniform1i(gl::GetUniformLocation(cp, "u_mats"), kMeshUnit + 2);
                for (int g = 0; g < kMaxGroups; ++g) gl::Uniform1i(gl::GetUniformLocation(cp, ("u_tex" + std::to_string(g)).c_str()), kFirstGroupUnit + g);
                d.csm_mat_loc = gl::GetUniformLocation(cp, "u_mat");
                d.csm_cam_loc = gl::GetUniformLocation(cp, "u_cam");
                d.csm_anim_loc = gl::GetUniformLocation(cp, "u_anim");
            }
            bool layers = false;
            GLint n = 0;
            glGetIntegerv(0x821D /* GL_NUM_EXTENSIONS */, &n);
            for (GLint i = 0; i < n; ++i)
                if (const auto* e = reinterpret_cast<const char*>(gl::GetStringi(GL_EXTENSIONS, GLuint(i))))
                    layers = layers || std::strcmp(e, "GL_ARB_shader_viewport_layer_array") == 0;
            if (layers) {
                d.layer_track_prog = gl::make_program("track (layers)", Impl::vertex_source(kTrackVs, true).c_str(), (version + kSkyFunc + kSceneFs).c_str());
                d.layer_sky_prog = gl::make_program("sky (layers)", Impl::vertex_source(kSkyVs, true).c_str(), (sky_version + kSkyFunc + kSkyFs).c_str());
                if (d.object_prog) d.layer_object_prog = gl::make_program("objects (layers)", Impl::vertex_source(kObjectVs, true).c_str(), (object_version + kRainHash + kCarRainFunc + kSkyFunc + kSceneFs).c_str());
                if (d.layer_object_prog) {
                    gl::UseProgram(d.layer_object_prog);
                    d.layer_object_scene_loc.find(d.layer_object_prog);
                    d.layer_object_sky_loc.find(d.layer_object_prog);
                    d.layer_object_loc.find(d.layer_object_prog);
                }
                if (d.layer_track_prog && d.layer_sky_prog) {
                    gl::UseProgram(d.layer_track_prog);
                    d.layer_loc.find(d.layer_track_prog);
                    d.layer_track_sky_loc.find(d.layer_track_prog);
                    d.layer_mesh_loc.find(d.layer_track_prog);
                    gl::UseProgram(d.layer_sky_prog);
                    gl::Uniform1i(gl::GetUniformLocation(d.layer_sky_prog, "u_palette"), 0);
                    gl::Uniform1i(gl::GetUniformLocation(d.layer_sky_prog, "u_pano"), 3);
                    d.layer_sky_loc.find(d.layer_sky_prog);
                }
            }
        }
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
        GLint n = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &n);
        for (GLint i = 0; i < n; ++i)
            if (const auto* e = reinterpret_cast<const char*>(gl::GetStringi(GL_EXTENSIONS, GLuint(i)))) d.probe_small = d.probe_small || std::string_view(e) == "GL_EXT_texture_compression_s3tc";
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
    gl::EnableVertexAttribArray(8);
    gl::VertexAttribPointer(8, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), at(offsetof(Vertex, iza)));
    gl::EnableVertexAttribArray(7);
    gl::VertexAttribPointer(7, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), at(offsetof(Vertex, nxz)));
    gl::EnableVertexAttribArray(9);
    gl::VertexAttribPointer(9, 1, GL_FLOAT, GL_FALSE, sizeof(Vertex), at(offsetof(Vertex, ground)));
    gl::BindVertexArray(0);
    return glGetError() == GL_NO_ERROR;
}

bool GlScene::takes_mesh() const { return d_->mesh_ok; }
bool GlScene::takes_objects() const { return d_->object_prog != 0; }
bool GlScene::casts_shadows() const { return d_->shadow_prog != 0; }

uint64_t GlScene::glass_points(std::vector<std::array<float, 6>>& out) {
    Impl& d = *d_;
    if (!d.glass_ok || !d.layer_track_prog || !d.glass_mesh_now) return 0;
    d.find_glass(*d.glass_mesh_now);
    out = d.glass_points;
    return out.empty() ? 0 : d.glass_serial;
}

float GlScene::room_in_front(const std::array<float, 6>& at, float most) const {
    const TrackMesh* mesh = d_->glass_mesh;
    if (!mesh) return most;
    const float *o = at.data(), *n = at.data() + 3;
    const size_t step = size_t(TrackMesh::kTriTexels) * 4;
    for (size_t t = 0; t < mesh->tri_count(); ++t) {
        const float* v = mesh->tris.data() + t * step;
        const float* q = mesh->parts.data() + size_t(v[19]) * size_t(TrackMesh::kPartTexels) * 4;
        // (its plane, then its three sides)
        const float ax = q[0] + v[0] - o[0], ay = q[1] + v[1] - o[1], az = q[2] + v[2] - o[2];
        const float across = n[0] * v[16] + n[1] * v[17] + n[2] * v[18];
        if (std::fabs(across) < 1e-4f) continue;
        const float d = (ax * v[16] + ay * v[17] + az * v[18]) / across;
        if (d <= 0.0f || d >= most) continue;
        const float p[3] = {o[0] + n[0] * d - q[0], o[1] + n[1] * d - q[1], o[2] + n[2] * d - q[2]};
        int plus = 0, minus = 0;
        for (int k = 0; k < 3; ++k) {
            const float *a = v + k * 4, *b = v + (k + 1) % 3 * 4;
            const float e[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, c[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};
            const float s = (e[1] * c[2] - e[2] * c[1]) * v[16] + (e[2] * c[0] - e[0] * c[2]) * v[17] + (e[0] * c[1] - e[1] * c[0]) * v[18];
            plus += s > 0;
            minus += s < 0;
        }
        if (!plus || !minus) most = d;
    }
    return most;
}
void GlScene::set_glass(bool on) { d_->glass_on = on; }
void GlScene::set_flood_frame(std::shared_ptr<const FloodFrame> frame) {
    if (frame == d_->flood_frame) return;
    d_->flood_frame = std::move(frame);
    d_->pack_changed = true;
}
void GlScene::set_headlight_shadows(int whose, int quality) { d_->hl_cast = std::clamp(whose, 0, 4), d_->hl_quality = std::clamp(quality, 0, 2); }
void GlScene::set_cube_halves(bool on) { d_->cube_halves = on; }
void GlScene::set_flood_car_shadows(int lights) { d_->ft_lights = std::clamp(lights, 0, Impl::kFloodTiles); }
void GlScene::set_headlight_reach(float reach) { d_->hl_reach = std::max(1000.0f, reach); }
void GlScene::set_live_screen(int material, bool into) {
    d_->screen_mat = material;
    d_->screen_into = into && material >= 0;
}

void GlScene::set_road_sheen(float strength) { d_->sheen = std::max(0.0f, strength); }

void GlScene::set_rain(float strength, bool lens, bool wipers, bool sheltered, const std::vector<std::array<float, 3>>& cars) {
    Impl& d = *d_;
    d.rain = std::clamp(strength, 0.0f, 2.0f);
    d.rain_lens = lens;
    if (wipers && !d.rain_wipers) d.wipe_at = 0.0f, d.wipe_before = 1e4f;  // (from where they lie)
    d.rain_wipers = wipers;
    d.rain_sheltered = sheltered;
    d.rain_cars = cars;
    if (d.rain <= 0 && d.rain_ok) d.free_rain();
}
void GlScene::set_sun_disc(float strength) { d_->sun_disc = std::max(0.0f, strength); }
void GlScene::set_moon(bool on) {
    if (on != d_->moon) d_->moon_made = false;
    d_->moon = on;
}
void GlScene::set_brake_glow(float strength) { d_->brake_glow = std::max(0.0f, strength); }
void GlScene::set_headlight_flares(float strength) { d_->head_flare = std::max(0.0f, strength); }
void GlScene::set_bloom(float strength) { d_->bloom_strength = std::max(0.0f, strength); }
void GlScene::set_ssao(const SsaoSettings& s) {
    if (!s.on && d_->ssao.on) d_->free_ao();
    d_->ssao = s;
}
void GlScene::set_self_shadow(float offset) { d_->self_shadow = std::max(0.0f, offset); }
void GlScene::set_fresnel(float head_on, float glancing) {
    d_->fresnel[0] = std::clamp(head_on, 0.0f, 4.0f);
    d_->fresnel[1] = std::clamp(glancing, 0.0f, 1.0f);
}

void GlScene::set_ambient(const float rgb[3]) {
    for (int i = 0; i < 3; ++i) d_->ambient[i] = std::max(0.0f, rgb[i]);
}

void GlScene::set_lighting(float strength, bool lamps_only) {
    d_->lighting = std::clamp(strength, 0.0f, 1.0f);
    d_->lamps_only = lamps_only;
}

int GlScene::bake_progress() const {
    const Impl& d = *d_;
    return d.bake_thread.joinable() && !d.bake_finished ? std::max(0, d.bake_progress.load()) : -1;
}
void GlScene::bake_give_way(bool on) { d_->bake_busy = on ? std::max(1, int(std::thread::hardware_concurrency()) - 2) : bake_threads_most(); }

void GlScene::set_bake(const std::string& dir, bool wait) {
    d_->bake_dir = dir;
    d_->bake_wait = wait;
}

void GlScene::set_motion_blur(float strength, double time) {
    Impl& d = *d_;
    if (strength <= 0 && d.blur_strength > 0) d.free_blur();
    d.blur_strength = std::max(0.0f, strength);
    d.blur_time = time;
}

int GlScene::probe_room() const {
    GLint layers = 0;
    glGetIntegerv(0x88FF /* GL_MAX_ARRAY_TEXTURE_LAYERS */, &layers);
    return std::clamp(int(layers), 1, d_->probe_small ? kMaxProbes : 128);
}

void GlScene::begin_probes(int n, const std::vector<int>& of) {
    Impl& d = *d_;
    d.probing = true;
    d.probe_n = 0;
    n = std::clamp(n, 1, probe_room());
    if (d.probe_tex) glDeleteTextures(1, &d.probe_tex);
    if (d.probe_dist_tex) glDeleteTextures(1, &d.probe_dist_tex);
    if (d.probe_enc_tex) glDeleteTextures(1, &d.probe_enc_tex);
    d.probe_tex = d.probe_dist_tex = d.probe_enc_tex = 0;
    // (all of them for good: no larger than leaves room for them in some 230 MB, compressed)
    const bool large = !d.probe_small || size_t(n) * (kCubeFaceW * 3 / 2) * (kCubeFaceH * 3 / 2) * 3 <= size_t(230) << 20;
    d.probe_w = large ? kCubeFaceW * 3 / 2 : kCubeFaceW;
    d.probe_h = large ? kCubeFaceH * 3 / 2 : kCubeFaceH;
    if (!d.probe_data_tex) glGenTextures(1, &d.probe_data_tex);
    glBindTexture(GL_TEXTURE_2D, d.probe_data_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, n, 1, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    std::vector<int32_t> all(std::max<size_t>(d.glass_all, 1), 0);
    for (size_t k = 0; k < of.size() && k < d.glass_tris.size(); ++k) all[size_t(d.glass_tris[k])] = std::clamp(of[k], 0, n - 1);
    if (!d.probe_of_buf) {
        gl::GenBuffers(1, &d.probe_of_buf);
        glGenTextures(1, &d.probe_of_tex);
    }
    gl::BindBuffer(GL_TEXTURE_BUFFER, d.probe_of_buf);
    gl::BufferData(GL_TEXTURE_BUFFER, GLsizeiptr(all.size() * 4), all.data(), GL_STATIC_DRAW);
    glBindTexture(GL_TEXTURE_BUFFER, d.probe_of_tex);
    gl::TexBuffer(GL_TEXTURE_BUFFER, GL_R32I, d.probe_of_buf);
    const auto smooth = [](GLenum target, GLint how) {
        glTexParameteri(target, GL_TEXTURE_MIN_FILTER, how);
        glTexParameteri(target, GL_TEXTURE_MAG_FILTER, how);
        glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, 0);
    };
    glGenTextures(1, &d.probe_tex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, d.probe_tex);
    gl::TexImage3D(GL_TEXTURE_2D_ARRAY, 0, d.probe_small ? 0x83F0 /* GL_COMPRESSED_RGB_S3TC_DXT1_EXT */ : GL_RGBA8, d.probe_w * 3, d.probe_h * 2, n, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    smooth(GL_TEXTURE_2D_ARRAY, GL_LINEAR);
    if (!d.probe_fbo) gl::GenFramebuffers(1, &d.probe_fbo);
    // (the distances, as the cube has them: half as fine)
    glGenTextures(1, &d.probe_dist_tex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, d.probe_dist_tex);
    gl::TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_R8, kCubeFaceW / 2 * 3, kCubeFaceH / 2 * 2, n, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
    smooth(GL_TEXTURE_2D_ARRAY, GL_LINEAR);
    if (d.probe_small) {
        // (a texel for each block of 4 x 4)
        glGenTextures(1, &d.probe_enc_tex);
        glBindTexture(GL_TEXTURE_2D, d.probe_enc_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16UI, d.probe_w * 3 / 4, d.probe_h * 2 / 4, 0, GL_RGBA_INTEGER, GL_UNSIGNED_SHORT, nullptr);
        smooth(GL_TEXTURE_2D, GL_NEAREST);
        if (!d.probe_enc_buf) gl::GenBuffers(1, &d.probe_enc_buf);
        if (!d.probe_enc_prog) {
            d.probe_enc_prog = gl::make_program("probe compression", Impl::vertex_source(kSkyVs, false).c_str(), R"(#version 330 core
flat in int v_face;
uniform sampler2DArray u_cube;
uniform vec2 u_size;  // a face's
out uvec4 o_block;
uvec3 to565(vec3 c) { return uvec3(clamp(c, 0.0, 1.0) * vec3(31.0, 63.0, 31.0) + 0.5); }
uint pack565(uvec3 c) { return (c.r << 11) | (c.g << 5) | c.b; }
void main() {
    // (S3TC, BC1: two colours of 5, 6 and 5 bits and for each texel how far it is from the one to the other)
    ivec2 b = ivec2(gl_FragCoord.xy), per = ivec2(u_size) / 4, f = b / per, o = (b - f * per) * 4;
    vec3 c[16], mean = vec3(0.0), lo = vec3(1.0), hi = vec3(0.0);
    for (int i = 0; i < 16; ++i) {
        c[i] = textureLod(u_cube, vec3((vec2(o + ivec2(i & 3, i >> 2)) + 0.5) / u_size, float(f.x + 3 * f.y)), 0.0).rgb;
        mean += c[i] / 16.0;
        lo = min(lo, c[i]);
        hi = max(hi, c[i]);
    }
    // the way they differ the most
    mat3 cov = mat3(0.0);
    for (int i = 0; i < 16; ++i) cov += outerProduct(c[i] - mean, c[i] - mean);
    vec3 axis = hi - lo + 1e-4;
    for (int i = 0; i < 4; ++i) {
        axis = cov * axis;
        axis /= max(max(abs(axis.x), max(abs(axis.y), abs(axis.z))), 1e-9);
    }
    axis = dot(axis, axis) > 1e-6 ? normalize(axis) : vec3(0.577);
    float t0 = 0.0, t1 = 0.0;
    for (int i = 0; i < 16; ++i) {
        float t = dot(c[i] - mean, axis);
        t0 = min(t0, t);
        t1 = max(t1, t);
    }
    uvec3 q0 = to565(mean + axis * t1), q1 = to565(mean + axis * t0);
    uint p0 = pack565(q0), p1 = pack565(q1);
    if (p0 < p1) {  // (the larger first: four colours, none see-through)
        uvec3 q = q0; q0 = q1; q1 = q;
        uint p = p0; p0 = p1; p1 = p;
    }
    uint bits = 0u;
    if (p0 != p1) {
        vec3 a = vec3(q1) / vec3(31.0, 63.0, 31.0), d = vec3(q0) / vec3(31.0, 63.0, 31.0) - a;
        for (int i = 0; i < 16; ++i) {
            int t = int(clamp(dot(c[i] - a, d) / dot(d, d), 0.0, 1.0) * 3.0 + 0.5);
            bits |= uint(t == 3 ? 0 : t == 0 ? 1 : t == 2 ? 2 : 3) << uint(2 * i);
        }
    }
    o_block = uvec4(p0, p1, bits & 65535u, bits >> 16);
}
)");
            if (d.probe_enc_prog) {
                gl::UseProgram(d.probe_enc_prog);
                gl::Uniform1i(gl::GetUniformLocation(d.probe_enc_prog, "u_cube"), 0);
                d.probe_enc_size = gl::GetUniformLocation(d.probe_enc_prog, "u_size");
            }
        }
    }
    if (!d.probe_dist_prog) {
        d.probe_dist_prog = gl::make_program("probe distances", Impl::vertex_source(kSkyVs, false).c_str(), R"(#version 330 core
flat in int v_face;
uniform sampler2DArray u_cube;
out vec4 o_color;
void main() {
    ivec2 b = ivec2(gl_FragCoord.xy), per = ivec2(80, 96), f = b / per, size = textureSize(u_cube, 0).xy;
    o_color = vec4(texelFetch(u_cube, ivec3((b - f * per) * size / per + size / per / 2, f.x + 3 * f.y), 0).a);
}
)");
        if (d.probe_dist_prog) {
            gl::UseProgram(d.probe_dist_prog);
            gl::Uniform1i(gl::GetUniformLocation(d.probe_dist_prog, "u_cube"), 0);
        }
    }
}

void GlScene::store_probe(int i, const std::array<float, 6>& at) {
    Impl& d = *d_;
    if (!d.probe_tex || i < 0 || i >= probe_room()) return;
    const float where[4] = {at[0], at[1], at[2], 0.0f};
    gl::ActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, d.probe_data_tex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, i, 0, 1, 1, GL_RGBA, GL_FLOAT, where);
    if (!d.probe_small)
        for (int face = 0; face < 6; ++face) {
            gl::BindFramebuffer(GL_READ_FRAMEBUFFER, d.cube_fbo[face]);
            gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, d.probe_fbo);
            gl::FramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, d.probe_tex, 0, i);
            const int x = face % 3 * d.probe_w, y = face / 3 * d.probe_h;
            gl::BlitFramebuffer(0, 0, d.cube_w, d.cube_h, x, y, x + d.probe_w, y + d.probe_h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
    gl::BindFramebuffer(GL_FRAMEBUFFER, d.probe_fbo);
    gl::BindVertexArray(d.sky_vao);
    glBindTexture(GL_TEXTURE_2D_ARRAY, d.cube_tex);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    if (d.probe_dist_prog) {
        gl::UseProgram(d.probe_dist_prog);
        glViewport(0, 0, kCubeFaceW / 2 * 3, kCubeFaceH / 2 * 2);
        gl::FramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, d.probe_dist_tex, 0, i);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    if (d.probe_small && d.probe_enc_prog) {
        // (compressed by the card, and from there to the texture through a buffer: nothing waits for it)
        const int w = d.probe_w * 3 / 4, h = d.probe_h * 2 / 4;
        gl::UseProgram(d.probe_enc_prog);
        gl::Uniform2f(d.probe_enc_size, float(d.probe_w), float(d.probe_h));
        glViewport(0, 0, w, h);
        gl::FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, d.probe_enc_tex, 0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        gl::BindBuffer(GL_PIXEL_PACK_BUFFER, d.probe_enc_buf);
        gl::BufferData(GL_PIXEL_PACK_BUFFER, GLsizeiptr(w) * h * 8, nullptr, GL_STREAM_COPY);
        glReadPixels(0, 0, w, h, GL_RGBA_INTEGER, GL_UNSIGNED_SHORT, nullptr);
        gl::BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        gl::BindBuffer(GL_PIXEL_UNPACK_BUFFER, d.probe_enc_buf);
        glBindTexture(GL_TEXTURE_2D_ARRAY, d.probe_tex);
        gl::CompressedTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, i, d.probe_w * 3, d.probe_h * 2, 1, 0x83F0, w * h * 8, nullptr);
        gl::BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    }
    gl::BindVertexArray(0);
    gl::BindFramebuffer(GL_FRAMEBUFFER, 0);
    d.probe_n = std::max(d.probe_n, i + 1);
}

void GlScene::end_probes() { d_->probing = false; }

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

void GlScene::set_sun(float x, float y, float z, float strength, const float rgb[3]) {
    const float len = std::max(1e-6f, std::sqrt(x * x + y * y + z * z));
    d_->sun[0] = x / len;
    d_->sun[1] = y / len;
    d_->sun[2] = z / len;
    d_->sun_strength = strength;
    // (SUNS.TXT's colour, 0-255, where the usual sun is 255 245 224: against that)
    const float usual[3] = {255.0f, 245.0f, 224.0f};
    for (int i = 0; i < 3; ++i) d_->sun_rgb[i] = std::max(0.0f, rgb[i] / usual[i]);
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

bool GlScene::read_live_screen(std::vector<uint8_t>& rgba, int& w, int& h) {
    Impl& d = *d_;
    if (!d.screen.drawn || !d.screen.color) return false;
    w = d.screen.w;
    h = d.screen.h;
    rgba.resize(size_t(w) * size_t(h) * 4);
    glBindTexture(GL_TEXTURE_2D, d.screen.color);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    return true;
}

void GlScene::set_textures(std::shared_ptr<const TexturePack> pack) {
    if (pack == d_->pack) return;
    d_->pack = std::move(pack);
    d_->pack_changed = d_->pano_pack_changed = true;
    d_->studio_made = d_->moon_made = false;
}

void GlScene::set_quality(const Quality& q) { d_->quality = q; }

GLuint GlScene::texture() const { return d_->drawn ? d_->color : 0; }
int GlScene::width() const { return d_->w; }
int GlScene::height() const { return d_->h; }

bool GlScene::draw_cube(const SceneFrame& f, const Camera* cams) {
    Impl& d = *d_;
    if (!d.layer_track_prog || !d.layer_sky_prog || !f.mesh || !f.mesh_ranges || !f.track || f.width <= 0 || f.height <= 0) return false;
    const prof::Zone zone("cube: GL");
    // Half the faces, the other half next time, when that is soon (set_cube_halves); all of them when there
    // is nothing of this place in it yet: the first, after the glass's probes or the menus, another size, a jump.
    const float hop[3] = {cams[0].x - d.cube_was[0], cams[0].y - d.cube_was[1], cams[0].z - d.cube_was[2]};
    if (d.probing || d.studio_made || !d.cube_all_fbo || d.cube_was_w != f.width || d.cube_was_serial != f.mesh->serial ||
        hop[0] * hop[0] + hop[1] * hop[1] + hop[2] * hop[2] > 2000.0f * 2000.0f)
        d.cube_count = 0;
    const bool half = d.cube_halves && d.cube_count > 0;
    const int from = half && (d.cube_count & 1) ? 3 : 0, count = half ? 3 : 6;
    d.cube_count = d.probing ? 0 : d.cube_count + 1;
    d.cube_was_w = f.width;
    d.cube_was_serial = f.mesh->serial;
    d.cube_was[0] = cams[0].x, d.cube_was[1] = cams[0].y, d.cube_was[2] = cams[0].z;
    const auto face_from = [&](GLuint p, int which) {
        if (d.layer_from[which] < 0) d.layer_from[which] = gl::GetUniformLocation(p, "u_face_from");
        gl::Uniform1i(d.layer_from[which], from);
    };
    const gl::GpuZone gpu_zone("cube");
    if (!d.ensure_cube(f.width, f.height)) return false;
    if (!d.cube_all_fbo) {
        glGenTextures(1, &d.cube_all_depth);
        glBindTexture(GL_TEXTURE_2D_ARRAY, d.cube_all_depth);
        gl::TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_DEPTH_COMPONENT32F, f.width, f.height, 6, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl::GenFramebuffers(1, &d.cube_all_fbo);
        gl::BindFramebuffer(GL_FRAMEBUFFER, d.cube_all_fbo);
        gl::FramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, d.cube_tex, 0);
        gl::FramebufferTexture(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, d.cube_all_depth, 0);
        if (gl::CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            gl::BindFramebuffer(GL_FRAMEBUFFER, 0);
            gl::DeleteProgram(d.layer_track_prog);
            d.layer_track_prog = 0;
            return false;
        }
    }
    d.ensure_textures(*f.track);
    d.ensure_panorama(*f.track);
    d.set_sampling(f.mipmaps);
    d.studio_made = false;
    d.ensure_mesh(*f.mesh);
    gl::BindFramebuffer(GL_FRAMEBUFFER, d.cube_all_fbo);
    glViewport(0, 0, f.width, f.height);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glClearDepth(0.0);
    if (!half) glClear(GL_DEPTH_BUFFER_BIT);
    d.ensure_moon();
    d.bind_scene_textures();
    gl::BindVertexArray(d.sky_vao);
    gl::UseProgram(d.layer_sky_prog);
    d.sky_uniforms(f, d.layer_sky_loc, cams, 6);
    face_from(d.layer_sky_prog, 0);
    if (half) {
        // (these faces' depths cleared with it)
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_ALWAYS);
        glDepthRange(0.0, 0.0);
    }
    gl::DrawArraysInstanced(GL_TRIANGLES, 0, 3, count);
    if (half) glDepthRange(0.0, 1.0);

    const Impl::SceneLoc& l = d.layer_loc;
    const bool linear = d.quality.filter > 0;
    gl::UseProgram(d.layer_track_prog);
    gl::Uniform2f(l.u_size, float(f.width), float(f.height));
    gl::Uniform4f(l.u_fade, f.fade ? 1.0f : 0.0f, f.fade_iz, f.fade_start, f.fade_range);
    gl::Uniform1i(l.u_true_depth, 0);
    gl::Uniform1f(l.u_grad_scale, linear ? 1.0f : std::exp2(std::log2(std::max(0.01f, f.mip_sharpness)) - 0.5f));
    gl::Uniform1i(l.u_linear, linear ? 1 : 0);
    gl::Uniform1i(l.u_fog, d.quality.fog ? 1 : 0);
    gl::Uniform1i(l.u_a2c, 0);
    gl::Uniform1i(l.u_refl, 0);
    d.shadow_uniforms(l, f, false);
    d.glass_uniforms(l, f, true, false);
    gl::Uniform4f(l.u_proj, float(f.width) * 0.5f + cams[0].shift_x * f.unit_x, cams[0].center_y * float(f.height) / 200.0f, cams[0].focal * f.unit_x, cams[0].focal * float(f.height) / 200.0f);
    d.sky_uniforms(f, d.layer_track_sky_loc, cams, 6);
    if (d.csm_tex) {
        gl::ActiveTexture(GLenum(GL_TEXTURE0 + kCsmUnit));
        glBindTexture(GL_TEXTURE_2D_ARRAY, d.csm_tex);
        gl::ActiveTexture(GL_TEXTURE0);
    }
    d.bind_lamps();
    if (d.lighting > 0 && f.mesh) d.find_lamps(*f.mesh), d.draw_floods(*f.mesh);
    if (d.lighting > 0 && f.mesh) d.anim_frame(f.anim_counter);
    d.hl_now = 0;  // (no headlights in the cube)
    const int ft_was = std::exchange(d.ft_n, 0);  // (nor the cars' floodlight shadows)
    d.light_uniforms(l, cams[0], !d.probing);
    d.ft_n = ft_was;
    float views[6 * 9];
    for (int i = 0; i < 6; ++i) {
        const Mat3 v = view_matrix(cams[i]);
        std::memcpy(views + i * 9, &v.m[0][0], sizeof(float) * 9);
    }
    const float scale = float(f.height) / 200.0f;
    face_from(d.layer_track_prog, 1);
    gl::UniformMatrix3fv(d.layer_mesh_loc.view, 6, GL_TRUE, views);
    gl::Uniform3f(d.layer_mesh_loc.cam, cams[0].x, cams[0].y, cams[0].z);
    gl::Uniform4f(d.layer_mesh_loc.lens, float(f.width) * 0.5f + cams[0].shift_x * f.unit_x, cams[0].center_y * scale, cams[0].focal * f.unit_x, cams[0].focal * scale);
    gl::Uniform1f(d.layer_mesh_loc.slack, kMeshSlack * scale);
    gl::Uniform1i(d.layer_mesh_loc.anim, f.anim_counter);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_SRC1_COLOR);
    size_t tris = 0;
    for (const auto& r : *f.mesh_ranges) {
        gl::DrawArraysInstanced(GL_TRIANGLES, r[0] * 3, r[1] * 3, count);
        tris += size_t(r[1]);
    }
    prof::count("cube mesh triangles", double(tris * size_t(count)));
    prof::count("draw calls", double(f.mesh_ranges->size() + 1));
    if (!d.probing && d.objects_there && d.layer_object_prog && d.list_cube.count) {
        // the other cars and what else moves, where the last picture had them
        const gl::GpuZone z("cube objects");
        const Impl::SceneLoc& ol = d.layer_object_scene_loc;
        const Impl::ObjectLoc& oo = d.layer_object_loc;
        gl::UseProgram(d.layer_object_prog);
        gl::Uniform2f(ol.u_size, float(f.width), float(f.height));
        gl::Uniform4f(ol.u_fade, f.fade ? 1.0f : 0.0f, f.fade_iz, f.fade_start, f.fade_range);
        gl::Uniform1i(ol.u_true_depth, 0);
        gl::Uniform1f(ol.u_bias_add, 0.0f);
        gl::Uniform1f(ol.u_back_off, f.car_cover + 32.0f);
        gl::Uniform1f(ol.u_grad_scale, linear ? 1.0f : std::exp2(std::log2(std::max(0.01f, f.mip_sharpness)) - 0.5f));
        gl::Uniform1i(ol.u_linear, linear ? 1 : 0);
        gl::Uniform1i(ol.u_fog, d.quality.fog ? 1 : 0);
        gl::Uniform1i(ol.u_a2c, 0);
        gl::Uniform1i(ol.u_refl, 0);
        d.shadow_uniforms(ol, f, false);
        d.glass_uniforms(ol, f, true, false);
        gl::Uniform4f(ol.u_proj, float(f.width) * 0.5f + cams[0].shift_x * f.unit_x, cams[0].center_y * scale, cams[0].focal * f.unit_x, cams[0].focal * scale);
        d.sky_uniforms(f, d.layer_object_sky_loc, cams, 6);
        {
            const int ft_before = std::exchange(d.ft_n, 0);
            d.light_uniforms(ol, cams[0], true);
            d.ft_n = ft_before;
        }
        face_from(d.layer_object_prog, 2);
        gl::UniformMatrix3fv(oo.view, 6, GL_TRUE, views);
        gl::Uniform3f(oo.shift, cams[0].x - d.object_cam.x, cams[0].y - d.object_cam.y, cams[0].z - d.object_cam.z);
        gl::Uniform4f(oo.lens, float(f.width) * 0.5f + cams[0].shift_x * f.unit_x, cams[0].center_y * scale, cams[0].focal * f.unit_x, cams[0].focal * scale);
        gl::Uniform1i(oo.anim, f.anim_counter);
        gl::Uniform1i(oo.first, d.list_cube.first);
        gl::Uniform1i(oo.ground, 0);
        d.bind_objects();
        gl::DrawArraysInstanced(GL_TRIANGLES, 0, d.list_cube.count * 3, count);
        prof::count("draw calls", 1);
    }
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    gl::BindVertexArray(0);
    gl::BindFramebuffer(GL_FRAMEBUFFER, 0);
    for (bool& b : d.cube_drawn) b = true;
    {
        const gl::GpuZone z("cube mipmaps");
        glBindTexture(GL_TEXTURE_2D_ARRAY, d.cube_tex);
        gl::GenerateMipmap(GL_TEXTURE_2D_ARRAY);
    }
    return true;
}

void GlScene::draw_scene(const SceneFrame& f) {
    Impl& d = *d_;
    if (!d.screen_into || d.cube_face >= 0) {
        draw_picture(f);
        return;
    }
    // (ours) the live screen's picture: drawn as the view is, into its own (no samples, blur or flare)
    d.swap_screen();
    d.screen_pass = true;
    draw_picture(f);
    d.screen_pass = false;
    d.swap_screen();
    if (d.screen.drawn && d.screen.color) {
        glBindTexture(GL_TEXTURE_2D, d.screen.color);
        gl::GenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameterf(GL_TEXTURE_2D, 0x84FE /* GL_TEXTURE_MAX_ANISOTROPY */, std::max(1.0f, d.max_aniso));
        glBindTexture(GL_TEXTURE_2D, 0);
    }
}

void GlScene::draw_picture(const SceneFrame& f) {
    Impl& d = *d_;
    const prof::Zone zone(d.cube_face >= 0 ? "cube: GL" : "scene: GL");
    const gl::GpuZone gpu_zone(d.cube_face >= 0 ? "cube face" : "scene");
    const int ns = d.quality.msaa > 0 && !d.screen_pass ? 1 << std::clamp(d.quality.msaa, 1, 3) : 0;
    const bool cube = d.cube_face >= 0;  // (a face of the reflections' cube: set_cube_face)
    // (ours) the headlights: the nearest first, as many as the shader takes
    d.hl_now = d.hl_own = d.hl_shadows = d.hl_casting = 0;
    if (!cube && !d.screen_pass && f.headlights && d.lighting > 0) {
        const std::vector<float>& h = *f.headlights;
        const size_t n = h.size() / size_t(SceneFrame::kHeadlightFloats);
        // (by car, the player's before all others: how far its nearer one is)
        std::unordered_map<int, float> car_far;
        for (size_t i = 0; i < n; ++i) {
            const float* q = h.data() + i * size_t(SceneFrame::kHeadlightFloats);
            const float dist = q[6] > 0.0f ? -1.0f : std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
            const auto [it, first] = car_far.try_emplace(int(q[7]), dist);
            if (!first) it->second = std::min(it->second, dist);
            if (q[6] > 0.0f) ++d.hl_own;
        }
        std::vector<std::tuple<float, int, size_t>> order;
        for (size_t i = 0; i < n; ++i) {
            const int o = int(h[i * size_t(SceneFrame::kHeadlightFloats) + 7]);
            order.emplace_back(car_far[o], o, i);
        }
        std::sort(order.begin(), order.end());
        for (size_t k = 0; k < order.size() && d.hl_now < Impl::kMaxHeadlights; ++k) {
            const float* q = h.data() + std::get<2>(order[k]) * size_t(SceneFrame::kHeadlightFloats);
            float* o = d.hl_data + d.hl_now * 8;
            // (from the lamp on the car's nose, a little in front of it, not from the near end of
            // the original's beam well ahead of the car: so what is beside its nose is lit too)
            for (int c = 0; c < 3; ++c) o[c] = q[8 + c] + q[3 + c] * Impl::kHeadlightOut;
            o[3] = Impl::kHeadlightPower;
            o[4] = q[3], o[5] = q[4], o[6] = q[5], o[7] = d.hl_reach;
            d.hl_object[d.hl_now] = int(q[7]);
            ++d.hl_now;
        }
        // Whose cast shadows; the last of them fading out as the next car gets as near.
        static constexpr int kHeadCars[5] = {-1, 0, 2, 4, 1 << 20};
        std::vector<float> cars;
        for (const auto& kv : car_far)
            if (kv.second >= 0.0f) cars.push_back(kv.second);
        std::sort(cars.begin(), cars.end());
        const int others = kHeadCars[d.hl_cast];
        const float out = others >= 0 && size_t(others) < cars.size() ? cars[size_t(others)] : 1e30f;  // (the first without)
        for (int i = 0; i < d.hl_now && i < kHeadShadows && others >= 0; ++i) {
            const float dist = car_far[d.hl_object[i]];
            d.hl_count[i] = dist < 0.0f ? 1.0f : std::clamp((out - dist) / (0.15f * out), 0.0f, 1.0f);
            if (d.hl_count[i] <= 0.0f) break;
            d.hl_casting = i + 1;
        }
    }
    if (!f.track || !f.cam || f.width <= 0 || f.height <= 0) return;
    if (cube ? !d.ensure_cube(f.width, f.height) : !d.ensure_target(f.width, f.height, ns)) return;
    const int samples = cube ? 0 : d.samples;
    const Palette backdrop_pal = f.backdrop ? f.backdrop->palette() : Palette{};
    d.ensure_textures(*f.track, f.backdrop ? &backdrop_pal : nullptr);
    d.ensure_panorama(*f.track);
    d.retint();
    d.set_sampling(f.mipmaps);
    if (!cube) {
        d.ensure_objects(f);
        d.draw_shadows(f);
        d.draw_csm(f);
        d.draw_head_shadows(f);
        if (d.lighting > 0 && f.mesh) d.find_lamps(*f.mesh), d.draw_floods(*f.mesh);
        d.draw_flood_cars(f);
        if (d.lighting > 0 && f.mesh) d.anim_frame(f.anim_counter), d.draw_lattice();
    }
    if (!cube && f.backdrop && d.quality.reflections > 0) d.make_studio();
    else if (!f.backdrop) d.studio_made = false;  // (a race: its cube is drawn again)

    // the vertices of every batch, one after another
    auto build = std::make_unique<prof::Zone>("vertices");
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
        if (b.kind == SceneBatch::Car) {
            ranges.emplace_back(first, 0);
            continue;
        }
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
    // the cars by plain depth: the wheels and linings of all of them, then their bodywork
    const size_t cars_at = d.verts.size();
    size_t car_bodies_at = cars_at;
    for (int body = 0; body < 2; ++body) {
        car_bodies_at = body ? d.verts.size() : cars_at;
        for (const SceneBatch& b : f.batches) {
            if (b.kind != SceneBatch::Car) continue;
            for (size_t i = 0; i < b.tri_count; ++i) {
                const detail::Fill& fl = b.fills[b.tris[i].fill];
                if ((fl.part != 0) != (body != 0)) d.add_tri(b.tris[i], fl, b.normals ? &b.normals[i] : nullptr);
            }
        }
    }
    const size_t cars_end = d.verts.size();

    build.reset();
    if (prof::on()) {
        size_t tris = 0;
        for (const SceneBatch& b : f.batches) tris += b.tri_count;
        prof::count(cube ? "cube triangles" : "scene triangles", double(tris));
        prof::count("vertex bytes", double(d.verts.size() * sizeof(Vertex)));
    }
    if (cube) {
        gl::BindFramebuffer(GL_FRAMEBUFFER, d.cube_fbo[d.cube_face]);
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
    {
        // (the first calls of a frame are where the driver waits when it has queued enough)
        const prof::Zone z("clear");
        const uint64_t w0 = prof::on() ? prof::now_ns() : 0;
        glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        if (w0) prof::waited(prof::now_ns() - w0);
    }
    {
        const prof::Zone pz("sky");
        const gl::GpuZone z("sky");
        const uint64_t w0 = prof::on() ? prof::now_ns() : 0;
        d.draw_sky(f);
        if (w0) prof::waited(prof::now_ns() - w0);
    }

    const bool cube_bound = !cube && d.quality.reflections > 0 && d.cube_tex && d.cube_drawn[5];
    const auto uniforms = [&](GLuint prog, const Impl::SceneLoc& l, const Impl::SkyLoc& sky) {
        gl::UseProgram(prog);
        gl::Uniform2f(l.u_size, float(f.width), float(f.height));
        gl::Uniform3f(l.u_darken_mul, d.darken_mul[0], d.darken_mul[1], d.darken_mul[2]);
        gl::Uniform3f(l.u_darken_add, d.darken_add[0], d.darken_add[1], d.darken_add[2]);
        gl::Uniform4f(l.u_fade, f.fade ? 1.0f : 0.0f, f.fade_iz, f.fade_start, f.fade_range);
        gl::Uniform1i(l.u_true_depth, 0);
        // the software filler's level: from 1 / sharpness texels a pixel; GL's nearest level
        // is rounded, the filler's rounded down (filtered: the levels as GL picks them)
        const bool linear = d.quality.filter > 0;
        gl::Uniform1f(l.u_grad_scale, linear ? 1.0f : std::exp2(std::log2(std::max(0.01f, f.mip_sharpness)) - 0.5f));
        gl::Uniform1i(l.u_linear, linear ? 1 : 0);
        gl::Uniform1i(l.u_fog, d.quality.fog ? 1 : 0);
        {
            // (ours) the live screen (not in its own picture, nor in the cube's faces)
            const bool show = !cube && !d.screen_pass && d.screen_mat >= 0 && d.screen.drawn && size_t(d.screen_mat) < d.entries.size() &&
                              d.entries[size_t(d.screen_mat)].group >= 0;
            const Impl::Entry* e = show ? &d.entries[size_t(d.screen_mat)] : nullptr;
            gl::Uniform3i(l.u_screen, e ? e->group : -1, e ? e->layer : 0, e ? e->frames : 0);
            if (e) {
                gl::ActiveTexture(GLenum(GL_TEXTURE0 + kScreenUnit));
                glBindTexture(GL_TEXTURE_2D, d.screen.color);
                gl::ActiveTexture(GL_TEXTURE0);
            }
        }
        gl::Uniform1i(l.u_a2c, samples ? 1 : 0);
        {
            // the cars' reflections (not in the cube's own faces) and highlights
            const bool refl = !cube && d.quality.reflections > 0 && d.cube_tex && d.cube_drawn[5];
            d.shadow_uniforms(l, f, !cube);
            d.glass_uniforms(l, f, cube, !cube && refl);
            const bool sheen = !cube && d.sheen > 0;
            gl::Uniform1f(l.u_sheen, sheen ? d.sheen * std::clamp(d.sun_strength, 0.0f, 1.0f) * (1.0f - std::min(d.rain, 1.0f)) : 0.0f);
            if (sheen && !refl) gl::Uniform3f(l.u_sun, d.sun[0], d.sun[1], d.sun[2]);
            if (cube || (!refl && (d.shadow_count || d.rain > 0 || sheen || d.lighting > 0))) {
                const Camera& cam = *f.cam;
                const float scale = float(f.height) / 200.0f;
                gl::Uniform4f(l.u_proj, float(f.width) * 0.5f + cam.shift_x * f.unit_x, cam.center_y * scale, cam.focal * f.unit_x, cam.focal * scale);
                const Mat3 view = view_matrix(cam);
                gl::UniformMatrix3fv(l.u_cam_to_world, 1, GL_FALSE, &view.m[0][0]);
            }
            gl::Uniform1i(l.u_refl, refl ? 1 : 0);
            if (l.u_wet >= 0) {
                // (ours) the cars in the rain (none in a menu's scene)
                gl::Uniform1f(l.u_wet, !cube && f.mesh && !f.backdrop ? d.rain : 0.0f);
                gl::Uniform1f(l.u_wet_time, Impl::wrapped(d.blur_time, 1024.0));
                gl::Uniform1f(l.u_wet_down, Impl::wrapped(d.blur_time * 34.0, Impl::kWetDown));
                // (the nearest cars, from the camera)
                std::vector<std::pair<float, size_t>> near_ones;
                for (size_t i = 0; i < d.rain_cars.size() && i < d.rain_cars_wet.size() && !cube && d.rain > 0; ++i) {
                    const float x = d.rain_cars[i][0] - f.cam->x, y = d.rain_cars[i][1] - f.cam->y, z = d.rain_cars[i][2] - f.cam->z;
                    near_ones.push_back({x * x + y * y + z * z, i});
                }
                std::sort(near_ones.begin(), near_ones.end());
                if (near_ones.size() > 16) near_ones.resize(16);
                float at[16 * 4]{}, how[16 * 2]{};
                for (size_t k = 0; k < near_ones.size(); ++k) {
                    const size_t i = near_ones[k].second;
                    const float cam[3] = {f.cam->x, f.cam->y, f.cam->z};
                    for (size_t c = 0; c < 3; ++c) at[k * 4 + c] = d.rain_cars[i][c] - cam[c];
                    at[k * 4 + 3] = Impl::wrapped(d.rain_cars_wet[i].gone, Impl::kWetBack);
                    how[k * 2] = d.rain_cars_wet[i].back, how[k * 2 + 1] = d.rain_cars_wet[i].sit;
                }
                gl::Uniform1i(l.u_wet_n, int(near_ones.size()));
                if (!near_ones.empty()) {
                    gl::Uniform4fv(l.u_wet_at, GLsizei(near_ones.size()), at);
                    gl::Uniform2fv(l.u_wet_car, GLsizei(near_ones.size()), how);
                }
            }
            gl::Uniform1f(l.u_spec, refl && d.quality.specular ? 1.6f * d.sun_strength * (1.0f - 0.85f * std::min(d.rain, 1.0f)) : 0.0f);
            gl::Uniform3f(l.u_sun_shift, d.sun_rgb[0] - 1.0f, d.sun_rgb[1] - 1.0f, d.sun_rgb[2] - 1.0f);
            if (refl) {
                const Camera& cam = *f.cam;
                const float scale = float(f.height) / 200.0f;
                gl::Uniform4f(l.u_proj, float(f.width) * 0.5f + cam.shift_x * f.unit_x, cam.center_y * scale, cam.focal * f.unit_x, cam.focal * scale);
                const Mat3 view = view_matrix(cam);
                gl::UniformMatrix3fv(l.u_cam_to_world, 1, GL_FALSE, &view.m[0][0]);  // (read as columns: the transpose)
                float faces[6 * 9];
                for (int i = 0; i < 6; ++i) {
                    const Mat3 fv = view_matrix(cube_face_camera(0, 0, 0, i, 1.0f));
                    std::memcpy(faces + i * 9, &fv.m[0][0], sizeof(float) * 9);
                }
                gl::UniformMatrix3fv(l.u_face, 6, GL_TRUE, faces);
                gl::Uniform3f(l.u_refl_amount, 0.09f * (1.0f + 0.1f * std::min(d.rain, 1.0f)), 0.4f, 0.03f);  // (wet paint shines a little more)
                gl::Uniform2f(l.u_fresnel, d.fresnel[0], d.fresnel[1]);
                gl::Uniform3f(l.u_sun, d.sun[0], d.sun[1], d.sun[2]);
            }
        }
        d.sky_uniforms(f, sky);
        {
            const Mat3 looks = view_matrix(*f.cam);  // (it looks down its -z)
            const float ahead[3] = {-looks.m[2][0], -looks.m[2][1], -looks.m[2][2]};
            d.light_uniforms(l, *f.cam, true, ahead);
        }
    };
    if (cube_bound) {
        gl::ActiveTexture(GLenum(GL_TEXTURE0 + kCubeUnit));
        glBindTexture(GL_TEXTURE_2D_ARRAY, d.cube_tex);
        gl::ActiveTexture(GL_TEXTURE0);
    }
    if (d.probe_tex && !cube) {
        gl::ActiveTexture(GLenum(GL_TEXTURE0 + kProbeUnit));
        glBindTexture(GL_TEXTURE_2D_ARRAY, d.probe_tex);
        gl::ActiveTexture(GLenum(GL_TEXTURE0 + kProbeDistUnit));
        glBindTexture(GL_TEXTURE_2D_ARRAY, d.probe_dist_tex);
        gl::ActiveTexture(GL_TEXTURE0);
    }
    if (d.shadow_count && !cube) {
        gl::ActiveTexture(GLenum(GL_TEXTURE0 + kShadowUnit));
        glBindTexture(GL_TEXTURE_2D, d.shadow_tex);
        if (!d.shadow_sampler) {
            gl::GenSamplers(1, &d.shadow_sampler);
            for (const auto& [what, how] : {std::pair<GLenum, GLint>{GL_TEXTURE_MIN_FILTER, GL_LINEAR}, {GL_TEXTURE_MAG_FILTER, GL_LINEAR}, {GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE}, {GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE},
                                            {0x884C /* GL_TEXTURE_COMPARE_MODE */, 0x884E /* GL_COMPARE_REF_TO_TEXTURE */}, {0x884D /* GL_TEXTURE_COMPARE_FUNC */, GL_GEQUAL}})
                gl::SamplerParameteri(d.shadow_sampler, what, how);
            gl::BindSampler(kShadowTestUnit, d.shadow_sampler);
        }
        gl::ActiveTexture(GLenum(GL_TEXTURE0 + kShadowTestUnit));
        glBindTexture(GL_TEXTURE_2D, d.shadow_tex);
        gl::ActiveTexture(GL_TEXTURE0);
    }
    if (d.csm_tex) {
        gl::ActiveTexture(GLenum(GL_TEXTURE0 + kCsmUnit));
        glBindTexture(GL_TEXTURE_2D_ARRAY, d.csm_tex);
        gl::ActiveTexture(GL_TEXTURE0);
    }
    d.bind_lamps();
    d.bind_scene_textures();
    const bool mesh = f.mesh && d.mesh_ok && f.mesh_ranges && !f.mesh_ranges->empty();
    if (!cube) d.glass_mesh_now = mesh ? f.mesh : nullptr;
    GLuint track_prog = 0;  // (the panes of glass too, later)
    if (mesh) {
        const prof::Zone z("mesh");
        d.ensure_mesh(*f.mesh);
        const bool all_baked = d.track_baked_prog && d.baked && d.lighting > 0;
        track_prog = all_baked ? d.track_baked_prog : d.track_prog;
        uniforms(track_prog, all_baked ? d.track_baked_loc : d.track_loc, all_baked ? d.track_baked_sky_loc : d.track_sky_loc);
        for (int i = 0; i < 3; ++i) {
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kMeshUnit + i));
            glBindTexture(GL_TEXTURE_BUFFER, d.mesh_tex[i]);
        }
        gl::ActiveTexture(GL_TEXTURE0);
        const Camera& cam = *f.cam;
        const float scale = float(f.height) / 200.0f;
        const Mat3 view = view_matrix(cam);
        const auto mesh_uniforms = [&](const Impl::MeshLoc& l) {
            gl::UniformMatrix3fv(l.view, 1, GL_TRUE, &view.m[0][0]);
            gl::Uniform3f(l.cam, cam.x, cam.y, cam.z);
            gl::Uniform4f(l.lens, float(f.width) * 0.5f + cam.shift_x * f.unit_x, cam.center_y * scale, cam.focal * f.unit_x, cam.focal * scale);
            gl::Uniform1f(l.slack, kMeshSlack * scale);
            gl::Uniform1i(l.anim, f.anim_counter);
        };
        if (d.track_again_prog) {
            uniforms(d.track_again_prog, d.track_again_loc, d.track_again_sky_loc);
            mesh_uniforms(d.track_again_mesh_loc);
            gl::UseProgram(track_prog);
        }
        mesh_uniforms(all_baked ? d.track_baked_mesh_loc : d.track_mesh_loc);
        d.mesh_first.clear();
        d.mesh_count.clear();
        size_t tris = 0;
        for (const auto& range : *f.mesh_ranges) {
            d.mesh_first.push_back(range[0] * 3);
            d.mesh_count.push_back(range[1] * 3);
            tris += size_t(range[1]);
        }
        prof::count(cube ? "cube mesh triangles" : "mesh triangles", double(tris));
        prof::count("draw calls", 1);
        const gl::GpuZone gz("mesh");
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_GEQUAL);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_SRC1_COLOR);
        if (samples) glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        gl::BindVertexArray(d.sky_vao);
        const prof::Zone md("mesh draw");
        const uint64_t w0 = prof::on() ? prof::now_ns() : 0;
        gl::MultiDrawArrays(GL_TRIANGLES, d.mesh_first.data(), d.mesh_count.data(), GLsizei(d.mesh_first.size()));
        if (w0) prof::waited(prof::now_ns() - w0);
    }
    const bool objects = !cube && d.objects_there;
    if (objects) {
        uniforms(d.object_prog, d.object_loc, d.object_sky_loc);
        const Impl::ObjectLoc& oo = d.object_obj_loc;
        const Camera& cam = *f.cam;
        const float scale = float(f.height) / 200.0f;
        const Mat3 view = view_matrix(cam);
        gl::UniformMatrix3fv(oo.view, 1, GL_TRUE, &view.m[0][0]);
        gl::Uniform3f(oo.shift, 0.0f, 0.0f, 0.0f);
        gl::Uniform4f(oo.lens, float(f.width) * 0.5f + cam.shift_x * f.unit_x, cam.center_y * scale, cam.focal * f.unit_x, cam.focal * scale);
        gl::Uniform1i(oo.anim, f.anim_counter);
        gl::Uniform1f(d.object_loc.u_bias_add, 0.0f);
        gl::Uniform1f(d.object_loc.u_back_off, f.car_cover + 32.0f);  // (over the wheels and the underside it covers, too)
        d.bind_objects();
    }
    if (!d.verts.empty()) {
    uniforms(d.scene_prog, d.loc, d.scene_sky_loc);
    gl::BindVertexArray(d.vao);
    gl::BindBuffer(GL_ARRAY_BUFFER, d.vbo);
    {
        const prof::Zone z("buffer");
        gl::BufferData(GL_ARRAY_BUFFER, GLsizeiptr(d.verts.size() * sizeof(Vertex)), d.verts.data(), GL_STREAM_DRAW);
    }
    }
    const prof::Zone draws("draw calls");

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_SRC1_COLOR);
    if (samples) glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    // consecutive Normal batches in one draw
    const auto draw_objects = [&](const Impl::ListRange& l, bool ground, float add) {
        if (!objects || !l.count) return;
        prof::count("draw calls", 1);
        gl::UseProgram(d.object_prog);
        gl::BindVertexArray(d.sky_vao);
        gl::Uniform1i(d.object_obj_loc.first, l.first);
        gl::Uniform1i(d.object_obj_loc.ground, ground ? 1 : 0);
        gl::Uniform1f(d.object_loc.u_bias_add, add);
        glDrawArrays(GL_TRIANGLES, 0, l.count * 3);
        if (d.verts.empty()) return;
        gl::UseProgram(d.scene_prog);
        gl::BindVertexArray(d.vao);
    };
    bool cars_drawn = cars_end == cars_at && !objects;
    // Cars from meshes, one after another, far to near: so that what one's wheels and bodywork do to
    // the depths is between themselves.
    const auto draw_object_cars = [&]() {
        if (!objects || d.list_cars.empty()) return;
        const gl::GpuZone z("cars");
        gl::UseProgram(d.object_prog);
        gl::BindVertexArray(d.sky_vao);
        glDepthMask(GL_TRUE);
        glEnable(GL_STENCIL_TEST);
        glStencilMask(0xff);
        const auto draw = [&](const Impl::ListRange& l, bool ground, float add) {
            if (!l.count) return;
            prof::count("draw calls", 1);
            gl::Uniform1i(d.object_obj_loc.first, l.first);
            gl::Uniform1i(d.object_obj_loc.ground, ground ? 1 : 0);
            gl::Uniform1f(d.object_loc.u_bias_add, add);
            glDrawArrays(GL_TRIANGLES, 0, l.count * 3);
        };
        const auto depth_only = [&](bool on) {
            const GLboolean c = on ? GL_FALSE : GL_TRUE;
            glColorMask(c, c, c, c);
            gl::Uniform1i(d.object_loc.u_depth_only, on ? 1 : 0);
            if (!on) glDepthFunc(GL_GEQUAL);
        };
        int id = 1;
        for (const Impl::CarRange& c : d.list_cars) {
            // (two stencil numbers of its own)
            const int wheels = id, body = id + 1;
            id = id + 2 > 253 ? 1 : id + 2;
            glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
            // the wheels and linings by their own depths, then as if car_cover further away while the
            // bodywork is drawn, so that it covers them where it leans into them
            glStencilFunc(GL_ALWAYS, wheels, 0xff);
            draw(c.under, false, 0.0f);
            depth_only(true);
            glDepthFunc(GL_ALWAYS);
            glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
            glStencilFunc(GL_EQUAL, wheels, 0xff);
            // (each time the far end of the depths first, so that the nearest of them is what stays)
            draw(c.under, false, -1e7f);
            glDepthFunc(GL_GEQUAL);
            draw(c.under, false, -f.car_cover);
            depth_only(false);
            // (near by: what of it is under the ground counts as on it, then its own depths again, the
            // far end of the depths first)
            const bool ground = c.dist < 6000.0f;
            glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
            glStencilFunc(GL_ALWAYS, body, 0xff);
            draw(c.body, ground, 0.0f);
            depth_only(true);
            glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
            if (ground) {
                glStencilFunc(GL_EQUAL, body, 0xff);
                glDepthFunc(GL_ALWAYS);
                draw(c.body, false, -1e7f);
                glDepthFunc(GL_GEQUAL);
                draw(c.body, false, 0.0f);
            }
            // the wheels' own depths where the bodywork left them
            glDepthFunc(GL_ALWAYS);
            glStencilFunc(GL_EQUAL, wheels, 0xff);
            draw(c.under, false, -1e7f);
            glDepthFunc(GL_GEQUAL);
            draw(c.under, false, 0.0f);
            depth_only(false);
        }
        gl::Uniform1f(d.object_loc.u_bias_add, 0.0f);
        glClearStencil(0);
        glClear(GL_STENCIL_BUFFER_BIT);
        glDisable(GL_STENCIL_TEST);
        if (d.verts.empty()) return;
        gl::UseProgram(d.scene_prog);
        gl::BindVertexArray(d.vao);
    };
    const auto draw_cars = [&]() {
        // The wheels and linings by their own depths, then as if car_cover further away while the
        // bodywork is drawn, so that it covers them where it leans into them; their own depths again
        // where it left them (stencil 1).
        cars_drawn = true;
        glDepthMask(GL_TRUE);
        {
            const gl::GpuZone zo("objects");
            draw_objects(d.list_plain, false, 0.0f);
        }
        draw_object_cars();
        if (cars_end == cars_at) return;
        const gl::GpuZone z("cars");
        const auto part = [&](size_t from, size_t to) {
            if (from == to) return;
            prof::count("draw calls", 1);
            glDrawArrays(GL_TRIANGLES, GLint(from), GLsizei(to - from));
        };
        const auto depths = [&](float add, GLenum op) {
            glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            gl::Uniform1i(d.loc.u_depth_only, 1);
            glDepthFunc(GL_ALWAYS);
            glStencilFunc(GL_EQUAL, 1, 0xff);
            glStencilOp(GL_KEEP, op, op);
            if (cars_at != car_bodies_at) {
                gl::Uniform1f(d.loc.u_bias_add, add);
                part(cars_at, car_bodies_at);
                gl::Uniform1f(d.loc.u_bias_add, 0.0f);
            }
            glDepthFunc(GL_GEQUAL);
            gl::Uniform1i(d.loc.u_depth_only, 0);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        };
        glDepthMask(GL_TRUE);
        glEnable(GL_STENCIL_TEST);
        glStencilFunc(GL_ALWAYS, 1, 0xff);
        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
        part(cars_at, car_bodies_at);
        depths(-f.car_cover, GL_KEEP);
        glStencilFunc(GL_ALWAYS, 0, 0xff);
        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
        part(car_bodies_at, cars_end);
        depths(0.0f, GL_ZERO);
        glDisable(GL_STENCIL_TEST);
    };
    // (ours) The panes of glass, far to near, over all that is solid: what is behind each darkened, what it
    // reflects added. Not in the cube's faces.
    bool panes_drawn = cube || !mesh || !f.mesh_panes || f.mesh_panes->empty();
    const auto draw_panes = [&]() {
        panes_drawn = true;
        const gl::GpuZone z("glass panes");
        d.pane_first.clear();
        for (const int t : *f.mesh_panes) d.pane_first.push_back((int(f.mesh->tri_count()) + t) * 3);
        d.pane_count.assign(d.pane_first.size(), 3);
        prof::count("draw calls", 1);
        gl::UseProgram(track_prog);
        for (int i = 0; i < 3; ++i) {
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kMeshUnit + i));
            glBindTexture(GL_TEXTURE_BUFFER, d.mesh_tex[i]);
        }
        gl::ActiveTexture(GL_TEXTURE0);
        gl::BindVertexArray(d.sky_vao);
        glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);  // (as the deferred ones)
        glDepthMask(GL_FALSE);
        gl::MultiDrawArrays(GL_TRIANGLES, d.pane_first.data(), d.pane_count.data(), GLsizei(d.pane_first.size()));
        glDepthMask(GL_TRUE);
        if (samples) glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        if (d.verts.empty()) return;
        gl::UseProgram(d.scene_prog);
        gl::BindVertexArray(d.vao);
    };
    for (size_t bi = 0; bi < f.batches.size();) {
        if (!cars_drawn && f.batches[bi].kind == SceneBatch::Deferred) draw_cars();
        if (!panes_drawn && f.batches[bi].kind == SceneBatch::Deferred) draw_panes();
        const SceneBatch::Kind kind = f.batches[bi].kind;
        const size_t first = ranges[bi].first;
        size_t count = ranges[bi].second;
        size_t next = bi + 1;
        if (kind == SceneBatch::Normal)
            while (next < f.batches.size() && f.batches[next].kind == SceneBatch::Normal) count += ranges[next++].second;
        bi = next;
        if (!count) continue;
        const gl::GpuZone z(kind == SceneBatch::Normal ? "track" : kind == SceneBatch::Painter ? "cars" : kind == SceneBatch::BiasTest ? "obstacles" : "translucent");
        const auto draw = [&]() {
            prof::count("draw calls", 1);
            glDrawArrays(GL_TRIANGLES, GLint(first), GLsizei(count));
        };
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
                const auto part_draw = [&]() { prof::count("draw calls", 1); glDrawArrays(GL_TRIANGLES, GLint(r.first), GLsizei(r.count)); };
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
                    gl::Uniform1f(d.loc.u_bias_add, f.car_slack);
                    part_draw();
                    gl::Uniform1f(d.loc.u_bias_add, 0.0f);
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
            gl::Uniform1i(d.loc.u_true_depth, 1);
            gl::Uniform1i(d.loc.u_depth_only, 1);
            draw();
            gl::Uniform1i(d.loc.u_depth_only, 0);
            gl::Uniform1i(d.loc.u_true_depth, 0);
            glDepthFunc(GL_GEQUAL);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glDisable(GL_STENCIL_TEST);
            break;
        case SceneBatch::Car: break;  // (draw_cars)
        case SceneBatch::Deferred:
            // (what they add has no alpha, which would cover no sample)
            glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
            glDepthMask(GL_FALSE);
            draw();
            glDepthMask(GL_TRUE);
            if (samples) glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
            break;
        }
    }
    if (!cars_drawn) draw_cars();
    if (!panes_drawn) draw_panes();
    // (ours) the glow maps' glow where they show, again, beside the picture (none of it without them)
    const bool bloom = !cube && !d.screen_pass && !f.backdrop && (d.bloom_any || (mesh && d.mesh_glow)) && d.bloom_strength > 0 && (mesh || objects) && d.ensure_bloom();
    if (bloom) {
        const gl::GpuZone z("bloom glow");
        gl::BindFramebuffer(GL_FRAMEBUFFER, samples ? d.ms_fbo : d.fbo);
        glViewport(0, 0, f.width, f.height);
        const GLenum glow_buffer = GL_COLOR_ATTACHMENT2;
        gl::DrawBuffers(1, &glow_buffer);
        const float zero[4] = {0, 0, 0, 0};
        gl::ClearBufferfv(GL_COLOR, 0, zero);
        glDisable(GL_BLEND);
        glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        glDisable(GL_STENCIL_TEST);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_GEQUAL);
        glDepthMask(GL_FALSE);
        d.bind_scene_textures();
        gl::BindVertexArray(d.sky_vao);
        if (mesh) {
            const GLuint again = d.track_again_prog ? d.track_again_prog : d.track_prog;
            const GLint bloom_loc = d.track_again_prog ? d.track_again_bloom : d.bloom_track_loc;
            gl::UseProgram(again);
            for (int i = 0; i < 3; ++i) {
                gl::ActiveTexture(GLenum(GL_TEXTURE0 + kMeshUnit + i));
                glBindTexture(GL_TEXTURE_BUFFER, d.mesh_tex[i]);
            }
            gl::ActiveTexture(GL_TEXTURE0);
            gl::Uniform1i(bloom_loc, 1);
            gl::MultiDrawArrays(GL_TRIANGLES, d.mesh_first.data(), d.mesh_count.data(), GLsizei(d.mesh_first.size()));
            gl::Uniform1i(bloom_loc, 0);
        }
        if (objects && (d.list_plain.count || !d.list_cars.empty())) {
            gl::UseProgram(d.object_prog);
            d.bind_objects();
            gl::Uniform1i(d.object_obj_loc.first, d.list_plain.first);
            gl::Uniform1i(d.object_obj_loc.ground, 0);
            gl::Uniform1f(d.object_loc.u_bias_add, 0.0f);
            gl::Uniform1i(d.bloom_object_loc, 1);
            if (d.list_plain.count) glDrawArrays(GL_TRIANGLES, 0, d.list_plain.count * 3);
            // (the cars too: their depths are their own, as draw_object_cars left them)
            for (const Impl::CarRange& c : d.list_cars)
                for (const Impl::ListRange* l : {&c.under, &c.body}) {
                    if (!l->count) continue;
                    gl::Uniform1i(d.object_obj_loc.first, l->first);
                    glDrawArrays(GL_TRIANGLES, 0, l->count * 3);
                }
            gl::Uniform1i(d.bloom_object_loc, 0);
        }
        const GLenum picture_buffer = GL_COLOR_ATTACHMENT0;
        gl::DrawBuffers(1, &picture_buffer);
        glDepthMask(GL_TRUE);
    }
    if (!cube) {
        gl::BindFramebuffer(GL_FRAMEBUFFER, samples ? d.ms_fbo : d.fbo);
        glViewport(0, 0, f.width, f.height);
        d.draw_brake_glows(f);
        if (!d.screen_pass) d.test_headlights(f, samples);
    }
    const bool blur = !cube && !d.screen_pass && mesh && d.blur_strength > 0 && d.ensure_blur();
    const bool wet = !cube && !d.screen_pass && !f.backdrop && mesh && d.rain > 0 && d.ensure_blur() && d.ensure_rain();
    if (blur || wet) {
        // the road where it is what shows, again, into the mask beside the picture
        const gl::GpuZone z("motion blur mask");
        gl::BindFramebuffer(GL_FRAMEBUFFER, samples ? d.ms_fbo : d.fbo);
        const GLenum mask_buffer = GL_COLOR_ATTACHMENT1;
        gl::DrawBuffers(1, &mask_buffer);
        const float zero[4] = {0, 0, 0, 0};
        gl::ClearBufferfv(GL_COLOR, 0, zero);
        glDisable(GL_BLEND);
        glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        glDisable(GL_STENCIL_TEST);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_GEQUAL);
        glDepthMask(GL_FALSE);
        gl::UseProgram(d.track_again_prog ? d.track_again_prog : d.track_prog);
        const GLint mask_loc = d.track_again_prog ? d.track_again_mesh_loc.mask : d.track_mesh_loc.mask;
        for (int i = 0; i < 3; ++i) {
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kMeshUnit + i));
            glBindTexture(GL_TEXTURE_BUFFER, d.mesh_tex[i]);
        }
        gl::ActiveTexture(GL_TEXTURE0);
        gl::Uniform1i(mask_loc, 1);
        gl::BindVertexArray(d.sky_vao);
        gl::MultiDrawArrays(GL_TRIANGLES, d.mesh_first.data(), d.mesh_count.data(), GLsizei(d.mesh_first.size()));
        gl::Uniform1i(mask_loc, 0);
        const GLenum picture_buffer = GL_COLOR_ATTACHMENT0;
        gl::DrawBuffers(1, &picture_buffer);
    }
    const bool ao = !cube && !d.screen_pass && !f.backdrop && mesh && d.ssao.on && d.ensure_ao();
    if (ao) {
        // (ours) the track's 1 / z where it is what shows, beside the picture: the SSAO's
        const gl::GpuZone z("ssao mask");
        gl::BindFramebuffer(GL_FRAMEBUFFER, samples ? d.ms_fbo : d.fbo);
        glViewport(0, 0, f.width, f.height);
        const GLenum ao_buffer = GL_COLOR_ATTACHMENT3;
        gl::DrawBuffers(1, &ao_buffer);
        const float zero[4] = {0, 0, 0, 0};
        gl::ClearBufferfv(GL_COLOR, 0, zero);
        glDisable(GL_BLEND);
        glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        glDisable(GL_STENCIL_TEST);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_GEQUAL);
        glDepthMask(GL_FALSE);
        d.bind_scene_textures();
        gl::UseProgram(d.track_again_prog ? d.track_again_prog : d.track_prog);
        const GLint mask_loc = d.track_again_prog ? d.track_again_mesh_loc.mask : d.track_mesh_loc.mask;
        for (int i = 0; i < 3; ++i) {
            gl::ActiveTexture(GLenum(GL_TEXTURE0 + kMeshUnit + i));
            glBindTexture(GL_TEXTURE_BUFFER, d.mesh_tex[i]);
        }
        gl::ActiveTexture(GL_TEXTURE0);
        gl::Uniform1i(mask_loc, 2);
        gl::BindVertexArray(d.sky_vao);
        gl::MultiDrawArrays(GL_TRIANGLES, d.mesh_first.data(), d.mesh_count.data(), GLsizei(d.mesh_first.size()));
        gl::Uniform1i(mask_loc, 0);
        const GLenum picture_buffer = GL_COLOR_ATTACHMENT0;
        gl::DrawBuffers(1, &picture_buffer);
    }
    const bool flare = !cube && !d.screen_pass && !f.backdrop && d.sun_disc > 0 && !d.moon && d.rain <= 0;
    if (flare) {
        gl::BindFramebuffer(GL_FRAMEBUFFER, samples ? d.ms_fbo : d.fbo);
        d.test_sun(f, samples);
    } else if (!d.screen_pass) {
        d.flare_pending = false;
    }
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDepthMask(GL_TRUE);
    gl::BindVertexArray(0);
    if (samples) {
        const gl::GpuZone z("resolve samples");
        // the samples averaged into the picture
        gl::BindFramebuffer(GL_READ_FRAMEBUFFER, d.ms_fbo);
        gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, d.fbo);
        gl::BlitFramebuffer(0, 0, f.width, f.height, 0, 0, f.width, f.height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        if (blur || wet) {
            glReadBuffer(GL_COLOR_ATTACHMENT1);
            gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, d.blur_mask_fbo);
            gl::BlitFramebuffer(0, 0, f.width, f.height, 0, 0, f.width, f.height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
        }
        if (bloom) {
            glReadBuffer(GL_COLOR_ATTACHMENT2);
            gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, d.bloom_fbo);
            gl::BlitFramebuffer(0, 0, f.width, f.height, 0, 0, f.width, f.height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
        }
        if (ao) {
            glReadBuffer(GL_COLOR_ATTACHMENT3);
            gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, d.ao_mask_fbo);
            gl::BlitFramebuffer(0, 0, f.width, f.height, 0, 0, f.width, f.height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
        }
    }
    if (ao) d.draw_ao(f);
    if (wet) d.draw_wet(f);
    if (blur) d.draw_blur(f);
    else if (!d.screen_pass) d.blur_have_prev = false;
    if (bloom) d.draw_bloom(f);
    if (wet) d.draw_rain(f);
    if (!cube && !d.screen_pass) d.draw_headlight_flares(f);
    if (flare) d.draw_flare(f);
    if (wet) d.draw_lens(f);
    gl::BindFramebuffer(GL_FRAMEBUFFER, 0);
    if (cube) {
        if (d.cube_face == 5) {
            const gl::GpuZone z("cube mipmaps");  // (once a picture: they are all six faces')
            glBindTexture(GL_TEXTURE_2D_ARRAY, d.cube_tex);
            gl::GenerateMipmap(GL_TEXTURE_2D_ARRAY);
        }
        return;
    }
    d.drawn = true;
}

} // namespace scr::video
